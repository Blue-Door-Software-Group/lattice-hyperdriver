#include "session/client_session.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <optional>
#include <nlohmann/json.hpp>
#include <vector>

#include "audio/audio_source.h"
#include "audio/mic_level.h"
#include "audio/voice_gate.h"
#include "capture/focus_watcher.h"
#include "capture/screen_source.h"
#include "input/focused_field.h"
#include "input/input_monitor.h"
#include "input/input_sink.h"
#include "media/frame_encoder.h"
#include "net/quic.h"
#include "protocol/protocol.h"
#include "session/environment.h"
#include "session/frame_history.h"
#include "session/recorder.h"

namespace hd {

using json = nlohmann::ordered_json;
using Clock = std::chrono::steady_clock;

struct ClientSession::Impl {
    ClientSession* self;
    ClientOptions o;
    std::unique_ptr<net::Endpoint> ep;
    std::unique_ptr<capture::ScreenSource> cap;
    input::InputSink sink;
    input::InputMonitor mon;
    FrameHistory history;  // the frames sent (small): did the screen change under a click since the model looked?
    input::FocusedField field;  // what has the keyboard focus, told with each type result
    std::unique_ptr<media::FrameEncoder> enc;
    int W = 0, H = 0;
    double fps = 10;
    Clock::time_point t0;
    std::thread cap_th, ctl_th;
    std::atomic<bool> stop{false}, suspended{false}, killed{false}, watch_only{false}, ui_focused{false};
    std::atomic<bool> pointer_over_ui{false};  // the pointer is on the client's own panel
    // until then pointer motion alone does not take control (the user's hand is still leaving the panel)
    std::atomic<Clock::rep> motion_grace_until{0};
    static constexpr auto kMotionGrace = std::chrono::milliseconds(1500);
    // FR-C-27: the screen changed size; frames and input actions wait until the backend's new welcome
    std::atomic<bool> geometry_wait{false};
    // the next frame goes out even if unchanged: a new backend session (start, reconnect, new screen size) needs one
    std::atomic<bool> force_frame{true};
    // FR-C-13: the connection dropped; the endpoint redials, and after it the agent waits for the user's say-so
    std::atomic<bool> reconnect_hold{false};
    std::atomic<double> rtt_ms{-1};
    // FR-P-05: the backend's clock against ours, from the pong with the lowest round trip among the recent ones
    std::deque<std::pair<int64_t, int64_t>> clock_samples;  // (rtt us, offset us)
    Clock::time_point last_clock_sent{};
    std::mutex text_mu;
    std::string last_text;  // the user's last instruction, offered again after a reconnect
    void SendHello() {
        ep->Send(json{{"type", "hello"}, {"protocol", proto::kVersion}, {"token", o.token},
                      {"screen", {{"width", cap->Width()}, {"height", cap->Height()}}}, {"tier", "fast"},
                      {"client", o.client_name}, {"environment", DescribeComputer() + (o.own_ui.empty() ? "" : " " + o.own_ui)}}
                     .dump());
    }
    // Control goes back to the agent: Carry on, a new instruction (typed or spoken), an answer to a question, or the
    // user idle long enough. A stop (Escape twice) ends too, except for the idle case (the caller checks). For a
    // moment, pointer motion alone does not take control again: it is the user's hand leaving the panel.
    void HandBack(const std::string& why) {
        motion_grace_until = (Clock::now() + kMotionGrace).time_since_epoch().count();
        const bool was_suspended = suspended.exchange(false);
        const bool was_killed = killed.exchange(false);
        if (ep && !ui_focused) ep->Send(json{{"type", "user"}, {"state", "override_end"}}.dump());
        if (!was_suspended && !was_killed) return;
        rec.Event(Us(), "override", {{"state", "end"}, {"why", why}});
        Log(why + ": the agent has control again");
        Status(confirm_open ? "confirming" : "watching");  // a question still open keeps the agent at it
    }

    // Stop the task (Escape twice, or the Stop button): drop what is in flight; a new instruction hands control back
    void Kill(const std::string& how) {
        killed = true;  // an action in progress stops at its next step
        sink.ReleaseAll();
        if (ep) ep->Send(json{{"type", "user"}, {"state", "kill"}}.dump());
        rec.Event(Us(), "kill", {{"how", how}});
        Log(how + ": stopped");
        Status("stopped");
    }

