#pragma once

// Which window has keyboard focus, for the window deny list (FR-C-56). Uses wlr-foreign-toplevel-management
// (wlroots compositors: labwc, sway, Wayfire, ...) on its own Wayland connection and thread. Where the compositor
// does not offer it, Available() is false and the deny list cannot be enforced (the client says so).

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hd::capture {

class FocusWatcher {
public:
    struct Window {
        std::string app_id, title;
    };
    FocusWatcher();
    ~FocusWatcher();
    bool Start(std::string* err);  // false when there is no Wayland display or no toplevel protocol
    void Stop();
    [[nodiscard]] bool Available() const { return available_; }
    [[nodiscard]] Window Focused() const;  // empty fields when none (e.g. the desktop)
    [[nodiscard]] std::vector<Window> Windows() const;  // every open window (tests: what is on the screen)
    void CloseApp(const std::string& app_id_part);       // asks every window whose app id contains it to close (tests)
    // An opaque token for the focused window (0: none), and a request to give it keyboard focus again (e.g. after
    // the user clicked the client's own panel). Activate returns false if that window is gone.
    [[nodiscard]] uint64_t FocusedToken() const;
    bool Activate(uint64_t token);

    struct State;

private:
    std::unique_ptr<State> s_;
    std::thread th_;
    std::atomic<bool> stop_{false};
    bool available_ = false;
};

}  // namespace hd::capture
