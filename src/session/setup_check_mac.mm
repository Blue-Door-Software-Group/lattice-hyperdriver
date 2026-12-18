// What this Mac still needs (PRD FR-C-04): the privacy permissions Hyperdriver uses. Each missing one names the
// System Settings pane; RequestMissing() asks macOS to show its prompts (and to list the app in those panes).

#include "session/setup_check.h"

#import <ApplicationServices/ApplicationServices.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreGraphics/CoreGraphics.h>

namespace hd {

std::vector<SetupItem> CheckSetup(bool) {
    std::vector<SetupItem> v;
    auto add = [&](const char* what, bool ok, bool required, const char* pane) {
        SetupItem it;
        it.what = what;
        it.ok = ok;
        it.required = required;
        it.detail = ok ? "allowed" : "not allowed yet";
        if (!ok) it.fix = std::string("System Settings → Privacy & Security → ") + pane + ": turn on Hyperdriver";
        v.push_back(it);
    };
    add("Screen capture", CGPreflightScreenCaptureAccess(), true, "Screen & System Audio Recording");
    add("Input injection", AXIsProcessTrusted(), true, "Accessibility");
    add("Override detection", CGPreflightListenEventAccess(), true, "Input Monitoring");
    add("Microphone", [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] == AVAuthorizationStatusAuthorized,
        false, "Microphone");
    return v;
}

std::string FormatSetup(const std::vector<SetupItem>& items) {
    std::string s;
    for (const auto& it : items) {
        s += (it.ok ? "ok      " : it.required ? "MISSING " : "missing ") + it.what + ": " + it.detail + "\n";
        if (!it.fix.empty()) s += "        " + it.fix + "\n";
    }
    return s;
}

void RequestMissingPermissions() {
    if (!CGPreflightScreenCaptureAccess()) CGRequestScreenCaptureAccess();
    if (!CGPreflightListenEventAccess()) CGRequestListenEventAccess();
    if (!AXIsProcessTrusted()) {
        NSDictionary* opts = @{(__bridge NSString*)kAXTrustedCheckOptionPrompt : @YES};
        AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opts);
    }
    if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] == AVAuthorizationStatusNotDetermined)
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL) {}];
}

}  // namespace hd
