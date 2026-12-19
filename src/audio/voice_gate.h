#pragma once

// Always-listening voice gate: decides, 20 ms at a time, whether someone is talking. Only speech leaves the client
// (silence is never sent), with a short pre-roll so a sentence's first syllable is kept; a pause ends the segment
// (on_end: the backend finalises that sentence at once instead of waiting out its own silence timeout).
// Speech = a frame clearly above the room's own noise floor, which it keeps learning while nobody talks (a fan, a
// quiet room). Costs microseconds per frame on the capture thread.
//
// SetForced(true) (push-to-talk held while always listening): everything is speech; SetForced(false) ends the
// segment at once.

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

namespace hd::audio {

class VoiceGate {
public:
    struct Options {
        double over_floor_db = 12;   // a frame this far above the noise floor is voiced
        double min_level_db = -55;   // and never below this (a dead-quiet room's floor is not speech's floor)
        int start_ms = 60;           // voiced this long in a row: speech has started
        int pause_ms = 900;          // silent this long: the sentence has ended
        int preroll_ms = 300;        // kept from before the start
        int max_segment_ms = 15000;  // a monologue is cut into segments of at most this
    };
    using Out = std::function<void(const int16_t* x, size_t n)>;
    VoiceGate(Options o, Out out, std::function<void()> on_end);
    void Feed(const int16_t* x, size_t n);  // any chunk size (16 kHz mono)
    void SetForced(bool on);
    void Flush();                           // the microphone stops: end a segment in progress
    [[nodiscard]] bool InSpeech() const;
    struct Stats {
        uint64_t frames = 0, sent = 0, segments = 0;
        double floor_db = 0;
    };
    [[nodiscard]] Stats GetStats() const;
    static constexpr int kFrame = 320;  // 20 ms

private:
    void Frame(const int16_t* f);
    void End();
    Options o_;
    Out out_;
    std::function<void()> on_end_;
    mutable std::mutex mu_;
    std::vector<int16_t> part_;               // samples waiting for a whole frame
    std::deque<std::vector<int16_t>> pre_;    // the last frames before speech started
    bool speech_ = false, forced_ = false, floor_set_ = false;
    int voiced_run_ = 0, silent_ms_ = 0, segment_ms_ = 0;
    double floor_db_ = -60;
    Stats st_;
};

}  // namespace hd::audio