    void OnLost() {
        {
            std::lock_guard<std::mutex> g(exec_mu);
            sink.ReleaseAll();  // nothing stays held while nobody can tell us to let go
        }
        // a task in progress is held until the user says so after the reconnect; with none there is nothing to hold
        held_task = busy || confirm_open;
        suspended = held_task;
        reconnect_hold = held_task;
        if (open) {  // the question is moot: the backend that asked is gone
            if (self->on_confirm) self->on_confirm(open->id, ActionPolicy::Describe(open->msg), "connection lost", false);
            open.reset();
            confirm_open = false;
            queued.clear();
        }
        rec.Event(Us(), "disconnected", json::object());
        Log("connection to the backend lost: the agent stopped; reconnecting...");
        Status("disconnected");
    }
    void OnReconnected() {
        force_frame = true;
        SendHello();
        rec.Event(Us(), "reconnected", {{"held", held_task}});
        if (!held_task) {
            Log("reconnected");
            Status("watching");
            return;
        }
        ep->Send(json{{"type", "user"}, {"state", "override_start"}}.dump());  // the backend waits with us
        Log("reconnected: the agent waits until you say carry on or give a new instruction");
        Status("paused");
    }
    bool held_task = false;  // OnLost: a task was going on (control thread)
    std::atomic<int> new_w{0}, new_h{0};  // the frame size from that welcome (capture thread applies it)
    std::mutex mask_mu, mic_mu;
    std::unique_ptr<audio::AudioSource> mic;
    // automatic microphone level (ClientOptions::auto_mic_level): the real microphone's utterances only
    std::atomic<bool> mic_is_device{false};
    std::unique_ptr<audio::VoiceGate> gate;  // always listening: only speech goes out
    std::atomic<bool> level_due{false};      // a spoken segment ended: judge the level (control loop, not audio)
    audio::MicLevel mic_level;
    std::mutex level_mu;
    std::unique_ptr<audio::SystemMicVolume> sysvol;
    bool sysvol_tried = false, said_at_max = false;
    void AdjustMicLevel() {
        const auto d = mic_level.End();
        if (d.db == 0 || !o.auto_mic_level) return;
        std::lock_guard<std::mutex> g(level_mu);
        if (!sysvol_tried) {
            sysvol_tried = true;
            sysvol = audio::MakeSystemMicVolume();
            if (!sysvol) Log("microphone level: cannot adjust the input volume on this system");
        }
        if (!sysvol) return;
        double v = 0, nv = 0;
        if (!sysvol->Adjust(d.db, &v, &nv)) {
            if (nv == v && d.db > 0 && !said_at_max) Log("microphone level: at its maximum and still quiet; speak closer to it");
            said_at_max = said_at_max || (nv == v && d.db > 0);
            return;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.2f -> %.2f", v, nv);
        Log(std::string("microphone level ") + buf + ": " + d.why);
        rec.Event(Us(), "mic_level", {{"from", v}, {"to", nv}, {"db", d.db}, {"why", d.why}});
    }
    std::vector<std::array<double, 4>> masks, privacy;
    std::vector<std::array<double, 4>> controls;  // the client's own buttons: the agent never clicks there (mask_mu)
    bool OnControls(double fx, double fy) {
        std::lock_guard<std::mutex> g(mask_mu);
        for (const auto& r : controls)
            if (fx >= r[0] && fx < r[0] + r[2] && fy >= r[1] && fy < r[1] + r[3]) return true;
        return false;
    }
    Recorder rec;
    int64_t Us() const { return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count(); }
    std::mutex exec_mu;  // one action at a time; override waits for it
    capture::FocusWatcher focus;
    std::mutex policy_mu;
    ActionPolicy policy;
    double ptr_x = 0.5, ptr_y = 0.5;  // the agent's last pointer position (control thread)
    // confirm-before-act (control thread, except the answer)
    struct Open {
        json msg;
        uint64_t id;
        Clock::time_point at;
        uint64_t focus;  // the window that had focus when it was asked: focused again before an approved action runs
    };
    std::optional<Open> open;  // control thread only
    std::atomic<bool> confirm_open{false};  // open, for other threads
    // the agent is on a task (the backend's state: acting / waiting / thinking / confirming, or words just sent):
    // only then does the user's own mouse or keyboard take control from it. Idle or just listening, there is
    // nothing to pause.
    std::atomic<bool> busy{false};
    std::atomic<bool> ui_hold{false};  // we held the agent for our own UI having the keyboard (override sent)
    // the zoom action (look closer): the capture thread sends the screen area around a point at native pixels
    std::atomic<bool> zoom_req{false};
    std::atomic<int> zoom_gx{0}, zoom_gy{0};
    std::vector<uint8_t> last_native;  // the newest captured screen (capture thread), for a zoom on a still screen
    int last_native_stride = 0;
    Clock::time_point frames_quiet_until{};  // after a zoom frame, briefly no screen frame (it would replace it)
    std::unique_ptr<media::FrameEncoder> zenc;
    std::deque<std::pair<json, bool>> queued;  // (message, is pending) arriving while a confirmation is open
    std::mutex answer_mu;
    std::optional<std::pair<uint64_t, bool>> answer;

    void Log(const std::string& s) {
        if (self->on_log) self->on_log(s);
    }
    void Status(const std::string& s) {
        if (self->on_status) self->on_status(s);
    }

    void CaptureLoop() {
        const auto interval = std::chrono::duration<double>(1.0 / fps);
        Clock::time_point last_send = Clock::now() - std::chrono::seconds(1);
        uint64_t id = 0;
        std::vector<uint8_t> jpeg, last_jpeg;
        int geo_seen = cap->GeometryGeneration();
        while (!stop) {
            if (const int nw = new_w.exchange(0); nw > 0) {  // a welcome: after a screen change or a reconnect
                const int nh = new_h.load();
                if (nw != W || nh != H) {
                    W = nw;
                    H = nh;
                    enc = std::make_unique<media::FrameEncoder>(W, H);
                    zenc.reset();
                }
                if (geometry_wait.exchange(false)) {
                    force_frame = true;
                    Log("backend acknowledged the new screen: frames " + std::to_string(W) + "x" + std::to_string(H));
                    if (!suspended) Status("watching");
                }
            }
            const uint8_t* px = nullptr;
            int stride = 0;
            std::string err;
            // at most fps frames per second: wait out the interval, then take the newest changed frame
            const auto due = last_send + std::chrono::duration_cast<Clock::duration>(interval);
            if (Clock::now() < due) std::this_thread::sleep_until(due);
            const bool got = cap->Next(&px, &stride, zoom_req ? 0 : 100, &err);
            if (got) {  // keep a copy: a zoom on a still screen has no new frame to crop from
                const size_t n = static_cast<size_t>(stride) * cap->Height();
                if (last_native.size() != n) last_native.resize(n);
                std::memcpy(last_native.data(), px, n);
                last_native_stride = stride;
            }
            if (zoom_req.exchange(false) && !last_native.empty() && ep->Connected() && !geometry_wait) SendZoom(++id);
            if (cap->GeometryGeneration() != geo_seen) {  // the screen changed size (FR-C-27)
                geo_seen = cap->GeometryGeneration();
                geometry_wait = true;
                ep->Send(json{{"type", "geometry"}, {"screen", {{"width", cap->Width()}, {"height", cap->Height()}}}}.dump());
                rec.Event(Us(), "geometry", {{"width", cap->Width()}, {"height", cap->Height()}});
                Log("screen changed to " + std::to_string(cap->Width()) + "x" + std::to_string(cap->Height()) +
                    ": actions wait for the backend");
                Status("paused");
            }
            if (!got) {
                if (!err.empty()) {
                    Log("capture: " + err);
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                }
                continue;
            }
            if (geometry_wait) continue;  // no frames at the old size, and none at the new one until acknowledged
            if (!ep->Connected()) continue;  // nobody to send to
            if (Clock::now() < frames_quiet_until) continue;
            const auto at = Clock::now();
            std::vector<std::array<double, 4>> m;
            {
                std::lock_guard<std::mutex> g(mask_mu);
                m = masks;
                m.insert(m.end(), privacy.begin(), privacy.end());
            }
            enc->SetMasks(m);
            if (!enc->Encode(px, cap->Width(), cap->Height(), stride, cap->RgbOrder(), &jpeg)) {
                Log("JPEG encode failed");
                continue;
            }
            // only frames that differ from the last one sent: the compositor also reports changes in our own
            // overlay and panel, which the masks blank. Sending none tells the backend the agent's actions changed
            // nothing ("the screen did not change"), and saves the upload.
            if (!force_frame.exchange(false) && jpeg == last_jpeg) continue;
            last_jpeg = jpeg;
            proto::FrameHeader fh;
            fh.frame_id = ++id;
            fh.t_capture_us = std::chrono::duration_cast<std::chrono::microseconds>(at - t0).count();
            fh.width = static_cast<uint16_t>(W);
            fh.height = static_cast<uint16_t>(H);
            fh.format = proto::FrameFormat::kJpeg;
            fh.payload_bytes = static_cast<uint32_t>(jpeg.size());
            std::vector<uint8_t> bytes(proto::FrameHeader::kSize + jpeg.size());
            proto::Pack(fh, bytes.data());
            std::memcpy(bytes.data() + proto::FrameHeader::kSize, jpeg.data(), jpeg.size());
            ep->SendFrame(std::move(bytes));
            history.Add(fh.frame_id, enc->Rgb().data(), W, H);
            last_send = Clock::now();
            rec.Frame(fh.frame_id, fh.t_capture_us, jpeg);
            auto& st = self->stats_;
            ++st.frames;
            st.last_capture_to_send_ms = std::chrono::duration<double, std::milli>(last_send - at).count();
            st.last_scale_ms = enc->LastScaleMs();
            st.last_jpeg_ms = enc->LastJpegMs();
            st.last_jpeg_kb = jpeg.size() / 1024.0;
        }
    }

    // A closer look: the native-pixel area around the zoom point, frame-sized and inside the screen (the backend
    // computes the same box), masked like a frame, sent with flags bit 1. Capture thread.
    void SendZoom(uint64_t frame_id) {
        const int sw = cap->Width(), sh = cap->Height();
        const int cw = std::min(W, sw), ch = std::min(H, sh);
        const int cx = static_cast<int>((zoom_gx + 0.5) / 1000.0 * sw), cy = static_cast<int>((zoom_gy + 0.5) / 1000.0 * sh);
        const int ox = std::clamp(cx - cw / 2, 0, sw - cw), oy = std::clamp(cy - ch / 2, 0, sh - ch);
        std::vector<std::array<double, 4>> m;
        {
            std::lock_guard<std::mutex> g(mask_mu);
            m = masks;
            m.insert(m.end(), privacy.begin(), privacy.end());
        }
        std::vector<std::array<double, 4>> cm;  // the masks in the crop's fractions
        for (const auto& r : m) {
            const double x0 = (r[0] * sw - ox) / cw, y0 = (r[1] * sh - oy) / ch;
            const double x1 = ((r[0] + r[2]) * sw - ox) / cw, y1 = ((r[1] + r[3]) * sh - oy) / ch;
            const double cx0 = std::max(0.0, x0), cy0 = std::max(0.0, y0), cx1 = std::min(1.0, x1), cy1 = std::min(1.0, y1);
            if (cx1 > cx0 && cy1 > cy0) cm.push_back({cx0, cy0, cx1 - cx0, cy1 - cy0});
        }
        if (!zenc) zenc = std::make_unique<media::FrameEncoder>(W, H);
        zenc->SetMasks(cm);
        std::vector<uint8_t> jpeg;
        const uint8_t* src = last_native.data() + static_cast<size_t>(oy) * last_native_stride + static_cast<size_t>(ox) * 4;
        if (!zenc->Encode(src, cw, ch, last_native_stride, cap->RgbOrder(), &jpeg)) return;
        proto::FrameHeader fh;
        fh.frame_id = frame_id;
        fh.flags = 2;
        fh.t_capture_us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count();
        fh.width = static_cast<uint16_t>(W);
        fh.height = static_cast<uint16_t>(H);
        fh.format = proto::FrameFormat::kJpeg;
        fh.payload_bytes = static_cast<uint32_t>(jpeg.size());
        std::vector<uint8_t> bytes(proto::FrameHeader::kSize + jpeg.size());
        proto::Pack(fh, bytes.data());
        std::memcpy(bytes.data() + proto::FrameHeader::kSize, jpeg.data(), jpeg.size());
        ep->SendFrame(std::move(bytes));
        frames_quiet_until = Clock::now() + std::chrono::milliseconds(300);
        rec.Event(Us(), "zoom", {{"frame", frame_id}, {"box", {ox, oy, cw, ch}}});
        Log("zoom: sent a closer look at " + std::to_string(ox) + "," + std::to_string(oy) + " " + std::to_string(cw) +
            "x" + std::to_string(ch));
    }

    // returns the report status
    std::string Execute(const json& a, std::string* reason) {
        const std::string name = a.value("name", "");
        const json p = a.value("params", json::object());
        auto coord = [&](double* fx, double* fy) {
            const auto c = p.value("coordinate", json::array());
            if (c.size() != 2 || !c[0].is_number() || !c[1].is_number()) return false;
            *fx = (c[0].get<double>() + 0.5) / 1000.0;
            *fy = (c[1].get<double>() + 0.5) / 1000.0;
            return true;
        };
        double fx = 0, fy = 0;
        const bool has_xy = coord(&fx, &fy);
        if (has_xy && name != "wait" && name != "zoom") ptr_x = fx, ptr_y = fy;
        auto need_xy = [&]() {
            if (!has_xy) *reason = "no coordinate";
            return has_xy;
        };
        // Hyperdriver's own controls (Stop, Allow, ...) are the user's: a click there could stop the agent or
        // approve its own action
        if (has_xy && name != "wait" && name != "mouse_move" && name != "zoom" && OnControls(fx, fy)) {
            *reason = "that spot is under Hyperdriver's own controls; click another "
                      "visible part of what you meant, or use the keyboard";
            return "refused";
        }
        if (name == "left_click" || name == "right_click" || name == "middle_click" || name == "double_click" ||
            name == "triple_click") {
            if (!need_xy()) return "refused";
            // the screen changed under the click point since the frame the model decided on (a layout shift, a page
            // still loading): clicking now would hit something else, so look again instead
            if (history.ChangedAround(a.value("frame", uint64_t{0}), fx, fy)) {
                *reason = "the screen changed where you were about to click since you last looked (the page was "
                          "still loading or moving); look again before clicking";
                return "dropped";
            }
            sink.Move(fx, fy);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));  // the pointer lands before the press
            const int b = name == "right_click" ? 1 : name == "middle_click" ? 2 : 0;
            sink.Click(b, name == "double_click" ? 2 : name == "triple_click" ? 3 : 1);
        } else if (name == "mouse_move") {
            if (!need_xy()) return "refused";
            sink.Move(fx, fy);
        } else if (name == "left_click_drag") {  // from the current pointer position to the coordinate
            if (!need_xy()) return "refused";
            sink.Down(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            sink.Move(fx, fy);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            sink.Up(0);
        } else if (name == "type") {
            const std::string skipped = sink.Type(p.value("text", ""));
            // where the typing went (the model cannot always tell a name field from a search field by looking)
            const std::string into = field.Describe();
            if (!into.empty()) *reason = "typed into " + into;
            else Log("focused field unknown: " + field.Status());
            if (!skipped.empty()) *reason += std::string(reason->empty() ? "" : "; ") + "characters without a key: " + skipped;
        } else if (name == "key") {
            std::vector<std::string> keys;
            const auto k = p.value("keys", json::array());
            if (k.is_array())
                for (const auto& x : k)
                    if (x.is_string()) keys.push_back(x.get<std::string>());
            if (keys.empty() || !sink.Keys(keys)) {
                *reason = "unknown key";
                return "refused";
            }
        } else if (name == "scroll" || name == "hscroll") {
            double px = p.value("pixels", 0.0);
            int n = std::abs(px) <= 20 ? static_cast<int>(px) : static_cast<int>(px / 100);
            n = std::clamp(n, -20, 20);
            if (name == "scroll") sink.Scroll(n, 0);
            else sink.Scroll(0, n);
        } else if (name == "wait" || name == "terminate" || name == "answer") {
            if (name == "answer" && self->on_say) self->on_say(p.value("text", ""), true);
        } else if (name == "zoom") {  // the capture thread sends the closer look; nothing waits for it here
            if (!need_xy()) return "refused";
            zoom_gx = static_cast<int>(fx * 1000), zoom_gy = static_cast<int>(fy * 1000);
            zoom_req = true;
        } else if (name == "style_captions") {
            if (self->on_style) self->on_style(p.dump());
        } else {
            *reason = "unknown action";
            return "refused";
        }
        return "executed";
    }

