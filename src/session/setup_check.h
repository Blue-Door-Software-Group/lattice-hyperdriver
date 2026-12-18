#pragma once

// What this computer still needs before Hyperdriver can work (PRD FR-C-04): input injection, override detection,
// screen capture, the microphone. Each check says what is wrong and the one-time fix.

#include <string>
#include <vector>

namespace hd {

struct SetupItem {
    std::string what;  // "Input injection", ...
    bool ok = false;
    bool required = true;  // false: a feature works without it (e.g. the microphone)
    std::string detail;    // what was found
    std::string fix;       // how to fix it ("" when ok)
};

std::vector<SetupItem> CheckSetup(bool check_capture = true);
std::string FormatSetup(const std::vector<SetupItem>& items);  // plain text, one block per item
#ifdef __APPLE__
// macOS: ask the system to show its permission prompts for what is still missing (and list the app in the panes)
void RequestMissingPermissions();
#endif

}  // namespace hd
