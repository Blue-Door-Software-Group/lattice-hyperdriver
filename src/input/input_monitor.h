#pragma once

// Watches the user's own keyboards and pointers (ADR 0001 D12 InputMonitor) and skips the agent's injected input:
// any physical input means the user is acting (override); Escape twice within 400 ms is the kill switch.
// Linux (input_monitor_linux.cpp): evdev (needs the `input` group), skipping our own uinput devices; the same under
// any Wayland compositor or X11, and whatever window has focus.

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>

namespace hd::input {

class InputMonitor {
public:
    using Clock = std::chrono::steady_clock;
    // what the user did: moved the pointer (or touched a touchpad), pressed a pointer button or turned the wheel, or
    // pressed a key. Releases are not reported: they end something already reported (and a click on the panel's own
    // Carry on button must not take control back on its release).
    enum class Kind { kMotion, kPointer, kKey };
    std::function<void(Clock::time_point, Kind)> on_input;
    std::function<void()> on_kill;                     // Escape, Escape
    // push-to-talk (FR-C-31): this key held = talking; it is not counted as the user taking control
    std::function<void(bool down)> on_ptt;
    void SetPushToTalkKey(int code) { ptt_code_ = code; }  // evdev key code, -1: none
    static int KeyCode(const std::string& name);           // "rightctrl", "rightalt", "f9".."f12", "scrolllock",
                                                           // "pause", "menu"; -1 if unknown
    ~InputMonitor();
    bool Start(std::string* err);
    void Stop();
    [[nodiscard]] Clock::time_point LastInput() const { return Clock::time_point(Clock::duration(last_.load())); }
    // for the platform files: the user's input just now; the push-to-talk key code
    void Touch(Clock::time_point t) { last_ = t.time_since_epoch().count(); }
    [[nodiscard]] int PushToTalkKey() const { return ptt_code_.load(); }

private:
    void Loop();
    std::thread th_;
    std::atomic<bool> stop_{false};
    std::atomic<Clock::rep> last_{0};
    std::atomic<int> ptt_code_{-1};
    [[maybe_unused]] void* native_ = nullptr;  // platform state (macOS: the event tap's run loop), platform file
};

}  // namespace hd::input