    void Report(const json& j, const std::string& status, const std::string& reason) {
        Log("action " + j.value("name", std::string("?")) + " " + j.value("params", json::object()).dump() + " -> " +
            status + (reason.empty() ? "" : " (" + reason + ")"));
        if (self->on_action && status != "held") {
            const auto c = j.value("params", json::object()).value("coordinate", json::array());
            const bool xy = c.size() == 2 && c[0].is_number() && c[1].is_number();
            self->on_action(j.value("name", std::string()), xy ? (c[0].get<double>() + 0.5) / 1000 : -1,
                            xy ? (c[1].get<double>() + 0.5) / 1000 : -1, status);
        }
        json r{{"type", "report"}, {"id", j["id"]}, {"status", status},
               {"t_us", std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count()}};
        if (!reason.empty()) r["reason"] = reason;
        ep->Send(r.dump());
        rec.Event(r["t_us"].get<int64_t>(), "action",
                  {{"id", j["id"]}, {"name", j.value("name", "")}, {"params", j.value("params", json::object())},
                   {"status", status}, {"reason", reason}});
    }

    void OpenConfirm(const json& j, const std::string& reason) {
        const uint64_t id = j.value("id", 0ULL);
        open = Open{j, id, Clock::now(), focus.FocusedToken()};
        confirm_open = true;
        Log("waiting for the user to approve: " + ActionPolicy::Describe(j) + " (" + reason + ")");
        rec.Event(Us(), "confirm_open", {{"id", id}, {"what", ActionPolicy::Describe(j)}, {"reason", reason}});
        Status("confirming");
        if (self->on_confirm) self->on_confirm(id, ActionPolicy::Describe(j), reason, true);
    }

