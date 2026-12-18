// Unit checks for the client's action policy (limits, confirm-before-act categories, window deny list).
#include <cstdio>

#include "session/action_policy.h"

using hd::ActionPolicy;
using hd::PolicyConfig;
using hd::PolicyVerdict;
using json = nlohmann::ordered_json;

int main() {
    int fails = 0;
    const char* names[] = {"run", "confirm", "drop", "refuse"};
    auto expect = [&](const char* what, PolicyVerdict v, PolicyVerdict::Kind want) {
        const bool ok = v.kind == want;
        fails += !ok;
        std::printf("%s %-58s -> %-7s %s\n", ok ? "ok  " : "FAIL", what, names[v.kind], v.reason.c_str());
    };
    auto A = [](const char* name, json params) { return json{{"name", name}, {"params", params}}; };
    const auto t0 = ActionPolicy::Clock::now();
    int ms = 0;
    auto at = [&]() { return t0 + std::chrono::milliseconds(ms += 200); };  // 5 per second: under the rate limit

    {
        ActionPolicy p;  // defaults: no categories, no deny list
        expect("click, defaults", p.Check(A("left_click", {{"coordinate", {10, 10}}}), .5, .5, "", "", at()), PolicyVerdict::kRun);
        expect("type, defaults", p.Check(A("type", {{"text", "hello"}}), .5, .5, "", "", at()), PolicyVerdict::kRun);
        expect("type 401 chars", p.Check(A("type", {{"text", std::string(401, 'a')}}), .5, .5, "", "", at()), PolicyVerdict::kDrop);
        expect("enter, defaults", p.Check(A("key", {{"keys", {"enter"}}}), .5, .5, "", "", at()), PolicyVerdict::kRun);
    }
    {
        PolicyConfig c;
        c.confirm = {"send", "delete"};
        ActionPolicy p(c);
        expect("send: enter", p.Check(A("key", {{"keys", {"enter"}}}), .5, .5, "", "", at()), PolicyVerdict::kConfirm);
        expect("send: ctrl+enter (one string)", p.Check(A("key", {{"keys", {"ctrl+enter"}}}), .5, .5, "", "", at()), PolicyVerdict::kConfirm);
        expect("send: typed text ending in newline", p.Check(A("type", {{"text", "hi\n"}}), .5, .5, "", "", at()), PolicyVerdict::kConfirm);
        expect("send: plain typing", p.Check(A("type", {{"text", "hi"}}), .5, .5, "", "", at()), PolicyVerdict::kRun);
        expect("delete: shift+delete", p.Check(A("key", {{"keys", {"shift", "delete"}}}), .5, .5, "", "", at()), PolicyVerdict::kConfirm);
        expect("send+delete: ctrl+l", p.Check(A("key", {{"keys", {"ctrl", "l"}}}), .5, .5, "", "", at()), PolicyVerdict::kRun);
        expect("wait never asks", p.Check(A("wait", {{"time", 1}}), .5, .5, "", "", at()), PolicyVerdict::kRun);
    }
    {
        PolicyConfig c;
        c.confirm = {"type", "shortcut"};
        ActionPolicy p(c);
        expect("type: typing", p.Check(A("type", {{"text", "hi"}}), .5, .5, "", "", at()), PolicyVerdict::kConfirm);
        expect("shortcut: ctrl+w", p.Check(A("key", {{"keys", {"ctrl", "w"}}}), .5, .5, "", "", at()), PolicyVerdict::kConfirm);
        expect("shortcut: plain tab", p.Check(A("key", {{"keys", {"tab"}}}), .5, .5, "", "", at()), PolicyVerdict::kRun);
        expect("shortcut: ctrl and + (zoom)", p.Check(A("key", {{"keys", {"ctrl", "+"}}}), .5, .5, "", "", at()), PolicyVerdict::kConfirm);
    }
    {
        PolicyConfig c;
        c.confirm = {"all"};
        ActionPolicy p(c);
        expect("all: click", p.Check(A("left_click", {{"coordinate", {1, 1}}}), .5, .5, "", "", at()), PolicyVerdict::kConfirm);
        expect("all: terminate", p.Check(A("terminate", {{"status", "success"}}), .5, .5, "", "", at()), PolicyVerdict::kRun);
    }
    {
        PolicyConfig c;
        c.deny_windows = {"KeePassXC", "bank"};
        ActionPolicy p(c);
        expect("deny: keepassxc focused", p.Check(A("left_click", {{"coordinate", {1, 1}}}), .5, .5, "org.keepassxc.KeePassXC", "db", at()), PolicyVerdict::kRefuse);
        expect("deny: title contains Bank", p.Check(A("type", {{"text", "x"}}), .5, .5, "chromium", "My Bank - Login", at()), PolicyVerdict::kRefuse);
        expect("deny: other window", p.Check(A("type", {{"text", "x"}}), .5, .5, "chromium", "Wikipedia", at()), PolicyVerdict::kRun);
        expect("deny: wait in denied window", p.Check(A("wait", {{"time", 1}}), .5, .5, "keepassxc", "", at()), PolicyVerdict::kRun);
    }
    {
        PolicyConfig c;
        c.max_drag = 0.25;
        ActionPolicy p(c);
        expect("drag 0.1 of the diagonal", p.Check(A("left_click_drag", {{"coordinate", {600, 600}}}), .5, .5, "", "", at()), PolicyVerdict::kRun);
        expect("drag corner to corner", p.Check(A("left_click_drag", {{"coordinate", {999, 999}}}), 0, 0, "", "", at()), PolicyVerdict::kDrop);
    }
    {
        ActionPolicy p;  // rate: 10 per second
        int dropped = 0;
        for (int i = 0; i < 11; ++i)
            dropped += p.Check(A("mouse_move", {{"coordinate", {1, 1}}}), .5, .5, "", "", t0 + std::chrono::milliseconds(i))
                           .kind == PolicyVerdict::kDrop;
        const bool later = p.Check(A("mouse_move", {{"coordinate", {1, 1}}}), .5, .5, "", "", t0 + std::chrono::milliseconds(1001))
                               .kind == PolicyVerdict::kRun;
        const bool ok = dropped == 1 && later;
        fails += !ok;
        std::printf("%s rate: %d of 11 dropped in one second; allowed a second later: %d\n", ok ? "ok  " : "FAIL", dropped, later);
    }
    std::printf("%s (%d failure(s))\n", fails ? "FAILED" : "PASSED", fails);
    return fails ? 1 : 0;
}
