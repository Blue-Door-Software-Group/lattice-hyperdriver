// macOS input injection (docs/mac-client.md, milestone 3): CGEvents from a private event source, posted at the HID
// level. Every event carries kInjectedMarker in kCGEventSourceUserData, so the input monitor can tell the agent's
// input from the user's. Positions are fractions of the main display in points (CGDisplayBounds), so Retina's 2x
// pixels are not counted twice. Text is typed as Unicode strings: keyboard layouts do not matter. Needs the
// Accessibility permission. Every pressed button / key is released by ReleaseAll() (and on destruction).

#include "input/input_sink.h"

#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <map>
#include <set>
#include <thread>

#include "input/mac_marker.h"

namespace hd::input {

namespace {

void Pause(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

const std::map<std::string, CGKeyCode>& KeyNames() {
    static const std::map<std::string, CGKeyCode> m = [] {
        std::map<std::string, CGKeyCode> k = {
            {"ctrl", kVK_Control}, {"control", kVK_Control}, {"shift", kVK_Shift}, {"alt", kVK_Option},
            {"option", kVK_Option}, {"super", kVK_Command}, {"meta", kVK_Command}, {"win", kVK_Command},
            {"cmd", kVK_Command}, {"command", kVK_Command}, {"fn", kVK_Function},
            {"enter", kVK_Return}, {"return", kVK_Return}, {"esc", kVK_Escape}, {"escape", kVK_Escape},
            {"tab", kVK_Tab}, {"backspace", kVK_Delete}, {"delete", kVK_ForwardDelete}, {"del", kVK_ForwardDelete},
            {"insert", kVK_Help}, {"space", kVK_Space}, {"up", kVK_UpArrow}, {"down", kVK_DownArrow},
            {"left", kVK_LeftArrow}, {"right", kVK_RightArrow}, {"home", kVK_Home}, {"end", kVK_End},
            {"pageup", kVK_PageUp}, {"page_up", kVK_PageUp}, {"pagedown", kVK_PageDown}, {"page_down", kVK_PageDown},
            {"capslock", kVK_CapsLock}, {"minus", kVK_ANSI_Minus}, {"equal", kVK_ANSI_Equal}, {"plus", kVK_ANSI_Equal},
            {"comma", kVK_ANSI_Comma}, {"period", kVK_ANSI_Period}, {"slash", kVK_ANSI_Slash},
            {"semicolon", kVK_ANSI_Semicolon}, {"apostrophe", kVK_ANSI_Quote}, {"grave", kVK_ANSI_Grave},
            {"backslash", kVK_ANSI_Backslash}, {"bracketleft", kVK_ANSI_LeftBracket},
            {"bracketright", kVK_ANSI_RightBracket}};
        const CGKeyCode fk[12] = {kVK_F1, kVK_F2, kVK_F3, kVK_F4, kVK_F5, kVK_F6,
                                  kVK_F7, kVK_F8, kVK_F9, kVK_F10, kVK_F11, kVK_F12};
        for (int i = 0; i < 12; ++i) k["f" + std::to_string(i + 1)] = fk[i];
        const char* letters = "abcdefghijklmnopqrstuvwxyz";
        const CGKeyCode lk[26] = {kVK_ANSI_A, kVK_ANSI_B, kVK_ANSI_C, kVK_ANSI_D, kVK_ANSI_E, kVK_ANSI_F, kVK_ANSI_G,
                                  kVK_ANSI_H, kVK_ANSI_I, kVK_ANSI_J, kVK_ANSI_K, kVK_ANSI_L, kVK_ANSI_M, kVK_ANSI_N,
                                  kVK_ANSI_O, kVK_ANSI_P, kVK_ANSI_Q, kVK_ANSI_R, kVK_ANSI_S, kVK_ANSI_T, kVK_ANSI_U,
                                  kVK_ANSI_V, kVK_ANSI_W, kVK_ANSI_X, kVK_ANSI_Y, kVK_ANSI_Z};
        for (int i = 0; i < 26; ++i) k[std::string(1, letters[i])] = lk[i];
        const CGKeyCode dk[10] = {kVK_ANSI_0, kVK_ANSI_1, kVK_ANSI_2, kVK_ANSI_3, kVK_ANSI_4,
                                  kVK_ANSI_5, kVK_ANSI_6, kVK_ANSI_7, kVK_ANSI_8, kVK_ANSI_9};
        for (int i = 0; i < 10; ++i) k[std::string(1, static_cast<char>('0' + i))] = dk[i];
        return k;
    }();
    return m;
}

CGEventFlags ModifierFlag(CGKeyCode k) {
    switch (k) {
        case kVK_Command: return kCGEventFlagMaskCommand;
        case kVK_Shift: return kCGEventFlagMaskShift;
        case kVK_Option: return kCGEventFlagMaskAlternate;
        case kVK_Control: return kCGEventFlagMaskControl;
        case kVK_Function: return kCGEventFlagMaskSecondaryFn;
        default: return 0;
    }
}

}  // namespace

struct InputSink::Impl {
    CGEventSourceRef src = nullptr;
    CGRect bounds{};
    CGPoint pos{};
    std::set<int> held_buttons;
    std::set<CGKeyCode> held_keys;
    CGEventFlags flags = 0;

