#include "capture/focus_watcher.h"

#include <poll.h>
#include <wayland-client.h>

#include <cstring>
#include <map>
#include <vector>

#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

namespace hd::capture {

struct FocusWatcher::State {
    wl_display* dpy = nullptr;
    wl_registry* reg = nullptr;
    zwlr_foreign_toplevel_manager_v1* mgr = nullptr;
    wl_seat* seat = nullptr;
    uint64_t activate = 0;  // a pending Activate (watcher thread does it), under mu
    std::vector<std::string> close_apps;  // pending CloseApp requests (app id substrings), under mu
    struct Top {
        std::string app_id, title;
        bool activated = false;
        // pending until `done`
        std::string p_app_id, p_title;
        bool p_activated = false, p_state = false;
    };
    std::map<zwlr_foreign_toplevel_handle_v1*, Top> tops;
    mutable std::mutex mu;
    Window focused;
    uint64_t focused_token = 0;
    std::vector<Window> all;

    void Recompute() {
        Window w;
        uint64_t tok = 0;
        std::vector<Window> v;
        for (const auto& [h, t] : tops) {
            if (t.activated) w = {t.app_id, t.title}, tok = reinterpret_cast<uintptr_t>(h);
            if (!t.app_id.empty() || !t.title.empty()) v.push_back({t.app_id, t.title});
        }
        std::lock_guard<std::mutex> g(mu);
        focused = w;
        focused_token = tok;
        all = std::move(v);
    }
};

namespace {

using S = FocusWatcher::State;

void OnTitle(void* d, zwlr_foreign_toplevel_handle_v1* h, const char* t) { static_cast<S*>(d)->tops[h].p_title = t; }
void OnAppId(void* d, zwlr_foreign_toplevel_handle_v1* h, const char* a) { static_cast<S*>(d)->tops[h].p_app_id = a; }
void OnOutputEnter(void*, zwlr_foreign_toplevel_handle_v1*, wl_output*) {}
void OnOutputLeave(void*, zwlr_foreign_toplevel_handle_v1*, wl_output*) {}
void OnState(void* d, zwlr_foreign_toplevel_handle_v1* h, wl_array* st) {
    auto& t = static_cast<S*>(d)->tops[h];
    t.p_activated = false;
    t.p_state = true;
    const auto* v = static_cast<const uint32_t*>(st->data);
    for (size_t i = 0; i < st->size / sizeof(uint32_t); ++i)
        if (v[i] == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) t.p_activated = true;
}
void OnDone(void* d, zwlr_foreign_toplevel_handle_v1* h) {
    auto* s = static_cast<S*>(d);
    auto& t = s->tops[h];
    if (!t.p_title.empty()) t.title = t.p_title;
    if (!t.p_app_id.empty()) t.app_id = t.p_app_id;
    if (t.p_state) t.activated = t.p_activated;
    t.p_title.clear();
    t.p_app_id.clear();
    t.p_state = false;
    s->Recompute();
}
void OnClosed(void* d, zwlr_foreign_toplevel_handle_v1* h) {
    auto* s = static_cast<S*>(d);
    s->tops.erase(h);
    zwlr_foreign_toplevel_handle_v1_destroy(h);
    s->Recompute();
}
void OnParent(void*, zwlr_foreign_toplevel_handle_v1*, zwlr_foreign_toplevel_handle_v1*) {}
const zwlr_foreign_toplevel_handle_v1_listener kHandle = {OnTitle, OnAppId, OnOutputEnter, OnOutputLeave,
                                                          OnState, OnDone,  OnClosed,      OnParent};

void OnToplevel(void* d, zwlr_foreign_toplevel_manager_v1*, zwlr_foreign_toplevel_handle_v1* h) {
    static_cast<S*>(d)->tops[h];
    zwlr_foreign_toplevel_handle_v1_add_listener(h, &kHandle, d);
}
void OnFinished(void*, zwlr_foreign_toplevel_manager_v1*) {}
const zwlr_foreign_toplevel_manager_v1_listener kMgr = {OnToplevel, OnFinished};

void OnGlobal(void* d, wl_registry* r, uint32_t name, const char* iface, uint32_t ver) {
    auto* s = static_cast<S*>(d);
    if (std::strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name) == 0 && !s->mgr) {
        s->mgr = static_cast<zwlr_foreign_toplevel_manager_v1*>(
            wl_registry_bind(r, name, &zwlr_foreign_toplevel_manager_v1_interface, ver < 3 ? ver : 3));
        zwlr_foreign_toplevel_manager_v1_add_listener(s->mgr, &kMgr, d);
    } else if (std::strcmp(iface, wl_seat_interface.name) == 0 && !s->seat) {
        s->seat = static_cast<wl_seat*>(wl_registry_bind(r, name, &wl_seat_interface, 1));
    }
}
void OnGlobalRemove(void*, wl_registry*, uint32_t) {}
const wl_registry_listener kReg = {OnGlobal, OnGlobalRemove};

}  // namespace

