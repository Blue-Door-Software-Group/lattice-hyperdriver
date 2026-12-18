#include "input/focused_field.h"

#include <systemd/sd-bus.h>

#include <atomic>
#include <utility>
#include <vector>
#include <mutex>
#include <string>
#include <thread>

namespace hd::input {

// AT-SPI: the accessibility bus (its address from the session bus), focus events registered with the registry, each
// newly focused object's role and name resolved on this thread and kept for Describe().
struct FocusedField::Impl {
    std::thread th;
    std::atomic<bool> stop{false};
    std::mutex mu;
    std::string desc;
    sd_bus* bus = nullptr;
    std::string pending_sender, pending_path;  // the last object that gained focus, to resolve
    std::atomic<int> state{0};                 // 0 starting, 1 connected, -1 no accessibility bus
    std::atomic<bool> want_search{true};       // look the focus up in the background (at start, on window activation,
                                               // or when Describe() found nothing): Describe() never waits
    std::atomic<int> events{0};

    ~Impl() {
        stop = true;
        if (th.joinable()) th.join();
    }

    static int OnStateChanged(sd_bus_message* m, void* user, sd_bus_error*) {
        auto* I = static_cast<Impl*>(user);
        const char* kind = nullptr;
        int32_t d1 = 0, d2 = 0;
        if (sd_bus_message_read(m, "sii", &kind, &d1, &d2) < 0 || !kind) return 0;
        if (std::string(kind) != "focused" || d1 != 1) return 0;
        ++I->events;
        const char* sender = sd_bus_message_get_sender(m);
        const char* path = sd_bus_message_get_path(m);
        if (sender && path) I->pending_sender = sender, I->pending_path = path;
        return 0;
    }

    std::string GetString(const char* sender, const char* path, const char* prop) {
        sd_bus_error e = SD_BUS_ERROR_NULL;
        char* v = nullptr;
        std::string s;
        if (sd_bus_get_property_string(bus, sender, path, "org.a11y.atspi.Accessible", prop, &e, &v) >= 0 && v) s = v;
        free(v);
        sd_bus_error_free(&e);
        return s;
    }

    // an object's state bits (AT-SPI: ACTIVE = 1, FOCUSED = 12)
    bool HasState(const std::string& sender, const std::string& path, int bit) {
        sd_bus_message* r = nullptr;
        bool has = false;
        if (sd_bus_call_method(bus, sender.c_str(), path.c_str(), "org.a11y.atspi.Accessible", "GetState", nullptr, &r,
                               "") >= 0 &&
            sd_bus_message_enter_container(r, 'a', "u") > 0) {
            uint32_t w[2] = {0, 0};
            for (int i = 0; i < 2 && sd_bus_message_read(r, "u", &w[i]) > 0; ++i) {
            }
            has = (w[bit / 32] >> (bit % 32)) & 1u;
        }
        sd_bus_message_unref(r);
        return has;
    }
    std::vector<std::pair<std::string, std::string>> Children(const std::string& sender, const std::string& path) {
        std::vector<std::pair<std::string, std::string>> v;
        sd_bus_message* r = nullptr;
        if (sd_bus_call_method(bus, sender.c_str(), path.c_str(), "org.a11y.atspi.Accessible", "GetChildren", nullptr, &r,
                               "") >= 0 &&
            sd_bus_message_enter_container(r, 'a', "(so)") > 0) {
            const char *s = nullptr, *p = nullptr;
            while (sd_bus_message_read(r, "(so)", &s, &p) > 0) v.push_back({s, p});
        }
        sd_bus_message_unref(r);
        return v;
    }
    // focus never changed since we started listening: find the focused object in the active window (bounded)
    void Search() {
        int budget = 3000;
        for (const auto& app : Children("org.a11y.atspi.Registry", "/org/a11y/atspi/accessible/root"))
            for (const auto& win : Children(app.first, app.second)) {
                if (--budget < 0 || !HasState(win.first, win.second, 1)) continue;  // the active window only
                std::vector<std::pair<std::string, std::string>> stack{win};
                while (!stack.empty() && --budget > 0) {
                    auto o = stack.back();
                    stack.pop_back();
                    if (HasState(o.first, o.second, 12)) {
                        pending_sender = o.first, pending_path = o.second;
                        Resolve();
                        return;
                    }
                    for (auto& c : Children(o.first, o.second)) stack.push_back(std::move(c));
                }
            }
    }

    // the name of the label that names this object ("Name:" beside a file-name box); AT-SPI LABELLED_BY = 15
    std::string LabelledBy(const std::string& sender, const std::string& path) {
        sd_bus_message* r = nullptr;
        std::string label;
        if (sd_bus_call_method(bus, sender.c_str(), path.c_str(), "org.a11y.atspi.Accessible", "GetRelationSet",
                               nullptr, &r, "") >= 0 &&
            sd_bus_message_enter_container(r, 'a', "(ua(so))") > 0) {
            while (label.empty() && sd_bus_message_enter_container(r, 'r', "ua(so)") > 0) {
                uint32_t type = 0;
                sd_bus_message_read(r, "u", &type);
                if (sd_bus_message_enter_container(r, 'a', "(so)") > 0) {
                    const char *s = nullptr, *p = nullptr;
                    while (sd_bus_message_read(r, "(so)", &s, &p) > 0)
                        if (type == 15 && label.empty()) label = GetString(s, p, "Name");
                    sd_bus_message_exit_container(r);
                }
                sd_bus_message_exit_container(r);
            }
        }
        sd_bus_message_unref(r);
        while (!label.empty() && (label.back() == ':' || label.back() == ' ')) label.pop_back();  // "Name:" -> "Name"
        return label;
    }
    // one of the object's attributes (GTK: "placeholder-text")
    std::string Attribute(const std::string& sender, const std::string& path, const char* key) {
        sd_bus_message* r = nullptr;
        std::string v;
        if (sd_bus_call_method(bus, sender.c_str(), path.c_str(), "org.a11y.atspi.Accessible", "GetAttributes", nullptr,
                               &r, "") >= 0 &&
            sd_bus_message_enter_container(r, 'a', "{ss}") > 0) {
            const char *k = nullptr, *val = nullptr;
            while (sd_bus_message_read(r, "{ss}", &k, &val) > 0)
                if (k && val && std::string(k) == key) v = val;
        }
        sd_bus_message_unref(r);
        return v;
    }

