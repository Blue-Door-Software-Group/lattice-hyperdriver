#include "session/client_session.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <nlohmann/json.hpp>
#include <vector>

#include "audio/audio_source.h"
#include "capture/wayland_capture.h"
#include "input/evdev_monitor.h"
#include "input/uinput_sink.h"
#include "media/frame_encoder.h"
#include "net/quic.h"
#include "protocol/protocol.h"

namespace hd {

using json = nlohmann::ordered_json;
using Clock = std::chrono::steady_clock;

struct ClientSession::Impl {
    ClientSession* self;
    ClientOptions o;
    std::unique_ptr<net::Endpoint> ep;
    capture::WaylandCapture cap;
    input::UinputSink sink;
    input::EvdevMonitor mon;
    std::unique_ptr<media::FrameEncoder> enc;
    int W = 0, H = 0;
    double fps = 10;
    Clock::time_point t0;
    std::thread cap_th, ctl_th;
    std::atomic<bool> stop{false}, suspended{false}, killed{false}, watch_only{false};
    std::mutex mask_mu, mic_mu;
    std::unique_ptr<audio::AudioSource> mic;
    std::vector<std::array<double, 4>> masks;
    std::mutex exec_mu;  // one action at a time; override waits for it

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
        std::vector<uint8_t> jpeg;
        while (!stop) {
            const uint8_t* px = nullptr;
            int stride = 0;
            std::string err;
            // at most fps frames per second: wait out the interval, then take the newest changed frame
            const auto due = last_send + std::chrono::duration_cast<Clock::duration>(interval);
            if (Clock::now() < due) std::this_thread::sleep_until(due);
            if (!cap.Next(&px, &stride, 100, &err)) {
                if (!err.empty()) {
                    Log("capture: " + err);
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                }
                continue;
            }
            const auto at = Clock::now();
            std::vector<std::array<double, 4>> m;
            {
                std::lock_guard<std::mutex> g(mask_mu);
                m = masks;
            }
            enc->SetMasks(m);
            if (!enc->Encode(px, cap.Width(), cap.Height(), stride, cap.RgbOrder(), &jpeg)) {
                Log("JPEG encode failed");
                continue;
            }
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
            last_send = Clock::now();
            auto& st = self->stats_;
            ++st.frames;
            st.last_capture_to_send_ms = std::chrono::duration<double, std::milli>(last_send - at).count();
            st.last_scale_ms = enc->LastScaleMs();
            st.last_jpeg_ms = enc->LastJpegMs();
            st.last_jpeg_kb = jpeg.size() / 1024.0;
        }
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
        auto need_xy = [&]() {
            if (!has_xy) *reason = "no coordinate";
            return has_xy;
        };
        if (name == "left_click" || name == "right_click" || name == "middle_click" || name == "double_click" ||
            name == "triple_click") {
            if (!need_xy()) return "refused";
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
            if (!skipped.empty()) *reason = "characters without a key: " + skipped;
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
        } else {
            *reason = "unknown action";
            return "refused";
        }
        return "executed";
    }

