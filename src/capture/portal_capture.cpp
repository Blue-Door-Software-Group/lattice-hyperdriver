// Screen capture through xdg-desktop-portal ScreenCast + PipeWire (GNOME, KDE; wlroots via xdg-desktop-portal-wlr).
//
// Portal flow (D-Bus, sd-bus): CreateSession -> SelectSources (one monitor, cursor drawn in, persist) -> Start (the
// desktop may ask the user; a saved restore token skips that) -> OpenPipeWireRemote (an fd). Each step but the last
// answers through a Request object's Response signal. Frames then come from a PipeWire video stream on that fd,
// negotiated as 32-bit RGB in plain memory, triple-buffered so Next() never sees a half-written frame.

#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <pipewire/pipewire.h>
#include <systemd/sd-bus.h>

#include <fcntl.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <mutex>
#include <random>
#include <vector>

#include "capture/screen_source.h"
#include "capture/wayland_capture.h"

namespace hd::capture {

namespace {

constexpr const char* kDest = "org.freedesktop.portal.Desktop";
constexpr const char* kPath = "/org/freedesktop/portal/desktop";
constexpr const char* kScreenCast = "org.freedesktop.portal.ScreenCast";

std::string Token() {
    static std::mt19937 rng(std::random_device{}());
    return "hd" + std::to_string(rng() % 1000000000u);
}

// Results of one portal Request: the response code and the entries we use.
struct Response {
    bool done = false;
    uint32_t code = 2;
    std::string session_handle, restore_token;
    std::vector<uint32_t> nodes;
    int width = 0, height = 0;
};

int OnResponse(sd_bus_message* m, void* ud, sd_bus_error*) {
    auto* r = static_cast<Response*>(ud);
    r->done = true;
    if (sd_bus_message_read(m, "u", &r->code) < 0) return 0;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char* key = nullptr;
        sd_bus_message_read(m, "s", &key);
        const std::string k = key ? key : "";
        if (k == "session_handle") {
            const char* v = nullptr;
            const char* sig = nullptr;
            sd_bus_message_peek_type(m, nullptr, &sig);
            if (sig && (std::strcmp(sig, "s") == 0 || std::strcmp(sig, "o") == 0)) {
                sd_bus_message_enter_container(m, 'v', sig);
                sd_bus_message_read_basic(m, sig[0], &v);
                sd_bus_message_exit_container(m);
                r->session_handle = v ? v : "";
            } else {
                sd_bus_message_skip(m, "v");
            }
        } else if (k == "restore_token") {
            const char* v = nullptr;
            sd_bus_message_read(m, "v", "s", &v);
            r->restore_token = v ? v : "";
        } else if (k == "streams") {
            sd_bus_message_enter_container(m, 'v', "a(ua{sv})");
            sd_bus_message_enter_container(m, 'a', "(ua{sv})");
            while (sd_bus_message_enter_container(m, 'r', "ua{sv}") > 0) {
                uint32_t node = 0;
                sd_bus_message_read(m, "u", &node);
                r->nodes.push_back(node);
                sd_bus_message_enter_container(m, 'a', "{sv}");
                while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                    const char* pk = nullptr;
                    sd_bus_message_read(m, "s", &pk);
                    if (pk && std::strcmp(pk, "size") == 0) {
                        int32_t w = 0, h = 0;
                        sd_bus_message_read(m, "v", "(ii)", &w, &h);
                        r->width = w, r->height = h;
                    } else {
                        sd_bus_message_skip(m, "v");
                    }
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
            sd_bus_message_exit_container(m);
        } else {
            sd_bus_message_skip(m, "v");
        }
        sd_bus_message_exit_container(m);
    }
    return 0;
}

class PortalCapture : public ScreenSource {
public:
    explicit PortalCapture(std::string token_file) : token_file_(std::move(token_file)) {}
    ~PortalCapture() override {
        if (loop_) pw_thread_loop_stop(loop_);
        if (stream_) pw_stream_destroy(stream_);
        if (core_) pw_core_disconnect(core_);
        if (context_) pw_context_destroy(context_);
        if (loop_) pw_thread_loop_destroy(loop_);
        if (bus_ && !session_.empty())  // end the portal session (the desktop's "sharing" indicator goes away)
            sd_bus_call_method(bus_, kDest, session_.c_str(), "org.freedesktop.portal.Session", "Close", nullptr,
                               nullptr, "");
        if (bus_) sd_bus_flush_close_unref(bus_);
    }

