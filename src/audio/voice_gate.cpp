#include "audio/voice_gate.h"

#include <algorithm>
#include <cmath>

namespace hd::audio {

VoiceGate::VoiceGate(Options o, Out out, std::function<void()> on_end)
    : o_(o), out_(std::move(out)), on_end_(std::move(on_end)) {}

void VoiceGate::Feed(const int16_t* x, size_t n) {
    std::lock_guard<std::mutex> g(mu_);
    part_.insert(part_.end(), x, x + n);
    size_t i = 0;
    for (; i + kFrame <= part_.size(); i += kFrame) Frame(part_.data() + i);
    part_.erase(part_.begin(), part_.begin() + static_cast<long>(i));
}

void VoiceGate::Frame(const int16_t* f) {
    ++st_.frames;
    double sq = 0;
    for (int i = 0; i < kFrame; ++i) sq += double(f[i]) * f[i];
    const double db = 10 * std::log10(sq / kFrame / (32768.0 * 32768.0) + 1e-12);
    if (!floor_set_) floor_db_ = db, floor_set_ = true;
    const bool voiced = forced_ || db > std::max(floor_db_ + o_.over_floor_db, o_.min_level_db);
    if (!speech_) {
        // the noise floor follows the room while nobody talks: down fast, up slowly
        floor_db_ += (db - floor_db_) * (db < floor_db_ ? 0.3 : 0.02);
        pre_.emplace_back(f, f + kFrame);
        while (static_cast<int>(pre_.size()) * 20 > o_.preroll_ms) pre_.pop_front();
        voiced_run_ = voiced ? voiced_run_ + 1 : 0;
        if (voiced_run_ * 20 >= o_.start_ms) {  // speech: send the pre-roll (which holds these voiced frames)
            speech_ = true;
            silent_ms_ = segment_ms_ = 0;
            for (auto& p : pre_) out_(p.data(), p.size()), ++st_.sent, segment_ms_ += 20;
            pre_.clear();
        }
        return;
    }
    out_(f, kFrame);
    ++st_.sent;
    segment_ms_ += 20;
    silent_ms_ = voiced ? 0 : silent_ms_ + 20;
    if (silent_ms_ >= o_.pause_ms) End();                 // a pause: the sentence is over
    else if (segment_ms_ >= o_.max_segment_ms) End(), speech_ = voiced;  // a long monologue: cut and go on
}

void VoiceGate::End() {
    speech_ = false;
    voiced_run_ = silent_ms_ = segment_ms_ = 0;
    ++st_.segments;
    on_end_();
}

void VoiceGate::SetForced(bool on) {
    std::lock_guard<std::mutex> g(mu_);
    forced_ = on;
    if (!on && speech_) End();  // push-to-talk released: that sentence is over now
}

void VoiceGate::Flush() {
    std::lock_guard<std::mutex> g(mu_);
    if (speech_) End();
}

bool VoiceGate::InSpeech() const {
    std::lock_guard<std::mutex> g(mu_);
    return speech_;
}

VoiceGate::Stats VoiceGate::GetStats() const {
    std::lock_guard<std::mutex> g(mu_);
    Stats s = st_;
    s.floor_db = floor_db_;
    return s;
}

}  // namespace hd::audio
