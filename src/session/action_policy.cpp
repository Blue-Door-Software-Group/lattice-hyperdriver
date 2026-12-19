#include "session/action_policy.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace hd {
namespace {

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> Keys(const nlohmann::ordered_json& p) {
    std::vector<std::string> out;
    const auto k = p.value("keys", nlohmann::ordered_json::array());
    if (!k.is_array()) return out;
    for (const auto& x : k) {
        if (!x.is_string()) continue;
        const std::string s = Lower(x.get<std::string>());
        size_t b = 0;
        for (;;) {  // "ctrl+enter" -> ctrl, enter (a lone "+" stays a key)
            const size_t e = s.find('+', b + 1);
            out.push_back(s.substr(b, e == std::string::npos ? std::string::npos : e - b));
            if (e == std::string::npos) break;
            b = e + 1;
        }
    }
    return out;
}

bool IsModifier(const std::string& k) {
    return k == "ctrl" || k == "control" || k == "alt" || k == "super" || k == "meta" || k == "win" || k == "cmd";
}

}  // namespace

bool ActionPolicy::IsInput(const std::string& n) {
    return n != "wait" && n != "terminate" && n != "answer" && n != "style_captions" && n != "zoom";
}

std::string ActionPolicy::Describe(const nlohmann::ordered_json& a) {
    const std::string n = a.value("name", "");
    const auto p = a.value("params", nlohmann::ordered_json::object());
    if (n == "type") {
        std::string t = p.value("text", "");
        if (t.size() > 80) t = t.substr(0, 77) + "...";
        return "type \"" + t + "\"";
    }
    if (n == "key") {
        std::string s;
        for (const auto& k : Keys(p)) s += (s.empty() ? "" : "+") + k;
        return "press " + s;
    }
    if (p.contains("coordinate")) return n + " at " + p["coordinate"].dump();
    return n;
}

PolicyVerdict ActionPolicy::Limits(const nlohmann::ordered_json& a, double px, double py, Clock::time_point now) {
    const std::string n = a.value("name", "");
    const auto p = a.value("params", nlohmann::ordered_json::object());
    if (n == "type" && p.value("text", "").size() > c_.max_type_chars)
        return {PolicyVerdict::kDrop, "text longer than the client's limit of " + std::to_string(c_.max_type_chars) + " characters"};
    if (n == "left_click_drag" && c_.max_drag < 1.0) {
        const auto c = p.value("coordinate", nlohmann::ordered_json::array());
        if (c.size() == 2 && c[0].is_number() && c[1].is_number()) {
            const double dx = (c[0].get<double>() + 0.5) / 1000 - px, dy = (c[1].get<double>() + 0.5) / 1000 - py;
            if (std::sqrt(dx * dx + dy * dy) / std::sqrt(2.0) > c_.max_drag)
                return {PolicyVerdict::kDrop, "drag longer than the client's limit"};
        }
    }
    if (IsInput(n) && c_.max_actions_per_s > 0) {
        while (!recent_.empty() && now - recent_.front() >= std::chrono::seconds(1)) recent_.pop_front();
        if (static_cast<double>(recent_.size()) + 1 > c_.max_actions_per_s)
            return {PolicyVerdict::kDrop, "more actions per second than the client allows"};
    }
    return {};
}

PolicyVerdict ActionPolicy::CheckApproved(const nlohmann::ordered_json& a, double px, double py, Clock::time_point now) {
    auto v = Limits(a, px, py, now);
    if (v.kind == PolicyVerdict::kRun && IsInput(a.value("name", ""))) recent_.push_back(now);
    return v;
}

PolicyVerdict ActionPolicy::Check(const nlohmann::ordered_json& a, double px, double py, const std::string& focus_app,
                                  const std::string& focus_title, Clock::time_point now) {
    const std::string n = a.value("name", "");
    if (!IsInput(n)) return {};
    PolicyVerdict v = Limits(a, px, py, now);
    if (v.kind != PolicyVerdict::kRun) return v;
    const std::string app = Lower(focus_app), title = Lower(focus_title);
    for (const auto& d : c_.deny_windows) {
        const std::string w = Lower(d);
        if (!w.empty() && (app.find(w) != std::string::npos || title.find(w) != std::string::npos))
            return {PolicyVerdict::kRefuse, "the user does not allow actions in " +
                                                (focus_app.empty() ? std::string("this window") : focus_app)};
    }
    const auto p = a.value("params", nlohmann::ordered_json::object());
    auto want = [&](const char* c) { return c_.confirm.count(c) > 0; };
    if (want("all")) v = {PolicyVerdict::kConfirm, "you asked to approve every action"};
    else if (n == "type" && want("type")) v = {PolicyVerdict::kConfirm, "you asked to approve typing"};
    else if (n == "key") {
        const auto ks = Keys(p);
        const bool mod = std::any_of(ks.begin(), ks.end(), IsModifier);
        const bool enter = std::find(ks.begin(), ks.end(), "enter") != ks.end() ||
                           std::find(ks.begin(), ks.end(), "return") != ks.end() ||
                           std::find(ks.begin(), ks.end(), "kp_enter") != ks.end();
        const bool del = std::find(ks.begin(), ks.end(), "delete") != ks.end() ||
                         std::find(ks.begin(), ks.end(), "del") != ks.end();
        if (enter && want("send")) v = {PolicyVerdict::kConfirm, "you asked to approve sending (Enter)"};
        else if (del && want("delete")) v = {PolicyVerdict::kConfirm, "you asked to approve deleting"};
        else if (mod && want("shortcut")) v = {PolicyVerdict::kConfirm, "you asked to approve keyboard shortcuts"};
    }
    if (n == "type" && want("send") && v.kind == PolicyVerdict::kRun) {
        const std::string t = p.value("text", "");
        if (!t.empty() && t.back() == '\n') v = {PolicyVerdict::kConfirm, "you asked to approve sending (Enter)"};
    }
    recent_.push_back(now);
    return v;
}

}  // namespace hd