    bool Open(const std::string&, std::string* err) override {
        int r = sd_bus_open_user(&bus_);
        if (r < 0) return Fail(err, "no D-Bus session bus", r);
        const char* unique = nullptr;
        sd_bus_get_unique_name(bus_, &unique);
        std::string sender = unique ? unique + 1 : "";  // ":1.42" -> "1_42"
        std::replace(sender.begin(), sender.end(), '.', '_');
        sender_ = sender;
        // cursor drawn into the frames when the portal can (FR-C-23)
        uint32_t cursor_modes = 0;
        sd_bus_get_property_trivial(bus_, kDest, kPath, kScreenCast, "AvailableCursorModes", nullptr, 'u', &cursor_modes);
        uint32_t version = 0;
        sd_bus_get_property_trivial(bus_, kDest, kPath, kScreenCast, "version", nullptr, 'u', &version);

        Response cr;
        {
            const std::string tok = Token();
            if (!Request(tok, &cr, err, [&](sd_bus_message* m) {
                    return sd_bus_message_append(m, "a{sv}", 2, "handle_token", "s", tok.c_str(),
                                                 "session_handle_token", "s", Token().c_str());
                }, "CreateSession", 5000))
                return false;
            if (cr.code != 0 || cr.session_handle.empty()) return Fail(err, "the portal refused a screen-cast session", 0);
            session_ = cr.session_handle;
        }
        Response sr;
        {
            const std::string tok = Token();
            std::string restore;
            if (!token_file_.empty()) std::getline(std::ifstream(token_file_), restore);
            const uint32_t cursor = CaptureCursor() && (cursor_modes & 2) ? 2 : 1;  // embedded, else hidden
            if (!Request(tok, &sr, err, [&](sd_bus_message* m) {
                    int q = sd_bus_message_append(m, "o", session_.c_str());
                    if (q < 0) return q;
                    q = sd_bus_message_open_container(m, 'a', "{sv}");
                    if (q < 0) return q;
                    sd_bus_message_append(m, "{sv}", "handle_token", "s", tok.c_str());
                    sd_bus_message_append(m, "{sv}", "types", "u", 1u);  // a monitor (single display, FR-C-20)
                    sd_bus_message_append(m, "{sv}", "multiple", "b", 0);
                    sd_bus_message_append(m, "{sv}", "cursor_mode", "u", cursor);
                    if (version >= 4) {
                        sd_bus_message_append(m, "{sv}", "persist_mode", "u", 2u);  // until revoked
                        if (!restore.empty()) sd_bus_message_append(m, "{sv}", "restore_token", "s", restore.c_str());
                    }
                    return sd_bus_message_close_container(m);
                }, "SelectSources", 5000))
                return false;
            if (sr.code != 0) return Fail(err, "the portal refused the screen selection", 0);
        }
        Response st;
        {
            const std::string tok = Token();
            if (!Request(tok, &st, err, [&](sd_bus_message* m) {
                    return sd_bus_message_append(m, "osa{sv}", session_.c_str(), "", 1, "handle_token", "s", tok.c_str());
                }, "Start", 180000))  // the user may be choosing a screen
                return false;
            if (st.code == 1) return Fail(err, "screen sharing was declined", 0);
            if (st.code != 0 || st.nodes.empty()) return Fail(err, "the portal did not start a screen cast", 0);
            if (!st.restore_token.empty() && !token_file_.empty())  // next time without asking
                std::ofstream(token_file_) << st.restore_token << "\n";
        }
        node_ = st.nodes[0];
        name_ = "portal:" + std::to_string(node_);
        w_ = st.width, h_ = st.height;
        // the PipeWire remote for this session
        sd_bus_message* reply = nullptr;
        sd_bus_error e = SD_BUS_ERROR_NULL;
        r = sd_bus_call_method(bus_, kDest, kPath, kScreenCast, "OpenPipeWireRemote", &e, &reply, "oa{sv}",
                               session_.c_str(), 0);
        if (r < 0) {
            std::string why = e.message ? e.message : "";
            sd_bus_error_free(&e);
            return Fail(err, "OpenPipeWireRemote: " + why, r);
        }
        int fd = -1;
        sd_bus_message_read(reply, "h", &fd);
        fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        sd_bus_message_unref(reply);
        if (fd < 0) return Fail(err, "no PipeWire fd from the portal", 0);
        return StartStream(fd, err);
    }

    int Width() const override {
        std::lock_guard<std::mutex> g(mu_);
        return w_;
    }
    int Height() const override {
        std::lock_guard<std::mutex> g(mu_);
        return h_;
    }
    const std::string& OutputName() const override { return name_; }
    bool RgbOrder() const override { return rgb_; }
    int GeometryGeneration() const override {
        std::lock_guard<std::mutex> g(mu_);
        return geo_;
    }
    const char* Kind() const override { return "portal"; }