    // An action or pending action from the backend. Runs on the control thread.
    void Incoming(const json& j, bool pending) {
        if (open) {  // behind an action the user has not approved yet
            queued.emplace_back(j, pending);
            return;
        }
        const std::string name = j.value("name", "");
        std::string reason, status;
        {
            std::lock_guard<std::mutex> g(exec_mu);
            if (suspended || killed) {
                status = "dropped";
                reason = killed ? "stopped by the user" : "the user has control";
                ++self->stats_.dropped;
            } else if (watch_only && ActionPolicy::IsInput(name)) {
                status = "refused";
                reason = "watch-only mode: the user only wants you to look and talk";
            } else if (geometry_wait && ActionPolicy::IsInput(name)) {
                status = "dropped";
                reason = "the screen changed size; waiting for the new screen";
                ++self->stats_.dropped;
            } else if (ui_focused && ActionPolicy::IsInput(name) && !pending) {
                status = "dropped";
                reason = "the user is typing in the Hyperdriver panel";
                ++self->stats_.dropped;
            } else {
                const auto w = focus.Focused();
                PolicyVerdict v;
                {
                    std::lock_guard<std::mutex> pg(policy_mu);
                    v = policy.Check(j, ptr_x, ptr_y, w.app_id, w.title);
                }
                if (v.kind == PolicyVerdict::kDrop || v.kind == PolicyVerdict::kRefuse) {
                    status = v.kind == PolicyVerdict::kDrop ? "dropped" : "refused";
                    reason = v.reason;
                    ++self->stats_.dropped;
                } else if (pending || v.kind == PolicyVerdict::kConfirm) {
                    if (!pending) Report(j, "held", v.reason);  // interim: the backend waits for the final report
                    OpenConfirm(j, pending ? j.value("reason", std::string("the backend's safety rules")) : v.reason);
                    return;
                } else {
                    status = Execute(j, &reason);
                    ++self->stats_.actions;
                }
            }
        }
        Report(j, status, reason);
    }

