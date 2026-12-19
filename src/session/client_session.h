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

#include "session/action_policy.h"

namespace hd {

struct ClientOptions {
    std::string host = "127.0.0.1";
    int port = 47800;
    std::string pin, token;
    std::string output;            // Wayland output name ("" = first)
    // screen capture back end: "auto" (the compositor's ext-image-copy-capture, else the desktop portal), "wlr",
    // "portal" (xdg-desktop-portal ScreenCast + PipeWire: GNOME, KDE)
    std::string capture = "auto";
    // push-to-talk key (FR-C-31; InputMonitor::KeyCode names, e.g. "rightctrl"; "" = none): the microphone streams
    // while it is held
    std::string ptt_key;
    // after an override, hand control back once the user has been idle this long (<= 0: only Carry on or a new
    // instruction hands it back)
    double auto_resume_s = 2.0;
    // adjust the system's microphone input volume between utterances: down when speech clipped, up when it was too
    // quiet (the default input only)
    bool auto_mic_level = true;
    int pause_ms = 900;  // listening (the Mic button): silence that ends a sentence
    std::string client_name = "hyperdriver-client";
    // what the agent should know about this client's own UI on the screen (masked out of its frames), added to the description of
    // the computer it gets at the start ("" none)
    std::string own_ui;
    PolicyConfig policy;           // limits, confirm-before-act categories, window deny list (D9)
    double confirm_timeout_s = 60; // an unanswered confirmation is declined after this long
    // diagnostics recording (FR-C-70): frames as sent + events, local only; on by default
    bool record = true;
    std::string record_root;         // "" = ~/.local/share/lattice-hyperdriver/recordings
    double record_retention_days = 7;  // older sessions are deleted at start (<= 0: keep all)
    // and the oldest are deleted until all recordings fit in this (GB); a session stops keeping frames at half of
    // it, or when the disk has less than 2 GB free (an idle Mac filled its disk: frames come at up to 2 MB/s)
    double record_max_gb = 2;
    // privacy masks (FR-C-25): regions of the captured screen (fractions x, y, w, h) blacked out before a frame is
    // encoded, so they are neither sent nor recorded
    std::vector<std::array<double, 4>> privacy_masks;
};

struct ClientStats {
    std::atomic<uint64_t> frames{0}, actions{0}, dropped{0};
    std::atomic<double> last_capture_to_send_ms{0}, last_scale_ms{0}, last_jpeg_ms{0}, last_jpeg_kb{0};
};

class ClientSession {
public:
    std::function<void(const std::string&)> on_log;                       // human-readable events
    std::function<void(const std::string& text, bool done)> on_say;       // narration / questions
    // where a finished narration points (FR-C-61): fx, fy on the captured output (0..1); called right after on_say
    std::function<void(double fx, double fy)> on_point;
    std::function<void(bool talking)> on_ptt;  // the push-to-talk key went down / up
    // the backend's live metrics (FR-B-71), as its JSON message, every ~2 s while the agent is active
    std::function<void(const std::string& metrics_json)> on_metrics;
    std::function<void(const std::string& state)> on_status;              // watching / acting / paused / ...
    // an action as executed (fx, fy: its point on the captured output, 0..1; < 0 when it has none)
    std::function<void(const std::string& name, double fx, double fy, const std::string& status)> on_action;
    // what speech recognition heard (final: the utterance ended and went to the agent)
    std::function<void(const std::string& text, bool final)> on_transcript;
    // confirm-before-act: an action waits for the user's approval (open), or the question is over (!open: answered,
    // timed out or stopped). Answer with Confirm(id, approve).
    std::function<void(uint64_t id, const std::string& what, const std::string& reason, bool open)> on_confirm;
    // the agent restyles its captions (the style_captions action, when the user asked): its params as JSON
    // {"text_color", "background", "size", "position"}; "same" / size 0 keeps a setting, "default" restores it
    std::function<void(const std::string& params_json)> on_style;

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
    // Listening (the Mic button, until it is clicked again): the default microphone through the voice gate; only
    // speech is sent and each pause ends a sentence, while the agent works or waits. StopListening ends a sentence in
    // progress. Push-to-talk is separate (StartMic while the key is held); while listening, holding it forces speech
    // and releasing it ends the sentence.
    // test_wav (tests): a 16 kHz mono WAV played at real time instead of the microphone, through the same gate
    bool StartListening(std::string* err, const std::string& test_wav = "");
    void StopListening();
    [[nodiscard]] bool Listening() const;
    // After an override (the user took control) or a stop: hand control back to the agent ("carry on", FR-C-51).
    // SendText does this too: a new instruction is the user's say-so. For 1.5 s after control goes back, pointer
    // motion alone does not take it again (the hand leaving the panel); a click, the wheel or a key still does.
    void Resume();
    // The pointer is over the client's own panel: pointer input there is using the panel, not taking control.
    void SetPointerOverUi(bool over);
    [[nodiscard]] bool Suspended() const;
    // Watch only (FR-C-54): the agent sees and talks but every input action is refused.
    void SetWatchOnly(bool on);
    // Regions of the captured output (fractions 0..1: x, y, w, h) blanked in every frame before it is sent: the
    // client's own overlay, so the model never reads it (FR-C-26).
    void SetMasks(std::vector<std::array<double, 4>> masks);
    // Where the client's own buttons are (fractions, as SetMasks): the agent's clicks there are refused.
    void SetControlRects(std::vector<std::array<double, 4>> rects);
    void SetPrivacyMasks(std::vector<std::array<double, 4>> masks);  // replaces ClientOptions::privacy_masks
    [[nodiscard]] std::string RecordingDir() const;  // "" when not recording
    // FR-C-12: round trip to the backend from the heartbeat (ms; < 0 before the first pong), and whether connected
    [[nodiscard]] double RttMs() const;
    [[nodiscard]] bool Connected() const;
    // The user's answer to an on_confirm question. Answering also hands control back after an override (reaching
    // for Allow / Deny is the user's own input, not taking over).
    void Confirm(uint64_t id, bool approve);
    void SetPolicy(PolicyConfig p);
    // The client's own UI has keyboard focus (the user is typing in it): input actions are not run meanwhile, so
    // the agent's keys can never operate the client itself (or send words as the user's).
    void SetUiFocused(bool focused);
    // whether the window deny list can be enforced here (the compositor tells which window has focus)
    [[nodiscard]] bool FocusKnown() const;
    // Stop the agent's task and stay connected (as Escape twice does): it watches until the next instruction.
    void Halt();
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