    void Resolve() {
        const std::string sender = pending_sender, path = pending_path;
        pending_sender.clear();
        sd_bus_error e = SD_BUS_ERROR_NULL;
        sd_bus_message* r = nullptr;
        std::string role;
        if (sd_bus_call_method(bus, sender.c_str(), path.c_str(), "org.a11y.atspi.Accessible", "GetRoleName", &e, &r,
                               "") >= 0) {
            const char* s = nullptr;
            if (sd_bus_message_read(r, "s", &s) >= 0 && s) role = s;
        }
        sd_bus_message_unref(r);
        sd_bus_error_free(&e);
        std::string name = GetString(sender.c_str(), path.c_str(), "Name");
        if (name.empty()) name = LabelledBy(sender, path);
        if (name.empty()) name = Attribute(sender, path, "placeholder-text");
        if (name.empty()) name = GetString(sender.c_str(), path.c_str(), "Description");
        // AT-SPI calls a single-line entry "text"; say "text field" like the rest of the world
        if (role == "text" || role == "entry") role = "text field";
        std::string d = role.empty() ? "element" : role;
        if (!name.empty()) d += " '" + name.substr(0, 60) + "'";
        std::lock_guard<std::mutex> g(mu);
        desc = d;
    }

    void Run() {
        sd_bus* session = nullptr;
        if (sd_bus_open_user(&session) < 0) return;
        sd_bus_error e = SD_BUS_ERROR_NULL;
        sd_bus_message* r = nullptr;
        std::string addr;
        if (sd_bus_call_method(session, "org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress", &e, &r, "") >= 0) {
            const char* a = nullptr;
            if (sd_bus_message_read(r, "s", &a) >= 0 && a) addr = a;
        }
        sd_bus_message_unref(r);
        sd_bus_error_free(&e);
        sd_bus_unref(session);
        if (addr.empty()) {  // no accessibility bus: nothing to report
            state = -1;
            return;
        }
        if (sd_bus_new(&bus) < 0) return;
        sd_bus_set_address(bus, addr.c_str());
        sd_bus_set_bus_client(bus, 1);
        if (sd_bus_start(bus) < 0) {
            bus = sd_bus_unref(bus);
            return;
        }
        // apps only send the events someone registered for (two method signatures across AT-SPI versions)
        const char* ev = "object:state-changed:focused";
        if (sd_bus_call_method(bus, "org.a11y.atspi.Registry", "/org/a11y/atspi/registry", "org.a11y.atspi.Registry",
                               "RegisterEvent", nullptr, nullptr, "sass", ev, 0, "") < 0)
            sd_bus_call_method(bus, "org.a11y.atspi.Registry", "/org/a11y/atspi/registry", "org.a11y.atspi.Registry",
                               "RegisterEvent", nullptr, nullptr, "s", ev);
        sd_bus_call_method(bus, "org.a11y.atspi.Registry", "/org/a11y/atspi/registry", "org.a11y.atspi.Registry",
                           "RegisterEvent", nullptr, nullptr, "sass", "window:activate", 0, "");
        sd_bus_slot* slot = nullptr;
        sd_bus_match_signal(bus, &slot, nullptr, nullptr, "org.a11y.atspi.Event.Object", "StateChanged", OnStateChanged,
                            this);
        sd_bus_slot* wslot = nullptr;  // another window came to the front: its focused field is not known yet
        sd_bus_match_signal(
            bus, &wslot, nullptr, nullptr, "org.a11y.atspi.Event.Window", "Activate",
            [](sd_bus_message*, void* u, sd_bus_error*) {
                static_cast<Impl*>(u)->want_search = true;
                return 0;
            },
            this);
        state = 1;
        while (!stop) {
            while (sd_bus_process(bus, nullptr) > 0) {
            }
            if (!pending_sender.empty()) Resolve();
            if (want_search.exchange(false) && pending_sender.empty()) Search();
            sd_bus_wait(bus, 100000);  // µs: events wake it at once; this only paces the background look-ups
        }
        sd_bus_slot_unref(slot);
        sd_bus_slot_unref(wslot);
        bus = sd_bus_flush_close_unref(bus);
    }
};

FocusedField::FocusedField() : impl_(std::make_unique<Impl>()) {}
FocusedField::~FocusedField() = default;

void FocusedField::Start() {
    if (!impl_->th.joinable()) impl_->th = std::thread([this]() { impl_->Run(); });
}

std::string FocusedField::Status() {
    const int s = impl_->state.load();
    return s == 1 ? "accessibility bus connected, " + std::to_string(impl_->events.load()) + " focus event(s)"
           : s < 0 ? "no accessibility bus (install at-spi2-core)"
                   : "accessibility bus: starting";
}

std::string FocusedField::Describe() {  // never waits: what the watcher knows now, or ""
    Impl& I = *impl_;
    std::lock_guard<std::mutex> g(I.mu);
    if (I.desc.empty()) I.want_search = true;  // look it up in the background for next time
    return I.desc;
}

}  // namespace hd::input
