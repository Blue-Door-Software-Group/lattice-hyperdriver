#pragma once

// Watches the physical keyboards and pointers (evdev, needs the `input` group) and skips our own uinput devices:
// any physical input means the user is acting (override); Escape twice within 400 ms is the kill switch. Works the
// same under any Wayland compositor or X11, and whatever window has focus.

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>

namespace hd::input {

class EvdevMonitor {
public:
    using Clock = std::chrono::steady_clock;
    std::function<void(Clock::time_point)> on_input;  // any physical key / button / motion / wheel
    std::function<void()> on_kill;                     // Escape, Escape
    ~EvdevMonitor();
    bool Start(std::string* err);
    void Stop();
    [[nodiscard]] Clock::time_point LastInput() const { return Clock::time_point(Clock::duration(last_.load())); }

private:
    void Loop();
    std::thread th_;
    std::atomic<bool> stop_{false};
    std::atomic<Clock::rep> last_{0};
};

}  // namespace hd::input
