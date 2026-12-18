#pragma once

// macOS: the panel is an ordinary app window, so it takes the keyboard when it is clicked or launched. After the
// user sends an instruction (or leaves the panel) the app steps back and the previous app has the keyboard again.

namespace hd::mac {

void YieldKeyboardFocus();

}  // namespace hd::mac