    // Close the open confirmation: run it (approved) or refuse it, then the queued actions.
    void CloseConfirm(bool approved, const std::string& why) {
        Open o = *open;
        open.reset();
        confirm_open = false;
        if (self->on_confirm) self->on_confirm(o.id, ActionPolicy::Describe(o.msg), why, false);
        rec.Event(Us(), "confirm_close", {{"id", o.id}, {"approved", approved}, {"why", why}});
        std::deque<std::pair<json, bool>> rest;
        rest.swap(queued);
        if (approved) {
            std::string reason, status;
            // answering in the client's panel moved keyboard focus to it: give it back to the window the action was for
            const bool input = ActionPolicy::IsInput(o.msg.value("name", ""));
            if (o.focus && input && focus.Activate(o.focus)) std::this_thread::sleep_for(std::chrono::milliseconds(80));
            for (int i = 0; input && ui_focused && i < 25; ++i)  // the panel lets go of the keyboard after a click
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            {
                std::lock_guard<std::mutex> g(exec_mu);
                PolicyVerdict v;
                {
                    std::lock_guard<std::mutex> pg(policy_mu);
                    v = policy.CheckApproved(o.msg, ptr_x, ptr_y);
                }
                if (killed) status = "dropped", reason = "stopped by the user";
                else if (input && ui_focused) status = "dropped", reason = "keyboard focus stayed on the Hyperdriver panel";
                else if (v.kind != PolicyVerdict::kRun) status = "dropped", reason = v.reason;
                else status = Execute(o.msg, &reason), ++self->stats_.actions;
            }
            Report(o.msg, status, reason);
            Status("acting");
            while (!rest.empty()) {  // the actions after it, in order; one may open a new confirmation
                auto [m, p] = rest.front();
                rest.pop_front();
                Incoming(m, p);
                if (open) {
                    for (auto& r : rest) queued.push_back(r);
                    break;
                }
            }
        } else {
            Report(o.msg, killed ? "dropped" : "refused", why);
            // a pending action's followers were never sent (the backend keeps them); an action's were: drop them
            for (auto& [m, p] : rest) Report(m, "dropped", "an earlier action was not approved");
            Status(killed ? "stopped" : "watching");
        }
    }

    void PumpConfirm() {
        if (!open) return;
        std::optional<std::pair<uint64_t, bool>> a;
        {
            std::lock_guard<std::mutex> g(answer_mu);
            a.swap(answer);
        }
        if (killed) {
            CloseConfirm(false, "stopped by the user");
        } else if (a && a->first == open->id) {
            // answering (moving the mouse to Allow / Deny) is not taking control: hand it back
            if (suspended) HandBack("answered");
            CloseConfirm(a->second, a->second ? "" : "the user declined");
        } else if (Clock::now() - open->at > std::chrono::duration<double>(o.confirm_timeout_s)) {
            CloseConfirm(false, "no answer from the user");
        }
    }