    bool Next(const uint8_t** px, int* stride, int timeout_ms, std::string* err) override {
        std::unique_lock<std::mutex> lk(mu_);
        if (failed_) {
            *err = "screen cast ended: " + fail_why_;
            return false;
        }
        if (!cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&]() { return seq_ != seen_ || failed_; }))
            return false;
        if (failed_) {
            *err = "screen cast ended: " + fail_why_;
            return false;
        }
        seen_ = seq_;
        std::swap(front_, ready_);  // the newest complete frame becomes ours until the next call
        if (front_.w != w_ || front_.h != h_) return false;  // from before a size change
        *px = front_.px.data();
        *stride = front_.stride;
        return true;
    }

private:
    struct Frame {
        std::vector<uint8_t> px;
        int w = 0, h = 0, stride = 0;
    };

    template <typename Fill>
    bool Request(const std::string& token, Response* resp, std::string* err, Fill fill, const char* method,
                 int timeout_ms) {
        const std::string req = "/org/freedesktop/portal/desktop/request/" + sender_ + "/" + token;
        sd_bus_slot* slot = nullptr;
        int r = sd_bus_match_signal(bus_, &slot, kDest, req.c_str(), "org.freedesktop.portal.Request", "Response",
                                    OnResponse, resp);
        if (r < 0) return Fail(err, std::string("cannot watch the portal's answer to ") + method, r);
        sd_bus_message* m = nullptr;
        sd_bus_message_new_method_call(bus_, &m, kDest, kPath, kScreenCast, method);
        r = fill(m);
        sd_bus_error e = SD_BUS_ERROR_NULL;
        sd_bus_message* reply = nullptr;
        if (r >= 0) r = sd_bus_call(bus_, m, 5000000, &e, &reply);
        sd_bus_message_unref(m);
        if (reply) sd_bus_message_unref(reply);
        if (r < 0) {
            std::string why = e.message ? e.message : "";
            sd_bus_error_free(&e);
            sd_bus_slot_unref(slot);
            return Fail(err, std::string(method) + ": " + why, r);
        }
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!resp->done && std::chrono::steady_clock::now() < until) {
            r = sd_bus_process(bus_, nullptr);
            if (r < 0) break;
            if (r == 0) sd_bus_wait(bus_, 100000);
        }
        sd_bus_slot_unref(slot);
        if (!resp->done) return Fail(err, std::string("no answer from the portal to ") + method, 0);
        return true;
    }

    bool Fail(std::string* err, const std::string& what, int r) {
        *err = what + (r < 0 ? std::string(" (") + std::strerror(-r) + ")" : "");
        return false;
    }

    bool StartStream(int fd, std::string* err) {
        pw_init(nullptr, nullptr);
        loop_ = pw_thread_loop_new("hd-screen", nullptr);
        context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
        if (!loop_ || !context_) return Fail(err, "PipeWire init failed", 0);
        pw_thread_loop_lock(loop_);
        core_ = pw_context_connect_fd(context_, fd, nullptr, 0);
        if (!core_) {
            pw_thread_loop_unlock(loop_);
            return Fail(err, "cannot connect to the portal's PipeWire remote", 0);
        }
        static const pw_stream_events events = [] {
            pw_stream_events ev{};
            ev.version = PW_VERSION_STREAM_EVENTS;
            ev.state_changed = &PortalCapture::OnState;
            ev.param_changed = &PortalCapture::OnParam;
            ev.process = &PortalCapture::OnProcess;
            return ev;
        }();
        stream_ = pw_stream_new(core_, "hyperdriver-screen",
                                pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                                                  PW_KEY_MEDIA_ROLE, "Screen", nullptr));
        pw_stream_add_listener(stream_, &listener_, &events, this);
        uint8_t buf[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
        spa_rectangle def = SPA_RECTANGLE(1920, 1080), mn = SPA_RECTANGLE(1, 1), mx = SPA_RECTANGLE(16384, 16384);
        spa_fraction rate0 = SPA_FRACTION(0, 1), rate = SPA_FRACTION(30, 1), ratemax = SPA_FRACTION(144, 1);
        const spa_pod* params[1];
        params[0] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
            &b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
            SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_RGBx,
                                   SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBA),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&def, &mn, &mx), SPA_FORMAT_VIDEO_framerate,
            SPA_POD_CHOICE_RANGE_Fraction(&rate, &rate0, &ratemax)));
        const int r = pw_stream_connect(stream_, PW_DIRECTION_INPUT, node_,
                                        static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
                                        params, 1);
        pw_thread_loop_unlock(loop_);
        if (r < 0) return Fail(err, "pw_stream_connect failed", r);
        pw_thread_loop_start(loop_);
        // wait for the format, so Width / Height are right before the session starts
        std::unique_lock<std::mutex> lk(mu_);
        if (!cv_.wait_for(lk, std::chrono::seconds(10), [&]() { return format_known_ || failed_; }) || failed_) {
            *err = failed_ ? "screen cast failed: " + fail_why_ : "no video format from the screen cast";
            return false;
        }
        return true;
    }

    static void OnState(void* d, pw_stream_state, pw_stream_state state, const char* error) {
        auto* self = static_cast<PortalCapture*>(d);
        if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED) {
            std::lock_guard<std::mutex> g(self->mu_);
            self->failed_ = true;
            self->fail_why_ = error ? error : "the stream closed";
            self->cv_.notify_all();
        }
    }

    static void OnParam(void* d, uint32_t id, const spa_pod* param) {
        auto* self = static_cast<PortalCapture*>(d);
        if (!param || id != SPA_PARAM_Format) return;
        spa_video_info_raw info{};
        if (spa_format_video_raw_parse(param, &info) < 0) return;
        {
            std::lock_guard<std::mutex> g(self->mu_);
            const bool changed = self->format_known_ && (static_cast<int>(info.size.width) != self->w_ ||
                                                         static_cast<int>(info.size.height) != self->h_);
            self->w_ = static_cast<int>(info.size.width);
            self->h_ = static_cast<int>(info.size.height);
            self->rgb_ = info.format == SPA_VIDEO_FORMAT_RGBx || info.format == SPA_VIDEO_FORMAT_RGBA;
            if (changed) ++self->geo_;
            self->format_known_ = true;
            self->cv_.notify_all();
        }
        // plain memory buffers only (no DMA-BUF: the encoder reads pixels on the CPU)
        uint8_t buf[256];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
        const spa_pod* params[1];
        params[0] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
            &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_dataType,
            SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))));
        pw_stream_update_params(self->stream_, params, 1);
    }

    static void OnProcess(void* d) {
        auto* self = static_cast<PortalCapture*>(d);
        pw_buffer* b = pw_stream_dequeue_buffer(self->stream_);
        if (!b) return;
        spa_buffer* sb = b->buffer;
        if (sb->n_datas > 0 && sb->datas[0].data && sb->datas[0].chunk && sb->datas[0].chunk->size > 0) {
            const spa_data& dd = sb->datas[0];
            int w, h;
            {
                std::lock_guard<std::mutex> g(self->mu_);
                w = self->w_, h = self->h_;
            }
            const int stride = dd.chunk->stride > 0 ? dd.chunk->stride : w * 4;
            const size_t need = static_cast<size_t>(stride) * h;
            if (dd.chunk->size >= need) {
                Frame& f = self->back_;
                f.px.resize(need);
                std::memcpy(f.px.data(), static_cast<const uint8_t*>(dd.data) + dd.chunk->offset, need);
                f.w = w, f.h = h, f.stride = stride;
                std::lock_guard<std::mutex> g(self->mu_);
                std::swap(self->back_, self->ready_);
                ++self->seq_;
                self->cv_.notify_all();
            }
        }
        pw_stream_queue_buffer(self->stream_, b);
    }

    std::string token_file_, sender_, session_, name_ = "portal";
    sd_bus* bus_ = nullptr;
    uint32_t node_ = 0;
    pw_thread_loop* loop_ = nullptr;
    pw_context* context_ = nullptr;
    pw_core* core_ = nullptr;
    pw_stream* stream_ = nullptr;
    spa_hook listener_{};
    mutable std::mutex mu_;
    std::condition_variable cv_;
    int w_ = 0, h_ = 0, geo_ = 0;
    bool rgb_ = false, format_known_ = false, failed_ = false;
    std::string fail_why_;
    uint64_t seq_ = 0, seen_ = 0;
    Frame back_, ready_, front_;  // written by PipeWire / newest complete / held by the caller
};

}  // namespace

std::unique_ptr<ScreenSource> MakeScreenSource(const std::string& kind, const std::string& restore_token_file) {
    if (kind == "portal") return std::make_unique<PortalCapture>(restore_token_file);
    return std::make_unique<WaylandCapture>();
}

std::unique_ptr<ScreenSource> OpenScreenSource(const std::string& kind, const std::string& output,
                                               const std::string& restore_token_file, std::string* used,
                                               std::string* err) {
    std::string e1;
    if (kind == "auto" || kind == "wlr") {
        auto s = MakeScreenSource("wlr", restore_token_file);
        if (s->Open(output, &e1)) {
            *used = "wlr";
            return s;
        }
        if (kind == "wlr") {
            *err = e1;
            return nullptr;
        }
    }
    auto s = MakeScreenSource("portal", restore_token_file);
    std::string e2;
    if (s->Open(output, &e2)) {
        *used = "portal";
        return s;
    }
    *err = kind == "auto" ? "compositor capture: " + e1 + "; portal: " + e2 : e2;
    return nullptr;
}

}  // namespace hd::capture