FocusWatcher::FocusWatcher() = default;
FocusWatcher::~FocusWatcher() { Stop(); }

bool FocusWatcher::Start(std::string* err) {
    s_ = std::make_unique<State>();
    s_->dpy = wl_display_connect(nullptr);
    if (!s_->dpy) {
        *err = "no Wayland display";
        return false;
    }
    s_->reg = wl_display_get_registry(s_->dpy);
    wl_registry_add_listener(s_->reg, &kReg, s_.get());
    wl_display_roundtrip(s_->dpy);
    if (!s_->mgr) {
        *err = "the compositor does not tell which window has focus (no wlr-foreign-toplevel-management)";
        wl_registry_destroy(s_->reg);
        wl_display_disconnect(s_->dpy);
        s_->dpy = nullptr;
        return false;
    }
    wl_display_roundtrip(s_->dpy);  // the current toplevels and their state
    available_ = true;
    th_ = std::thread([this]() {
        pollfd p{wl_display_get_fd(s_->dpy), POLLIN, 0};
        while (!stop_) {
            while (wl_display_prepare_read(s_->dpy) != 0) wl_display_dispatch_pending(s_->dpy);
            wl_display_flush(s_->dpy);
            uint64_t act = 0;
            {
                std::lock_guard<std::mutex> g(s_->mu);
                std::swap(act, s_->activate);
            }
            if (act && s_->seat)
                for (auto& [h, t] : s_->tops)
                    if (reinterpret_cast<uintptr_t>(h) == act) {
                        zwlr_foreign_toplevel_handle_v1_activate(h, s_->seat);
                        wl_display_flush(s_->dpy);
                    }
            std::vector<std::string> cl;
            {
                std::lock_guard<std::mutex> g(s_->mu);
                cl.swap(s_->close_apps);
            }
            for (const auto& sub : cl)
                for (auto& [h, t] : s_->tops)
                    if (t.app_id.find(sub) != std::string::npos) zwlr_foreign_toplevel_handle_v1_close(h);
            if (!cl.empty()) wl_display_flush(s_->dpy);
            if (poll(&p, 1, 10) > 0) {
                if (wl_display_read_events(s_->dpy) < 0) break;
            } else {
                wl_display_cancel_read(s_->dpy);
            }
            if (wl_display_dispatch_pending(s_->dpy) < 0) break;
        }
    });
    return true;
}

void FocusWatcher::Stop() {
    stop_ = true;
    if (th_.joinable()) th_.join();
    if (s_ && s_->dpy) {
        for (auto& [h, t] : s_->tops) zwlr_foreign_toplevel_handle_v1_destroy(h);
        s_->tops.clear();
        if (s_->mgr) zwlr_foreign_toplevel_manager_v1_stop(s_->mgr);
        if (s_->seat) wl_seat_destroy(s_->seat);
        wl_display_flush(s_->dpy);
        wl_registry_destroy(s_->reg);
        wl_display_disconnect(s_->dpy);
        s_->dpy = nullptr;
    }
    available_ = false;
}

FocusWatcher::Window FocusWatcher::Focused() const {
    if (!s_) return {};
    std::lock_guard<std::mutex> g(s_->mu);
    return s_->focused;
}

void FocusWatcher::CloseApp(const std::string& app_id_part) {
    if (!s_) return;
    std::lock_guard<std::mutex> g(s_->mu);
    s_->close_apps.push_back(app_id_part);
}

std::vector<FocusWatcher::Window> FocusWatcher::Windows() const {
    if (!s_) return {};
    std::lock_guard<std::mutex> g(s_->mu);
    return s_->all;
}

}  // namespace hd::capture

namespace hd::capture {

uint64_t FocusWatcher::FocusedToken() const {
    if (!s_) return 0;
    std::lock_guard<std::mutex> g(s_->mu);
    return s_->focused_token;
}

bool FocusWatcher::Activate(uint64_t token) {
    if (!s_ || !available_ || !token) return false;
    std::lock_guard<std::mutex> g(s_->mu);
    s_->activate = token;
    return true;
}

}  // namespace hd::capture
