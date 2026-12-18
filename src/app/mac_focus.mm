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

}  // namespace hd::mac