    void ControlLoop() {
        Clock::time_point last_ping = Clock::now();
        bool was_connected = true;
        uint64_t gen = ep->Generation();
        while (!stop) {
            ep->Wait(20);
            if (!ep->Connected()) {
                if (was_connected) was_connected = false, OnLost();
                continue;
            }
            if (!was_connected || ep->Generation() != gen) {
                was_connected = true;
                gen = ep->Generation();
                OnReconnected();
            }
            // heartbeat (and clock sync): the backend lets a new connection replace this one only after it has been
            // silent for a few seconds, so a live session is never taken over and a crashed one is replaced quickly
            if (Clock::now() - last_ping > std::chrono::seconds(1)) {
                last_ping = Clock::now();
                ep->Send(json{{"type", "ping"},
                              {"t_us", std::chrono::duration_cast<std::chrono::microseconds>(last_ping - t0).count()}}
                             .dump());
            }

            std::string line;
            while (ep->PopLine(&line)) {
                const auto j = json::parse(line, nullptr, false);
                if (j.is_discarded()) continue;
                const std::string t = j.value("type", "");
                if (t == "action" || t == "pending") {
                    Incoming(j, t == "pending");
                } else if (t == "say") {
                    if (self->on_say) self->on_say(j.value("text", ""), j.value("done", false));
                    const auto pt = j.value("point", json());
                    const bool has_pt = pt.is_array() && pt.size() == 2 && pt[0].is_number() && pt[1].is_number();
                    if (has_pt && self->on_point)
                        self->on_point((pt[0].get<double>() + 0.5) / 1000.0, (pt[1].get<double>() + 0.5) / 1000.0);
                    if (j.value("done", false))
                        rec.Event(Us(), "say", {{"text", j.value("text", "")}, {"point", has_pt ? pt : json()}});
                } else if (t == "transcript") {
                    if (self->on_transcript) self->on_transcript(j.value("text", ""), j.value("final", false));
                    // a spoken instruction, like a typed one, hands control back (the backend kept the words)
                    if (j.value("final", false) && !j.value("text", std::string()).empty()) {
                        busy = true;
                        reconnect_hold = false;  // a new instruction is the say-so after a reconnect too
                        HandBack("you spoke");
                    }
                    if (j.value("final", false)) rec.Event(Us(), "heard", {{"text", j.value("text", "")}});
                } else if (t == "status") {
                    const std::string st = j.value("state", "");
                    if (st != "paused")  // (paused is our own hold echoed: the task is still on)
                        busy = st == "acting" || st == "waiting" || st == "thinking" || st == "confirming";
                    if (!suspended || st == "paused" || st == "stopped") Status(st);  // while we hold, we show paused
                    rec.Event(Us(), "status", {{"state", j.value("state", "")}, {"detail", j.value("detail", "")}});
                } else if (t == "welcome") {  // after a geometry change: the frame size for the new screen
                    new_h = j.value("height", 0);
                    new_w = j.value("width", 0);
                } else if (t == "pong") {  // heartbeat reply: round trip, and the backend's clock
                    if (j.contains("t_us") && j["t_us"].is_number_integer()) {
                        const int64_t sent = j["t_us"].get<int64_t>(), now = Us();
                        const double r = (now - sent) / 1000.0;
                        const double prev = rtt_ms.load();
                        rtt_ms = prev < 0 ? r : 0.8 * prev + 0.2 * r;
                        if (j.contains("server_us") && j["server_us"].is_number_integer()) {
                            clock_samples.emplace_back(now - sent, j["server_us"].get<int64_t>() - (sent + now) / 2);
                            if (clock_samples.size() > 20) clock_samples.pop_front();
                            if (Clock::now() - last_clock_sent > std::chrono::seconds(5) || clock_samples.size() == 3) {
                                last_clock_sent = Clock::now();
                                const auto best = *std::min_element(clock_samples.begin(), clock_samples.end());
                                ep->Send(json{{"type", "clock"}, {"offset_us", best.second}, {"rtt_us", best.first}}.dump());
                            }
                        }
                    }
                } else if (t == "metrics" || t == "backpressure") {
                    rec.Event(Us(), t, j);
                    if (t == "metrics" && self->on_metrics) self->on_metrics(j.dump());
                } else if (t == "error") {
                    Log("server error: " + j.value("message", std::string()));
                }
            }
            PumpConfirm();
            // the Mic button keeps listening: judge the level every 10 s of audio
            if (level_due.exchange(false)) AdjustMicLevel();
            if (mic_is_device && !gate && mic_level.Samples() >= 160000) AdjustMicLevel();
            // auto resume after an override once the user has been idle
            if (suspended && !killed && !ui_focused && !reconnect_hold && o.auto_resume_s > 0 &&
                Clock::now() - mon.LastInput() > std::chrono::duration<double>(o.auto_resume_s))
                HandBack("you were idle");
        }
    }
};

ClientSession::ClientSession(ClientOptions o) : impl_(std::make_unique<Impl>()) {
    impl_->self = this;
    impl_->o = std::move(o);
}

ClientSession::~ClientSession() { Stop(); }

bool ClientSession::Start(std::string* err) {
    Impl& I = *impl_;
    {
        const char* st = std::getenv("XDG_STATE_HOME");
        const char* home = std::getenv("HOME");
        const std::string dir = (st && *st ? std::string(st) : std::string(home ? home : ".") + "/.local/state") +
                                "/lattice-hyperdriver";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::string used;
        I.cap = capture::OpenScreenSource(I.o.capture, I.o.output, dir + "/portal-restore-token", &used, err);
        if (!I.cap) return false;
        I.Log("screen capture: " + std::string(used == "portal" ? "desktop portal (ScreenCast)"
                                              : used == "sck"  ? "ScreenCaptureKit"
                                                               : "compositor (ext-image-copy-capture)"));
    }
    if (!I.sink.Open(err)) return false;
    I.mon.on_input = [&I](Clock::time_point now, input::InputMonitor::Kind k) {
        using K = input::InputMonitor::Kind;
        if (I.suspended || I.killed) return;
        if (!I.busy && !I.confirm_open) return;  // no task: the user is just using their computer
        if (k != K::kKey && I.pointer_over_ui) return;  // the user is using the panel, not the desktop
        if (k == K::kKey && I.ui_focused) return;        // typing into the panel (which already holds the agent)
        if (k == K::kMotion && now.time_since_epoch().count() < I.motion_grace_until) return;
        std::lock_guard<std::mutex> g(I.exec_mu);  // after any action in progress
        I.suspended = true;
        I.sink.ReleaseAll();
        if (I.ep) I.ep->Send(json{{"type", "user"}, {"state", "override_start"}}.dump());
        I.rec.Event(I.Us(), "override", {{"state", "start"}});
        I.Log("physical input: the user has control");
        I.Status("paused");
    };
    I.mon.on_kill = [&I]() { I.Kill("Escape twice"); };
    if (!I.o.ptt_key.empty()) {
        const int code = input::InputMonitor::KeyCode(I.o.ptt_key);
        if (code < 0) {
            *err = "unknown push-to-talk key " + I.o.ptt_key;
            return false;
        }
        I.mon.SetPushToTalkKey(code);
        I.mon.on_ptt = [&I, this](bool down) {  // monitor thread
            std::string e;
            {  // always listening: the key forces speech while held and ends the sentence on release
                std::lock_guard<std::mutex> g(I.mic_mu);
                if (I.gate) {
                    I.gate->SetForced(down);
                    I.rec.Event(I.Us(), "ptt", {{"down", down}, {"listening", true}});
                    if (on_ptt) on_ptt(down);
                    return;
                }
            }
            if (down) {
                if (!StartMic("", &e)) I.Log("microphone: " + e);
                I.rec.Event(I.Us(), "ptt", {{"down", true}});
            } else {
                StopMic();
                I.rec.Event(I.Us(), "ptt", {{"down", false}});
            }
            if (on_ptt) on_ptt(down);
        };
    }
    if (!I.mon.Start(err)) return false;
    I.policy.Set(I.o.policy);
    {
        std::string ferr;
        I.field.Start();
        if (!I.focus.Start(&ferr)) {
            if (!I.o.policy.deny_windows.empty()) I.Log("window deny list not enforced: " + ferr);
        }
    }
    I.ep = net::Endpoint::Client(I.o.host, static_cast<uint16_t>(I.o.port), I.o.pin, err);
    if (!I.ep) return false;
    I.SendHello();
    for (int i = 0; i < 100 && !I.W; ++i) {
        I.ep->Wait(100);
        std::string line;
        while (I.ep->PopLine(&line)) {
            const auto j = json::parse(line, nullptr, false);
            if (j.value("type", "") == "welcome") {
                I.W = j.value("width", 0);
                I.H = j.value("height", 0);
                I.fps = j.value("fps", 10.0);
            } else if (j.value("type", "") == "error") {
                *err = "server: " + j.value("message", std::string());
                return false;
            }
        }
    }
    if (!I.W) {
        *err = "no welcome from the server";
        return false;
    }
    I.enc = std::make_unique<media::FrameEncoder>(I.W, I.H);
    I.t0 = Clock::now();
    I.privacy = I.o.privacy_masks;
    if (I.o.record) {
        const std::string root = I.o.record_root.empty() ? Recorder::DefaultRoot() : I.o.record_root;
        const uint64_t cap = I.o.record_max_gb > 0 ? static_cast<uint64_t>(I.o.record_max_gb * (1ULL << 30)) : 0;
        const int pruned = Recorder::Prune(root, I.o.record_retention_days, cap);
        std::string rerr;
        I.rec.SetFrameLimits(cap / 2, 2ULL << 30);
        if (I.rec.Open(root, &rerr)) {
            I.Log("recording to " + I.rec.Dir() + (pruned ? " (" + std::to_string(pruned) + " old session(s) removed)" : ""));
            I.rec.Event(0, "session", {{"client", I.o.client_name}, {"server", I.o.host},
                                       {"screen", {I.cap->Width(), I.cap->Height()}}, {"frames", {I.W, I.H}},
                                       {"fps", I.fps}, {"privacy_masks", I.privacy},
                                       // the wall clock at t_us 0 (Unix microseconds): lines the recording up with other logs
                                       {"t0_wall_us", std::chrono::duration_cast<std::chrono::microseconds>(
                                                          std::chrono::system_clock::now().time_since_epoch()).count() - I.Us()}});
        } else {
            I.Log("recording off: " + rerr);
        }
    }
    I.Log("connected: capturing " + I.cap->OutputName() + " " + std::to_string(I.cap->Width()) + "x" +
          std::to_string(I.cap->Height()) + " -> frames " + std::to_string(I.W) + "x" + std::to_string(I.H) + " at " +
          std::to_string(static_cast<int>(I.fps)) + " fps");
    running_ = true;
    I.cap_th = std::thread([&I]() { I.CaptureLoop(); });
    I.ep->SetRedial(true);  // FR-C-13: a lost connection is dialled again; the session waits for the user after it
    I.ctl_th = std::thread([&I]() { I.ControlLoop(); });
    return true;
}

bool ClientSession::StartMic(const std::string& target, std::string* err) {
    std::lock_guard<std::mutex> g(impl_->mic_mu);
    if (impl_->mic || !impl_->ep) return impl_->mic != nullptr;
    auto m = audio::MakeMicrophone(target);
    auto* ep = impl_->ep.get();
    Impl* I = impl_.get();
    const bool level = target.empty();  // the level is adjusted on the default input only
    I->mic_level.End();                 // a fresh utterance
    if (!m->Start(
            [ep, I, level](const int16_t* x, size_t n) {
                ep->SendAudio(x, n);
                if (level) I->mic_level.Feed(x, n);
            },
            err))
        return false;
    impl_->mic = std::move(m);
    impl_->mic_is_device = level;
    impl_->Log("microphone on");
    return true;
}

bool ClientSession::StartAudioFile(const std::string& path, std::string* err) {
    std::lock_guard<std::mutex> g(impl_->mic_mu);
    if (impl_->mic || !impl_->ep) return false;
    auto* ep = impl_->ep.get();
    auto m = audio::MakeWavSource(path, [ep]() { ep->EndAudio(); });
    if (!m->Start([ep](const int16_t* x, size_t n) { ep->SendAudio(x, n); }, err)) return false;
    impl_->mic = std::move(m);
    impl_->Log("playing " + path + " as the microphone");
    return true;
}

bool ClientSession::StartListening(std::string* err, const std::string& test_wav) {
    Impl* I = impl_.get();
    std::lock_guard<std::mutex> g(I->mic_mu);
    if (I->mic) return I->gate != nullptr;
    if (!I->ep) {
        *err = "not connected";
        return false;
    }
    auto* ep = I->ep.get();
    audio::VoiceGate::Options vo;
    vo.pause_ms = I->o.pause_ms;
    I->gate = std::make_unique<audio::VoiceGate>(
        vo,
        [ep, I](const int16_t* x, size_t n) {  // speech only
            ep->SendAudio(x, n);
            I->mic_level.Feed(x, n);
        },
        [ep, I]() {  // a pause: the sentence is over
            ep->EndAudio();
            I->level_due = true;
        });
    I->mic_level.End();
    audio::VoiceGate* gate = I->gate.get();
    auto m = test_wav.empty() ? audio::MakeMicrophone("") : audio::MakeWavSource(test_wav, [gate]() { gate->Flush(); });
    if (!m->Start([gate](const int16_t* x, size_t n) { gate->Feed(x, n); }, err)) {
        I->gate.reset();
        return false;
    }
    I->mic = std::move(m);
    I->Log("listening (only speech is sent; a pause ends a sentence)");
    return true;
}

void ClientSession::StopListening() {
    std::unique_ptr<audio::AudioSource> m;
    std::unique_ptr<audio::VoiceGate> gate;
    {
        std::lock_guard<std::mutex> g(impl_->mic_mu);
        if (!impl_->gate) return;
        m = std::move(impl_->mic);
        gate = std::move(impl_->gate);
    }
    if (m) m->Stop();
    gate->Flush();
    const auto st = gate->GetStats();
    char buf[160];
    std::snprintf(buf, sizeof(buf), "stopped listening: %llu of %llu frames sent (speech), %llu sentence(s), noise floor %.0f dBFS",
                  static_cast<unsigned long long>(st.sent), static_cast<unsigned long long>(st.frames),
                  static_cast<unsigned long long>(st.segments), st.floor_db);
    impl_->Log(buf);
}

bool ClientSession::Listening() const {
    std::lock_guard<std::mutex> g(impl_->mic_mu);
    return impl_->gate != nullptr;
}

void ClientSession::StopMic() {
    if (Listening()) return StopListening();
    std::unique_ptr<audio::AudioSource> m;
    {
        std::lock_guard<std::mutex> g(impl_->mic_mu);
        m = std::move(impl_->mic);
    }
    if (!m) return;
    m->Stop();
    if (impl_->ep) impl_->ep->EndAudio();
    impl_->Log("microphone off");
    if (impl_->mic_is_device.exchange(false)) impl_->AdjustMicLevel();  // between utterances: push-to-talk released
}

bool ClientSession::MicOn() const {
    std::lock_guard<std::mutex> g(impl_->mic_mu);
    return impl_->mic != nullptr;
}

void ClientSession::Resume() {
    Impl& I = *impl_;
    if (I.reconnect_hold.exchange(false) && I.ep && I.ep->Connected()) {  // "carry on" after a reconnect
        std::string t;
        {
            std::lock_guard<std::mutex> g(I.text_mu);
            t = I.last_text;
        }
        if (!t.empty()) {  // the backend session is new: give it the task again
            I.rec.Event(I.Us(), "user_text", {{"text", t}, {"again", true}});
            I.ep->Send(json{{"type", "text"},
                            {"text", "(The connection was lost and restored; the screen may have changed.) " + t}}
                           .dump());
        }
    }
    I.HandBack("Carry on");
}

void ClientSession::SetPointerOverUi(bool over) {
    Impl& I = *impl_;
    if (I.pointer_over_ui.exchange(over) && !over)  // leaving the panel: the hand is still moving
        I.motion_grace_until = (Clock::now() + Impl::kMotionGrace).time_since_epoch().count();
}

bool ClientSession::Suspended() const { return impl_->suspended.load(); }

void ClientSession::SetWatchOnly(bool on) { impl_->watch_only = on; }

void ClientSession::SetMasks(std::vector<std::array<double, 4>> m) {
    std::lock_guard<std::mutex> g(impl_->mask_mu);
    impl_->masks = std::move(m);
}

void ClientSession::SetControlRects(std::vector<std::array<double, 4>> r) {
    std::lock_guard<std::mutex> g(impl_->mask_mu);
    impl_->controls = std::move(r);
}

void ClientSession::Confirm(uint64_t id, bool approve) {
    std::lock_guard<std::mutex> g(impl_->answer_mu);
    impl_->answer = std::make_pair(id, approve);
}

void ClientSession::SetPolicy(PolicyConfig p) {
    std::lock_guard<std::mutex> g(impl_->policy_mu);
    impl_->policy.Set(std::move(p));
}

void ClientSession::SetUiFocused(bool f) {
    Impl& I = *impl_;
    if (I.ui_focused.exchange(f) == f || !I.ep || I.killed) return;
    // the user is in the client's own UI: the agent pauses as for an override (unless one is already going on).
    // Without a task there is nothing to pause (Execute still refuses input actions while our UI has the keyboard).
    if (I.suspended) return;
    if (f && !I.busy && !I.confirm_open) return;
    if (!f && !I.ui_hold.exchange(false)) return;
    if (f) I.ui_hold = true;
    I.ep->Send(json{{"type", "user"}, {"state", f ? "override_start" : "override_end"}}.dump());
    // say so: otherwise the panel reads "watching" while the agent is held
    I.Log(f ? "the agent waits while a Hyperdriver window has the keyboard" : "the agent has control again");
    I.Status(f ? "paused" : "watching");
}

double ClientSession::RttMs() const { return impl_->rtt_ms.load(); }
bool ClientSession::Connected() const { return impl_->ep && impl_->ep->Connected(); }

bool ClientSession::FocusKnown() const { return impl_->focus.Available(); }

void ClientSession::SetPrivacyMasks(std::vector<std::array<double, 4>> m) {
    std::lock_guard<std::mutex> g(impl_->mask_mu);
    impl_->privacy = std::move(m);
    impl_->rec.Event(impl_->Us(), "privacy_masks", {{"masks", impl_->privacy}});
}

std::string ClientSession::RecordingDir() const { return impl_->rec.IsOpen() ? impl_->rec.Dir() : ""; }

void ClientSession::SendText(const std::string& text) {
    {
        std::lock_guard<std::mutex> g(impl_->text_mu);
        impl_->last_text = text;
    }
    impl_->busy = true;  // a task starts (the backend's state follows)
    impl_->reconnect_hold = false;  // a new instruction is the say-so (and replaces the old task)
    impl_->rec.Event(impl_->Us(), "user_text", {{"text", text}});
    if (impl_->ep) impl_->ep->Send(json{{"type", "text"}, {"text", text}}.dump());
    impl_->HandBack("new instruction");  // giving the agent a task hands it control (also after a stop)
}

void ClientSession::Halt() {
    if (running_) impl_->Kill("Stop button");
}

void ClientSession::Stop() {
    Impl& I = *impl_;
    if (!running_.exchange(false)) return;
    StopListening();
    StopMic();
    I.stop = true;  // the control thread ends; then answer what it left open
    if (I.ctl_th.joinable()) I.ctl_th.join();
    if (I.open && I.ep) {
        I.killed = true;
        I.CloseConfirm(false, "stopped by the user");
    }
    if (I.ep) I.ep->Send(json{{"type", "bye"}}.dump());
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    I.stop = true;
    if (I.cap_th.joinable()) I.cap_th.join();
    if (I.ctl_th.joinable()) I.ctl_th.join();
    I.mon.Stop();
    I.sink.ReleaseAll();
    I.rec.Event(I.Us(), "end", {{"frames", stats_.frames.load()}, {"actions", stats_.actions.load()},
                                {"dropped", stats_.dropped.load()}});
    I.rec.Close();
}

}  // namespace hd
