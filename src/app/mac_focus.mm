#include "app/mac_focus.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#include <unistd.h>

namespace hd::mac {

void YieldKeyboardFocus() {
    if (!NSApp.isActive) return;
    // the frontmost normal window of another app (the list is front to back); activating its app gives it the
    // keyboard and leaves the panel where it is
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                                 kCGNullWindowID);
    if (!list) return;
    pid_t target = 0;
    for (NSDictionary* w in (__bridge NSArray*)list) {
        const int layer = [w[(id)kCGWindowLayer] intValue];
        const pid_t pid = [w[(id)kCGWindowOwnerPID] intValue];
        if (layer != 0 || pid == getpid()) continue;  // layer 0: ordinary app windows (not the menu bar, Dock, ...)
        target = pid;
        break;
    }
    CFRelease(list);
    NSRunningApplication* app = target ? [NSRunningApplication runningApplicationWithProcessIdentifier:target] : nil;
    if (app) [app activateWithOptions:0];
    else [NSApp deactivate];
}

void ConfigureOverlay(unsigned long long native_view) {
    NSView* v = (__bridge NSView*)reinterpret_cast<void*>(native_view);
    NSWindow* w = v.window;
    if (!w) return;
    w.level = NSStatusWindowLevel;
    w.ignoresMouseEvents = YES;
    w.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
                           NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
    w.hasShadow = NO;
    // Qt makes tool windows NSPanels, which hide whenever another app is active: ours stay up
    if ([w isKindOfClass:[NSPanel class]]) ((NSPanel*)w).hidesOnDeactivate = NO;
}

void PreventAppNap() {
    static id activity = nil;
    if (activity) return;
    activity = [[NSProcessInfo processInfo]
        beginActivityWithOptions:(NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical)
                          reason:@"Hyperdriver watches the screen in real time"];
}

void ConfigureControl(unsigned long long native_view) {
    NSView* v = (__bridge NSView*)reinterpret_cast<void*>(native_view);
    NSWindow* w = v.window;
    if (!w) return;
    w.level = NSStatusWindowLevel + 1;  // over the overlay
    w.ignoresMouseEvents = NO;
    w.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary |
                           NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
    w.hasShadow = NO;
    // Qt makes tool windows NSPanels, which hide whenever another app is active: ours stay up
    if ([w isKindOfClass:[NSPanel class]]) ((NSPanel*)w).hidesOnDeactivate = NO;
}

}  // namespace hd::mac
