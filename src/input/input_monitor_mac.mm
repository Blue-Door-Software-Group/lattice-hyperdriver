// macOS input monitor (docs/mac-client.md, milestone 3): a listen-only event tap on its own thread and run loop.
// The user's own input (not carrying kInjectedMarker) is reported as motion, a pointer press / wheel, or a key; key
// and button releases are not reported (as on Linux). Escape twice within 400 ms is the kill switch. Push-to-talk on
// a modifier key (Right Control, Right Option) is read from its flag changes, on F9-F12 from key down / up.
// Needs the Input Monitoring permission.

#include "input/input_monitor.h"

#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>

#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

#include "input/mac_marker.h"

namespace hd::input {

namespace {

struct Tap {
    InputMonitor* mon = nullptr;
    CFMachPortRef port = nullptr;
    CFRunLoopRef loop = nullptr;
    InputMonitor::Clock::time_point last_esc{};
    int ptt = -1;           // virtual key code, -1: none
    bool ptt_down = false;
};

CGEventRef Callback(CGEventTapProxy, CGEventType type, CGEventRef e, void* user) {
    auto* t = static_cast<Tap*>(user);
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        CGEventTapEnable(t->port, true);  // the system switches a slow tap off: switch it back on
        return e;
    }
    if (CGEventGetIntegerValueField(e, kCGEventSourceUserData) == kInjectedMarker) return e;  // the agent's own
    const auto now = InputMonitor::Clock::now();
    const int key = static_cast<int>(CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode));
    t->ptt = t->mon->PushToTalkKey();
    if (t->ptt >= 0 && (type == kCGEventFlagsChanged || type == kCGEventKeyDown || type == kCGEventKeyUp) &&
        key == t->ptt) {
        bool down = type == kCGEventKeyDown;
        if (type == kCGEventFlagsChanged) {
            const CGEventFlags f = CGEventGetFlags(e);
            down = (t->ptt == kVK_RightControl) ? (f & kCGEventFlagMaskControl) : (f & kCGEventFlagMaskAlternate);
        }
        if (type == kCGEventKeyDown && CGEventGetIntegerValueField(e, kCGKeyboardEventAutorepeat)) return e;
        if (down != t->ptt_down) {
            t->ptt_down = down;
            if (t->mon->on_ptt) t->mon->on_ptt(down);
        }
        return e;  // push-to-talk is not taking control
    }
    InputMonitor::Kind kind;
    switch (type) {
        case kCGEventMouseMoved:
        case kCGEventLeftMouseDragged:
        case kCGEventRightMouseDragged:
        case kCGEventOtherMouseDragged: kind = InputMonitor::Kind::kMotion; break;
        case kCGEventLeftMouseDown:
        case kCGEventRightMouseDown:
        case kCGEventOtherMouseDown:
        case kCGEventScrollWheel: kind = InputMonitor::Kind::kPointer; break;
        case kCGEventKeyDown: kind = InputMonitor::Kind::kKey; break;
        case kCGEventFlagsChanged: {  // a modifier pressed (not released) counts as a key
            const CGEventFlags f = CGEventGetFlags(e);
            if (!(f & (kCGEventFlagMaskCommand | kCGEventFlagMaskShift | kCGEventFlagMaskAlternate |
                       kCGEventFlagMaskControl)))
                return e;
            kind = InputMonitor::Kind::kKey;
            break;
        }
        default: return e;
    }
    t->mon->Touch(now);
    if (t->mon->on_input) t->mon->on_input(now, kind);
    if (type == kCGEventKeyDown && key == kVK_Escape && !CGEventGetIntegerValueField(e, kCGKeyboardEventAutorepeat)) {
        if (now - t->last_esc < std::chrono::milliseconds(400) && t->mon->on_kill) t->mon->on_kill();
        t->last_esc = now;
    }
    return e;
}

}  // namespace

InputMonitor::~InputMonitor() { Stop(); }

bool InputMonitor::Start(std::string* err) {
    if (!CGPreflightListenEventAccess()) {
        *err = "watching for your input is not allowed (System Settings → Privacy & Security → Input Monitoring)";
        return false;
    }
    auto* t = new Tap;
    t->mon = this;
    const CGEventMask mask =
        CGEventMaskBit(kCGEventMouseMoved) | CGEventMaskBit(kCGEventLeftMouseDragged) |
        CGEventMaskBit(kCGEventRightMouseDragged) | CGEventMaskBit(kCGEventOtherMouseDragged) |
        CGEventMaskBit(kCGEventLeftMouseDown) | CGEventMaskBit(kCGEventRightMouseDown) |
        CGEventMaskBit(kCGEventOtherMouseDown) | CGEventMaskBit(kCGEventScrollWheel) | CGEventMaskBit(kCGEventKeyDown) |
        CGEventMaskBit(kCGEventKeyUp) | CGEventMaskBit(kCGEventFlagsChanged);
    t->port = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionListenOnly, mask, Callback, t);
    if (!t->port) {
        delete t;
        *err = "could not watch for your input (event tap refused: Input Monitoring permission?)";
        return false;
    }
    std::mutex m;
    std::condition_variable cv;
    bool ready = false;
    th_ = std::thread([this, t, &m, &cv, &ready]() {
        CFRunLoopSourceRef src = CFMachPortCreateRunLoopSource(nullptr, t->port, 0);
        t->loop = CFRunLoopGetCurrent();
        CFRunLoopAddSource(t->loop, src, kCFRunLoopCommonModes);
        CGEventTapEnable(t->port, true);
        {
            std::lock_guard<std::mutex> g(m);
            native_ = t;
            ready = true;
        }
        cv.notify_one();
        CFRunLoopRun();  // until Stop()
        CFRunLoopRemoveSource(t->loop, src, kCFRunLoopCommonModes);
        CFRelease(src);
        CFMachPortInvalidate(t->port);
        CFRelease(t->port);
        delete t;
    });
    std::unique_lock<std::mutex> g(m);
    cv.wait(g, [&] { return ready; });
    return true;
}

void InputMonitor::Stop() {
    if (!native_) return;
    CFRunLoopStop(static_cast<Tap*>(native_)->loop);
    if (th_.joinable()) th_.join();
    native_ = nullptr;
}

void InputMonitor::Loop() {}

int InputMonitor::KeyCode(const std::string& name) {
    static const std::map<std::string, int> k = {{"rightctrl", kVK_RightControl}, {"rightalt", kVK_RightOption},
                                                 {"rightoption", kVK_RightOption}, {"f9", kVK_F9},
                                                 {"f10", kVK_F10}, {"f11", kVK_F11}, {"f12", kVK_F12}};
    auto it = k.find(name);
    return it == k.end() ? -1 : it->second;
}

}  // namespace hd::input