    ~Impl() {
        ReleaseAll();
        if (src) CFRelease(src);
    }

    void Post(CGEventRef e) {
        if (!e) return;
        CGEventSetIntegerValueField(e, kCGEventSourceUserData, kInjectedMarker);
        CGEventPost(kCGHIDEventTap, e);
        CFRelease(e);
    }
    static CGEventType DownType(int b) { return b == 0 ? kCGEventLeftMouseDown : b == 1 ? kCGEventRightMouseDown : kCGEventOtherMouseDown; }
    static CGEventType UpType(int b) { return b == 0 ? kCGEventLeftMouseUp : b == 1 ? kCGEventRightMouseUp : kCGEventOtherMouseUp; }
    static CGMouseButton Button(int b) { return b == 0 ? kCGMouseButtonLeft : b == 1 ? kCGMouseButtonRight : kCGMouseButtonCenter; }

    void MouseButton(int b, bool down, int click_state) {
        CGEventRef e = CGEventCreateMouseEvent(src, down ? DownType(b) : UpType(b), pos, Button(b));
        CGEventSetIntegerValueField(e, kCGMouseEventClickState, click_state);
        CGEventSetFlags(e, flags);
        Post(e);
        if (down) held_buttons.insert(b);
        else held_buttons.erase(b);
    }

    void Key(CGKeyCode k, bool down) {
        const CGEventFlags m = ModifierFlag(k);
        if (m) flags = down ? (flags | m) : (flags & ~m);
        CGEventRef e = CGEventCreateKeyboardEvent(src, k, down);
        CGEventSetFlags(e, flags);
        Post(e);
        if (down) held_keys.insert(k);
        else held_keys.erase(k);
    }

