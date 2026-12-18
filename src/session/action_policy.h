#pragma once

// The client's own action checks (ADR 0001 D9: the client is the enforcement point). Local and network-free:
//   - limits (FR-C-45): actions per second, characters per type action, drag distance; over them -> dropped;
//   - the window deny list (FR-C-56): input actions while a listed window has focus -> refused;
//   - confirm-before-act categories chosen by the user (FR-C-55) -> the user approves first.
// The backend runs its own check too and may send an action as `pending` (held for confirmation) itself.

#include <chrono>
#include <deque>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <vector>

namespace hd {

struct PolicyConfig {
    double max_actions_per_s = 10;     // input actions in any one-second window
    size_t max_type_chars = 400;
    double max_drag = 1.0;             // drag distance as a fraction of the screen diagonal
    // confirm-before-act categories: "type" (any typing), "send" (Enter / ctrl+Enter: sending a message or form),
    // "delete" (Delete / shift+Delete), "shortcut" (key chords with ctrl, alt or super), "all" (every input action)
    std::set<std::string> confirm;
    std::vector<std::string> deny_windows;  // case-insensitive substrings of a window's app id or title
};

struct PolicyVerdict {
    enum Kind { kRun, kConfirm, kDrop, kRefuse } kind = kRun;
    std::string reason;
};

class ActionPolicy {
public:
    using Clock = std::chrono::steady_clock;
    explicit ActionPolicy(PolicyConfig c = {}) : c_(std::move(c)) {}
    void Set(PolicyConfig c) { c_ = std::move(c); }
    [[nodiscard]] const PolicyConfig& Config() const { return c_; }
    // `a`: an action message {name, params}; `pointer`: the pointer's last position (0..1) for the drag bound;
    // `focus_app` / `focus_title`: the focused window ("" if unknown). An action that runs or awaits confirmation
    // counts against the rate.
    PolicyVerdict Check(const nlohmann::ordered_json& a, double pointer_x, double pointer_y, const std::string& focus_app,
                        const std::string& focus_title, Clock::time_point now = Clock::now());
    // checks for an action the user has just approved: only the limits apply
    PolicyVerdict CheckApproved(const nlohmann::ordered_json& a, double pointer_x, double pointer_y,
                                Clock::time_point now = Clock::now());
    static bool IsInput(const std::string& name);  // everything but wait / terminate / answer
    static std::string Describe(const nlohmann::ordered_json& a);  // one line for the confirmation prompt

private:
    PolicyVerdict Limits(const nlohmann::ordered_json& a, double px, double py, Clock::time_point now);
    PolicyConfig c_;
    std::deque<Clock::time_point> recent_;
};

}  // namespace hd
