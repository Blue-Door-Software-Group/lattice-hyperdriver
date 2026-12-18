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

    explicit ClientSession(ClientOptions o);
    ~ClientSession();
    bool Start(std::string* err);  // connect, hello / welcome, start capture + control threads
    void SendText(const std::string& text);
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