    void ReleaseAll() {
        for (int b : std::set<int>(held_buttons)) MouseButton(b, false, 1);
        for (CGKeyCode k : std::set<CGKeyCode>(held_keys)) Key(k, false);
        flags = 0;
    }
};

InputSink::InputSink() : impl_(std::make_unique<Impl>()) {}
InputSink::~InputSink() = default;

bool InputSink::Open(std::string* err) {
    if (!AXIsProcessTrusted()) {
        *err = "input injection is not allowed (System Settings → Privacy & Security → Accessibility)";
        return false;
    }
    impl_->src = CGEventSourceCreate(kCGEventSourceStatePrivate);
    if (!impl_->src) {
        *err = "CGEventSourceCreate failed";
        return false;
    }
    // our events do not suppress the user's own input for a moment (the default 0.25 s would)
    CGEventSourceSetLocalEventsSuppressionInterval(impl_->src, 0);
    impl_->bounds = CGDisplayBounds(CGMainDisplayID());
    CGEventRef cur = CGEventCreate(nullptr);
    impl_->pos = CGEventGetLocation(cur);
    CFRelease(cur);
    return true;
}

void InputSink::Move(double fx, double fy) {
    Impl& I = *impl_;
    I.pos = CGPointMake(I.bounds.origin.x + std::clamp(fx, 0.0, 1.0) * (I.bounds.size.width - 1),
                        I.bounds.origin.y + std::clamp(fy, 0.0, 1.0) * (I.bounds.size.height - 1));
    CGEventType t = kCGEventMouseMoved;
    CGMouseButton b = kCGMouseButtonLeft;
    if (I.held_buttons.count(0)) t = kCGEventLeftMouseDragged;
    else if (I.held_buttons.count(1)) t = kCGEventRightMouseDragged, b = kCGMouseButtonRight;
    else if (I.held_buttons.count(2)) t = kCGEventOtherMouseDragged, b = kCGMouseButtonCenter;
    CGEventRef e = CGEventCreateMouseEvent(I.src, t, I.pos, b);
    CGEventSetFlags(e, I.flags);
    I.Post(e);
}

void InputSink::Click(int button, int count) {
    for (int i = 1; i <= std::max(1, count); ++i) {
        impl_->MouseButton(button, true, i);
        Pause(8);
        impl_->MouseButton(button, false, i);
        if (i < count) Pause(40);
    }
}

void InputSink::Down(int button) { impl_->MouseButton(button, true, 1); }
void InputSink::Up(int button) { impl_->MouseButton(button, false, 1); }

void InputSink::Scroll(int dy, int dx) {  // wheel notches: dy > 0 up
    CGEventRef e = CGEventCreateScrollWheelEvent(impl_->src, kCGScrollEventUnitLine, 2, dy * 3, dx * 3);
    impl_->Post(e);
}

bool InputSink::Keys(const std::vector<std::string>& keys) {
    std::vector<CGKeyCode> codes;
    for (auto k : keys) {
        std::transform(k.begin(), k.end(), k.begin(), [](unsigned char c) { return std::tolower(c); });
        size_t start = 0;
        for (;;) {  // a single entry may itself be a chord ("cmd+c")
            const size_t p = k.find('+', start);
            std::string part = k.substr(start, p == std::string::npos ? std::string::npos : p - start);
            if (part.empty()) part = "plus";
            auto it = KeyNames().find(part);
            if (it == KeyNames().end()) return false;
            codes.push_back(it->second);
            if (p == std::string::npos) break;
            start = p + 1;
        }
    }
    for (CGKeyCode c : codes) impl_->Key(c, true), Pause(8);
    for (auto it = codes.rbegin(); it != codes.rend(); ++it) impl_->Key(*it, false), Pause(8);
    return true;
}

std::string InputSink::Type(const std::string& text) {
    // UTF-8 -> UTF-16, then one key down/up per character with its Unicode string (any layout, any character);
    // newline and tab as their keys, so they act as Return / Tab in every app
    NSString* s = [NSString stringWithUTF8String:text.c_str()];
    if (!s) return text;
    for (NSUInteger i = 0; i < s.length;) {
        const NSRange r = [s rangeOfComposedCharacterSequenceAtIndex:i];
        const unichar c0 = [s characterAtIndex:i];
        if (c0 == '\n' || c0 == '\r') {
            impl_->Key(kVK_Return, true), impl_->Key(kVK_Return, false);
        } else if (c0 == '\t') {
            impl_->Key(kVK_Tab, true), impl_->Key(kVK_Tab, false);
        } else {
            unichar buf[8];
            const NSUInteger n = std::min<NSUInteger>(r.length, 8);
            [s getCharacters:buf range:NSMakeRange(r.location, n)];
            for (bool down : {true, false}) {
                CGEventRef e = CGEventCreateKeyboardEvent(impl_->src, 0, down);
                CGEventKeyboardSetUnicodeString(e, n, buf);
                impl_->Post(e);
            }
        }
        Pause(6);
        i = r.location + r.length;
    }
    return "";
}

void InputSink::ReleaseAll() { impl_->ReleaseAll(); }

}  // namespace hd::input
