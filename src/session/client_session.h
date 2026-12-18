#pragma once

// One Hyperdriver session from the controlled computer: capture -> scale -> JPEG -> QUIC, actions -> uinput, physical
// input -> override, Escape twice -> kill. UI-free; front ends (CLI, Qt app) attach through the callbacks.

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <array>
#include <vector>

namespace hd {

struct ClientOptions {
    std::string host = "127.0.0.1";
    int port = 47800;
    std::string pin, token;
    std::string output;            // Wayland output name ("" = first)
    double auto_resume_s = 3.0;    // after an override, resume once the user has been idle this long (<= 0: never)
    std::string client_name = "hyperdriver-client";
};

struct ClientStats {
    std::atomic<uint64_t> frames{0}, actions{0}, dropped{0};
    std::atomic<double> last_capture_to_send_ms{0}, last_scale_ms{0}, last_jpeg_ms{0}, last_jpeg_kb{0};
};

class ClientSession {
public:
    std::function<void(const std::string&)> on_log;                       // human-readable events
    std::function<void(const std::string& text, bool done)> on_say;       // narration / questions
    std::function<void(const std::string& state)> on_status;              // watching / acting / paused / ...
    // an action as executed (fx, fy: its point on the captured output, 0..1; < 0 when it has none)
    std::function<void(const std::string& name, double fx, double fy, const std::string& status)> on_action;
    // what speech recognition heard (final: the utterance ended and went to the agent)
    std::function<void(const std::string& text, bool final)> on_transcript;

    explicit ClientSession(ClientOptions o);
    ~ClientSession();
    bool Start(std::string* err);  // connect, hello / welcome, start capture + control threads
    void SendText(const std::string& text);
    // Voice (FR-C-31/32): stream the microphone (PipeWire; "" = default source) or, for tests, a 16 kHz mono WAV
    // file at real time; the backend transcribes it.
    bool StartMic(const std::string& target, std::string* err);
    bool StartAudioFile(const std::string& path, std::string* err);
    void StopMic();
    [[nodiscard]] bool MicOn() const;
    // After an override (the user took control): hand control back to the agent ("carry on", FR-C-51).
    void Resume();
    [[nodiscard]] bool Suspended() const;
    // Watch only (FR-C-54): the agent sees and talks but every input action is refused.
    void SetWatchOnly(bool on);
    // Regions of the captured output (fractions 0..1: x, y, w, h) blanked in every frame before it is sent: the
    // client's own overlay, so the model never reads it (FR-C-26).
    void SetMasks(std::vector<std::array<double, 4>> masks);
    void Stop();                   // bye, release inputs, join
    [[nodiscard]] bool Running() const { return running_.load(); }
    [[nodiscard]] const ClientStats& Stats() const { return stats_; }

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> running_{false};
    ClientStats stats_;
};

}  // namespace hd
