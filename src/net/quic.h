#pragma once

// QUIC endpoint for the Hyperdriver protocol (src/protocol/README.md; pinned copy of Lattice include/lattice/live/protocol), on OpenSSL 3.5's native QUIC.
// One network thread owns every SSL object; callers use thread-safe queues:
//   control: newline-delimited JSON lines on one bidirectional stream (the client opens it first);
//   frames:  one unidirectional client->server stream per frame; the receiver keeps only the newest complete one.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hd::net {

// A self-signed certificate + key (P-256) kept in `dir` (created on first use), and its SHA-256 fingerprint (hex).
struct Identity {
    std::string cert_path, key_path, fingerprint;
};
bool LoadOrCreateIdentity(const std::string& dir, Identity* out, std::string* err);
// A random hex token kept in dir/token (created on first use).
std::string LoadOrCreateToken(const std::string& dir);

class Endpoint {
public:
    // Server: listen on UDP `port` (all interfaces); one client connection at a time.
    static std::unique_ptr<Endpoint> Server(uint16_t port, const Identity& id, std::string* err);
    // Client: connect to host:port; the server certificate's SHA-256 fingerprint must equal `pin` (hex).
    static std::unique_ptr<Endpoint> Client(const std::string& host, uint16_t port, const std::string& pin,
                                            std::string* err);
    ~Endpoint();

    void Send(std::string line);                 // a control message (one JSON object, no newline)
    void SendFrame(std::vector<uint8_t> bytes);  // client: FrameHeader + payload on a new unidirectional stream
    // client: microphone audio. The first call opens the audio stream (AudioHeader first); EndAudio() closes it.
    void SendAudio(const int16_t* samples, size_t n);
    void EndAudio();
    // server: audio received since the last call (16 kHz mono); *ended: an audio stream finished
    bool TakeAudio(std::vector<int16_t>* samples, bool* ended);
    bool PopLine(std::string* line);             // next control message, if any
    bool TakeFrame(std::vector<uint8_t>* bytes); // newest complete frame since the last take, if any
    void Wait(int timeout_ms);                   // until input arrives or the timeout passes
    void CloseConnection();                      // server: end the current connection (ready for the next client)
    // client: after a lost connection, dial again every 2 s (Generation() + 1 on success; nothing queued while
    // disconnected is sent). Off by default; CloseConnection() still ends the client for good.
    void SetRedial(bool on);
    [[nodiscard]] bool Connected() const { return connected_.load(); }
    [[nodiscard]] uint64_t Generation() const { return generation_.load(); }  // +1 per (re)connection
    [[nodiscard]] std::string LastError() const;

    struct Impl;

private:
    Endpoint();
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> connected_{false};
    std::atomic<uint64_t> generation_{0};
    friend struct Impl;
};

}  // namespace hd::net
