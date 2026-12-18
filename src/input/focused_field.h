#pragma once

// What has the keyboard focus, in a few words, for the result of a "type" action: "text field 'Name'",
// "search field 'Search'", "push button 'Save'". Lets the agent see where its typing went (seen: a file name typed
// into a save dialog's search field again and again while the Save button stayed disabled). "" when unknown.
// Linux: AT-SPI (focus events on the accessibility bus; GTK apps by default, apps that need accessibility switched on
// report nothing). macOS: the Accessibility API's focused element.

#include <memory>
#include <string>

namespace hd::input {

class FocusedField {
public:
    FocusedField();
    ~FocusedField();
    void Start();                          // best effort: without an accessibility bus Describe() stays ""
    [[nodiscard]] std::string Describe();  // the element with the keyboard focus now; never waits ("" if not known yet)
    [[nodiscard]] std::string Status();    // diagnostics: connected or not, focus events seen
    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace hd::input
