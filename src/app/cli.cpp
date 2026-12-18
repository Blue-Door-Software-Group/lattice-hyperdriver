// hyperdriver-cli: a Hyperdriver client without UI (testing / headless). Lines typed on stdin are sent as user
// instructions; actions, narration and state go to stdout.
//
//   hyperdriver-cli --server HOST [--port 47800] --pin SHA256HEX --token TOKEN [--output HDMI-A-2]
//                   [--text "first instruction"] [--seconds N] [--auto-resume 3]
#include <atomic>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <string>
#include <thread>

#include "session/client_session.h"

int main(int argc, char** argv) {
    hd::ClientOptions o;
    std::string first, audio_file;
    double seconds = 0, audio_delay = 2;
    bool mic = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() { return std::string(i + 1 < argc ? argv[++i] : ""); };
        if (a == "--server") o.host = next();
        else if (a == "--port") o.port = std::stoi(next());
        else if (a == "--pin") o.pin = next();
        else if (a == "--token") o.token = next();
        else if (a == "--output") o.output = next();
        else if (a == "--text") first = next();
        else if (a == "--seconds") seconds = std::stod(next());
        else if (a == "--auto-resume") o.auto_resume_s = std::stod(next());
        else if (a == "--mic") mic = true;
        else if (a == "--audio-file") audio_file = next();
        else if (a == "--audio-delay") audio_delay = std::stod(next());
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
    std::string err;
    if (!s.Start(&err)) {
        std::fprintf(stderr, "start: %s\n", err.c_str());
        return 1;
    }
    if (!first.empty()) s.SendText(first);
    if (mic && !s.StartMic("", &err)) std::fprintf(stderr, "microphone: %s\n", err.c_str());
    std::thread audio_starter;
    if (!audio_file.empty())
        audio_starter = std::thread([&]() {  // after a delay (the first frames go out first)
            std::this_thread::sleep_for(std::chrono::duration<double>(audio_delay));
            std::string e;
            std::printf("[%7.3f] speaking %s\n", stamp(), audio_file.c_str()), std::fflush(stdout);
            if (!s.StartAudioFile(audio_file, &e)) std::fprintf(stderr, "audio: %s\n", e.c_str());
        });
    std::atomic<bool> done{false};
    std::thread in([&]() {
        std::string line;
        while (!done && std::getline(std::cin, line))
            if (!line.empty()) s.SendText(line);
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
    return 0;
}
