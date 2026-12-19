// hyperdriver-cli: a Hyperdriver client without UI (testing / headless). Lines typed on stdin are sent as user
// instructions; actions, narration and state go to stdout.
//
//   hyperdriver-cli --server HOST [--port 47800] --pin SHA256HEX --token TOKEN [--output HDMI-A-2]
//                   [--text "first instruction"] [--seconds N] [--auto-resume 3] [--capture auto|wlr|portal]
//                   [--confirm type,send,delete,shortcut,all] [--deny-window SUBSTRING]... [--max-actions-per-s 10]
//                   [--max-type-chars 400] [--max-drag 1.0] [--answer ask|approve|deny] [--answer-delay 1]
//                   [--no-record] [--record-dir DIR] [--retention-days 7] [--mask X,Y,W,H]...
// --check: report what this computer still needs (uinput, input group, capture, microphone) and exit
// --ptt KEY: push-to-talk, the microphone streams while KEY is held (rightctrl, rightalt, f9-f12, scrolllock, pause)
// --mic: listen like the Mic button (only speech is sent, a pause ends a sentence); with --audio-file the file is
//        played through the same path instead of the microphone
// --no-auto-mic-level: leave the system microphone volume alone (default: adjusted between sentences)
// --mask: a privacy mask, fractions of the screen (0..1), blacked out before frames are sent or recorded.
// On stdin: an instruction, "c" (carry on after an override or a reconnect), or y / n for a confirmation.
// Confirmations (an action waiting for approval) are answered on stdin with "y" or "n" (--answer ask, the default),
// or automatically after --answer-delay seconds (tests).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#include "session/client_session.h"
#include "session/setup_check.h"

