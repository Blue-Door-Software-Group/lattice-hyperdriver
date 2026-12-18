// macOS focus watcher (docs/mac-client.md, milestone 4): the frontmost app (NSWorkspace) and its frontmost window's
// title (CGWindowList; titles need Screen Recording, which the app has for capture). Read on demand, so no thread.
// The token is the app's process id; Activate brings that app back to the front (focus restore after the panel).
// CloseApp asks an app to quit (tests only).

#include "capture/focus_watcher.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

namespace hd::capture {

struct FocusWatcher::State {};

namespace {

// every ordinary on-screen window, front to back: (pid, app name, title)
struct Win {
    pid_t pid;
    std::string app, title;
};
std::vector<Win> ListWindows() {
    std::vector<Win> v;
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                                 kCGNullWindowID);
    if (!list) return v;
    for (NSDictionary* w in (__bridge NSArray*)list) {
        if ([w[(id)kCGWindowLayer] intValue] != 0) continue;
        NSString* app = w[(id)kCGWindowOwnerName];
        NSString* title = w[(id)kCGWindowName];
        v.push_back({[w[(id)kCGWindowOwnerPID] intValue], app ? app.UTF8String : "", title ? title.UTF8String : ""});
    }
    CFRelease(list);
    return v;
}

}  // namespace

FocusWatcher::FocusWatcher() = default;
FocusWatcher::~FocusWatcher() = default;

bool FocusWatcher::Start(std::string*) {
    available_ = true;
    return true;
}

void FocusWatcher::Stop() {}

FocusWatcher::Window FocusWatcher::Focused() const {
    @autoreleasepool {
        NSRunningApplication* front = [NSWorkspace sharedWorkspace].frontmostApplication;
        if (!front) return {};
        Window w{front.bundleIdentifier ? front.bundleIdentifier.UTF8String : (front.localizedName ? front.localizedName.UTF8String : ""), ""};
        for (const auto& x : ListWindows())
            if (x.pid == front.processIdentifier) {
                w.title = x.title;
                break;
            }
        return w;
    }
}

uint64_t FocusWatcher::FocusedToken() const {
    NSRunningApplication* front = [NSWorkspace sharedWorkspace].frontmostApplication;
    return front ? static_cast<uint64_t>(front.processIdentifier) : 0;
}

bool FocusWatcher::Activate(uint64_t token) {
    NSRunningApplication* app = [NSRunningApplication runningApplicationWithProcessIdentifier:static_cast<pid_t>(token)];
    return app && [app activateWithOptions:0];
}

std::vector<FocusWatcher::Window> FocusWatcher::Windows() const {
    std::vector<Window> v;
    for (const auto& x : ListWindows()) v.push_back({x.app, x.title});
    return v;
}

void FocusWatcher::CloseApp(const std::string& part) {
    for (NSRunningApplication* a in [NSWorkspace sharedWorkspace].runningApplications) {
        NSString* id = a.bundleIdentifier ?: a.localizedName;
        if (id && std::string(id.UTF8String).find(part) != std::string::npos) [a terminate];
    }
}

}  // namespace hd::capture
