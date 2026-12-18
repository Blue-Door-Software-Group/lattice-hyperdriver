// What the agent should know about this Mac (the `environment` sentence in hello): the macOS version, Cmd shortcuts,
// the default browser, and the apps for text files and folders.

#include "session/environment.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

namespace hd {

namespace {

// the app that opens `url` (or files of `uti`), by its display name ("" if none)
std::string AppFor(NSURL* url) {
    NSURL* app = [[NSWorkspace sharedWorkspace] URLForApplicationToOpenURL:url];
    if (!app) return "";
    NSString* name = [[NSFileManager defaultManager] displayNameAtPath:app.path];
    if ([name hasSuffix:@".app"]) name = [name substringToIndex:name.length - 4];
    return name ? std::string(name.UTF8String) : "";
}

}  // namespace

std::string DescribeComputer() {
    @autoreleasepool {
        NSOperatingSystemVersion v = [NSProcessInfo processInfo].operatingSystemVersion;
        std::string env = "The computer is a Mac running macOS " + std::to_string(v.majorVersion) + "." +
                          std::to_string(v.minorVersion) +
                          ". Keyboard shortcuts use Cmd (cmd+c copies, cmd+l is the address bar, cmd+w closes a tab "
                          "or window, cmd+q quits an app, cmd+space opens Spotlight to start an app by name).";
        const std::string browser = AppFor([NSURL URLWithString:@"https://example.com"]);
        if (!browser.empty()) env += " The web browser is " + browser + ".";
        NSString* tmp = [NSTemporaryDirectory() stringByAppendingPathComponent:@"hd-env.txt"];
        [@"" writeToFile:tmp atomically:NO encoding:NSUTF8StringEncoding error:nil];
        const std::string text = AppFor([NSURL fileURLWithPath:tmp]);
        [[NSFileManager defaultManager] removeItemAtPath:tmp error:nil];
        std::string apps;
        if (!text.empty()) apps += "text files open in " + text;
        apps += std::string(apps.empty() ? "" : "; ") + "file manager: Finder; terminal: Terminal";
        env += " Installed apps: " + apps + ".";
        return env.substr(0, 590);
    }
}

}  // namespace hd