    void ControlLoop() {
        while (!stop) {
            ep->Wait(20);
            if (!ep->Connected()) {
                Log("connection lost");
                stop = true;
                break;
            }
            std::string line;
            while (ep->PopLine(&line)) {
                const auto j = json::parse(line, nullptr, false);
                if (j.is_discarded()) continue;
                const std::string t = j.value("type", "");
                if (t == "action") {
                    std::string reason, status;
                    {
                        std::lock_guard<std::mutex> g(exec_mu);
                        if (suspended || killed) {
                            status = "dropped";
                            reason = killed ? "stopped by the user" : "the user has control";
                            ++self->stats_.dropped;
                        } else if (watch_only && j.value("name", "") != "wait" && j.value("name", "") != "terminate" &&
                                   j.value("name", "") != "answer") {
                            status = "refused";
                            reason = "watch-only mode: the user only wants you to look and talk";
                        } else {
                            status = Execute(j, &reason);
                            ++self->stats_.actions;
                        }
                    }
                    Log("action " + j.value("name", std::string("?")) + " " + j.value("params", json::object()).dump() +
                        " -> " + status + (reason.empty() ? "" : " (" + reason + ")"));
                    if (self->on_action) {
                        const auto c = j.value("params", json::object()).value("coordinate", json::array());
                        const bool xy = c.size() == 2 && c[0].is_number() && c[1].is_number();
                        self->on_action(j.value("name", std::string()), xy ? (c[0].get<double>() + 0.5) / 1000 : -1,
                                        xy ? (c[1].get<double>() + 0.5) / 1000 : -1, status);
                    }
                    json r{{"type", "report"}, {"id", j["id"]}, {"status", status},
                           {"t_us", std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count()}};
                    if (!reason.empty()) r["reason"] = reason;
                    ep->Send(r.dump());
                } else if (t == "say") {
                    if (self->on_say) self->on_say(j.value("text", ""), j.value("done", false));
                } else if (t == "transcript") {
                    if (self->on_transcript) self->on_transcript(j.value("text", ""), j.value("final", false));
                } else if (t == "status") {
                    Status(j.value("state", ""));
                } else if (t == "error") {
                    Log("server error: " + j.value("message", std::string()));
                }
            }
            // auto resume after an override once the user has been idle
            if (suspended && !killed && o.auto_resume_s > 0 &&
                Clock::now() - mon.LastInput() > std::chrono::duration<double>(o.auto_resume_s)) {
                suspended = false;
                ep->Send(json{{"type", "user"}, {"state", "override_end"}}.dump());
                Log("user idle: agent resumes");
                Status("watching");
            }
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
    if (!I.cap.Open(I.o.output, err)) return false;
    if (!I.sink.Open(err)) return false;
    I.mon.on_input = [&I](Clock::time_point) {
        if (I.suspended || I.killed) return;
        std::lock_guard<std::mutex> g(I.exec_mu);  // after any action in progress
        I.suspended = true;
        I.sink.ReleaseAll();
        if (I.ep) I.ep->Send(json{{"type", "user"}, {"state", "override_start"}}.dump());
        I.Log("physical input: the user has control");
        I.Status("paused");
    };
    I.mon.on_kill = [&I, this]() {
        I.killed = true;
        I.sink.ReleaseAll();
        if (I.ep) I.ep->Send(json{{"type", "user"}, {"state", "kill"}}.dump());
        I.Log("Escape twice: stopped");
        I.Status("stopped");
    };
    if (!I.mon.Start(err)) return false;
    I.ep = net::Endpoint::Client(I.o.host, static_cast<uint16_t>(I.o.port), I.o.pin, err);
    if (!I.ep) return false;
    I.ep->Send(json{{"type", "hello"}, {"protocol", proto::kVersion}, {"token", I.o.token},
                    {"screen", {{"width", I.cap.Width()}, {"height", I.cap.Height()}}}, {"tier", "fast"},
                    {"client", I.o.client_name}}
                   .dump());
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
    I.Log("connected: capturing " + I.cap.OutputName() + " " + std::to_string(I.cap.Width()) + "x" +
          std::to_string(I.cap.Height()) + " -> frames " + std::to_string(I.W) + "x" + std::to_string(I.H) + " at " +
          std::to_string(static_cast<int>(I.fps)) + " fps");
    running_ = true;
    I.cap_th = std::thread([&I]() { I.CaptureLoop(); });
    I.ctl_th = std::thread([&I]() { I.ControlLoop(); });
    return true;
}

bool ClientSession::StartMic(const std::string& target, std::string* err) {
    std::lock_guard<std::mutex> g(impl_->mic_mu);
    if (impl_->mic || !impl_->ep) return impl_->mic != nullptr;
    auto m = audio::MakePipeWireSource(target);
    auto* ep = impl_->ep.get();
    if (!m->Start([ep](const int16_t* x, size_t n) { ep->SendAudio(x, n); }, err)) return false;
    impl_->mic = std::move(m);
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

void ClientSession::StopMic() {
    std::unique_ptr<audio::AudioSource> m;
    {
        std::lock_guard<std::mutex> g(impl_->mic_mu);
        m = std::move(impl_->mic);
    }
    if (!m) return;
    m->Stop();
    if (impl_->ep) impl_->ep->EndAudio();
    impl_->Log("microphone off");
}

bool ClientSession::MicOn() const {
    std::lock_guard<std::mutex> g(impl_->mic_mu);
    return impl_->mic != nullptr;
}

void ClientSession::Resume() {
    Impl& I = *impl_;
    if (!I.suspended || I.killed) return;
    I.suspended = false;
    if (I.ep) I.ep->Send(json{{"type", "user"}, {"state", "override_end"}}.dump());
    I.Log("the agent has control again");
    I.Status("watching");
}

bool ClientSession::Suspended() const { return impl_->suspended.load(); }

void ClientSession::SetWatchOnly(bool on) { impl_->watch_only = on; }

void ClientSession::SetMasks(std::vector<std::array<double, 4>> m) {
    std::lock_guard<std::mutex> g(impl_->mask_mu);
    impl_->masks = std::move(m);
}

void ClientSession::SendText(const std::string& text) {
    if (impl_->ep) impl_->ep->Send(json{{"type", "text"}, {"text", text}}.dump());
}

void ClientSession::Stop() {
    Impl& I = *impl_;
    if (!running_.exchange(false)) return;
    StopMic();
    if (I.ep) I.ep->Send(json{{"type", "bye"}}.dump());
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    I.stop = true;
    if (I.cap_th.joinable()) I.cap_th.join();
    if (I.ctl_th.joinable()) I.ctl_th.join();
    I.mon.Stop();
    I.sink.ReleaseAll();
}

}  // namespace hd