int main(int argc, char** argv) {
    hd::ClientOptions o;
    std::string first, audio_file;
    double seconds = 0, audio_delay = 2;
    bool mic = false;
    std::string answer_mode = "ask";
    double answer_delay = 1;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() { return std::string(i + 1 < argc ? argv[++i] : ""); };
        if (a == "--server") o.host = next();
        else if (a == "--port") o.port = std::stoi(next());
        else if (a == "--pin") o.pin = next();
        else if (a == "--token") o.token = next();
        else if (a == "--output") o.output = next();
        else if (a == "--capture") o.capture = next();
        else if (a == "--ptt") o.ptt_key = next();
        else if (a == "--no-auto-mic-level") o.auto_mic_level = false;
        else if (a == "--check") {  // FR-C-04: what this computer still needs
            const auto items = hd::CheckSetup();
            std::printf("%s", hd::FormatSetup(items).c_str());
            bool ok = true;
            for (const auto& it : items) ok = ok && (it.ok || !it.required);
            return ok ? 0 : 1;
        }
        else if (a == "--text") first = next();
        else if (a == "--seconds") seconds = std::stod(next());
        else if (a == "--auto-resume") o.auto_resume_s = std::stod(next());
        else if (a == "--mic") mic = true;
        else if (a == "--audio-file") audio_file = next();
        else if (a == "--audio-delay") audio_delay = std::stod(next());
        else if (a == "--confirm") {
            const std::string v = next();
            for (size_t b = 0; b <= v.size();) {
                const size_t e = std::min(v.find(',', b), v.size());
                if (e > b) o.policy.confirm.insert(v.substr(b, e - b));
                b = e + 1;
            }
        } else if (a == "--deny-window") o.policy.deny_windows.push_back(next());
        else if (a == "--max-actions-per-s") o.policy.max_actions_per_s = std::stod(next());
        else if (a == "--max-type-chars") o.policy.max_type_chars = std::stoul(next());
        else if (a == "--max-drag") o.policy.max_drag = std::stod(next());
        else if (a == "--answer") answer_mode = next();
        else if (a == "--no-record") o.record = false;
        else if (a == "--record-dir") o.record_root = next();
        else if (a == "--retention-days") o.record_retention_days = std::stod(next());
        else if (a == "--mask") {
            std::array<double, 4> m{};
            if (std::sscanf(next().c_str(), "%lf,%lf,%lf,%lf", &m[0], &m[1], &m[2], &m[3]) != 4) {
                std::fprintf(stderr, "--mask wants X,Y,W,H (fractions)\n");
                return 2;
            }
            o.privacy_masks.push_back(m);
        }
        else if (a == "--answer-delay") answer_delay = std::stod(next());
        else {
            std::fprintf(stderr, "unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    o.client_name = "hyperdriver-cli";
    hd::ClientSession s(o);
    auto stamp = []() {
        static const auto t0 = std::chrono::steady_clock::now();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    };
    s.on_log = [&](const std::string& m) { std::printf("[%7.3f] %s\n", stamp(), m.c_str()), std::fflush(stdout); };
    s.on_status = [&](const std::string& st) { std::printf("[%7.3f] status: %s\n", stamp(), st.c_str()), std::fflush(stdout); };
    s.on_transcript = [&](const std::string& t, bool final) {
        std::printf("[%7.3f] %s: %s\n", stamp(), final ? "heard" : "hearing", t.c_str()), std::fflush(stdout);
    };
    s.on_say = [&](const std::string& t, bool done) {
        if (done) std::printf("[%7.3f] say: %s\n", stamp(), t.c_str()), std::fflush(stdout);
    };
    s.on_point = [&](double fx, double fy) {
        std::printf("[%7.3f] pointing at %.3f, %.3f\n", stamp(), fx, fy), std::fflush(stdout);
    };
    std::atomic<uint64_t> asking{0};  // the open confirmation's id (0: none)
    s.on_confirm = [&](uint64_t id, const std::string& what, const std::string& reason, bool open) {
        if (!open) {
            asking = 0;
            std::printf("[%7.3f] confirmation %llu closed%s\n", stamp(), static_cast<unsigned long long>(id),
                        reason.empty() ? " (approved)" : (" (" + reason + ")").c_str());
            std::fflush(stdout);
            return;
        }
        asking = id;
        std::printf("[%7.3f] CONFIRM %llu: %s? (%s)%s\n", stamp(), static_cast<unsigned long long>(id), what.c_str(),
                    reason.c_str(), answer_mode == "ask" ? " [y/n]" : "");
        std::fflush(stdout);
        if (answer_mode != "ask")
            std::thread([&s, id, answer_delay, approve = answer_mode == "approve"]() {
                std::this_thread::sleep_for(std::chrono::duration<double>(answer_delay));
                s.Confirm(id, approve);
            }).detach();
    };
    std::string err;
    if (!s.Start(&err)) {
        std::fprintf(stderr, "start: %s\n", err.c_str());
        return 1;
    }
    if (!o.policy.deny_windows.empty() && !s.FocusKnown())
        std::fprintf(stderr, "warning: this compositor does not say which window has focus; --deny-window is not enforced\n");
    if (!first.empty()) s.SendText(first);
    if (mic && !s.StartListening(&err, audio_file)) std::fprintf(stderr, "listening: %s\n", err.c_str());
    std::thread audio_starter;
    if (!audio_file.empty() && !mic)
        audio_starter = std::thread([&]() {  // after a delay (the first frames go out first)
            std::this_thread::sleep_for(std::chrono::duration<double>(audio_delay));
            std::string e;
            std::printf("[%7.3f] speaking %s\n", stamp(), audio_file.c_str()), std::fflush(stdout);
            if (!s.StartAudioFile(audio_file, &e)) std::fprintf(stderr, "audio: %s\n", e.c_str());
        });
    std::atomic<bool> done{false};
    std::thread in([&]() {
        std::string line;
        while (!done && std::getline(std::cin, line)) {
            if (asking && (line == "y" || line == "n")) s.Confirm(asking, line == "y");
            else if (line == "c" || line == "carry on") s.Resume();
            else if (!line.empty()) s.SendText(line);  // hands control back too
        }
    });
    in.detach();
    const auto t_end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds > 0 ? seconds : 1e9);
    while (s.Running() && std::chrono::steady_clock::now() < t_end) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    done = true;
    if (audio_starter.joinable()) audio_starter.join();
    const auto& st = s.Stats();
    std::printf("frames %llu, actions %llu, dropped %llu; last frame: scale %.1f ms, JPEG %.1f ms (%.0f KB), capture->send %.1f ms\n",
                static_cast<unsigned long long>(st.frames.load()), static_cast<unsigned long long>(st.actions.load()),
                static_cast<unsigned long long>(st.dropped.load()), st.last_scale_ms.load(), st.last_jpeg_ms.load(),
                st.last_jpeg_kb.load(), st.last_capture_to_send_ms.load());
    s.Stop();
    // the stdin reader may be blocked in getline holding stdin's lock; exit() would wait for it while flushing
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(0);
}
