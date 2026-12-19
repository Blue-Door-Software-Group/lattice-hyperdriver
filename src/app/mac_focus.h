#pragma once

// macOS: the panel is an ordinary app window, so it takes the keyboard when it is clicked or launched. After the
// user sends an instruction (or leaves the panel) the app steps back and the previous app has the keyboard again.

namespace hd::mac {

void YieldKeyboardFocus();
// the overlay window (status pill, say bubble, marks): above other windows and full-screen apps, on every Space,
// never takes the mouse or the keyboard. ScreenCaptureKit leaves it out of the frames (this app is excluded).
void ConfigureOverlay(unsigned long long native_view);
// the badge and its cards: above other windows and full-screen apps, on every Space, and they take clicks
void ConfigureControl(unsigned long long native_view);
// keep macOS from napping the app (App Nap throttles the timers and networking of apps the user is not looking at;
// the agent watches the screen in real time)
void PreventAppNap();

}  // namespace hd::mac
