// voice_gate_check: the always-listening gate on synthetic audio (room noise, speech-like bursts, pauses). Exit 0
// when all pass.
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#include "audio/voice_gate.h"

namespace {

int failures = 0;
std::mt19937 rng(7);

// seconds of noise at noise_db, or "speech" (a voiced, syllable-modulated tone) at speech_db over that noise
void Add(std::vector<int16_t>* v, double seconds, double noise_db, double speech_db = -200) {
    std::normal_distribution<double> n(0, 32768 * std::pow(10, noise_db / 20));
    const double a = 32768 * std::pow(10, speech_db / 20);
    const size_t start = v->size();
    for (size_t i = 0; i < static_cast<size_t>(seconds * 16000); ++i) {
        const double t = (start + i) / 16000.0;
        const double syll = 0.6 + 0.4 * std::sin(2 * M_PI * 4 * t);  // ~4 syllables a second
        const double s = a * syll * (std::sin(2 * M_PI * 180 * t) + 0.5 * std::sin(2 * M_PI * 360 * t));
        v->push_back(static_cast<int16_t>(std::max(-32768.0, std::min(32767.0, n(rng) + s))));
    }
}

struct Run {
    int segments = 0;
    double sent_s = 0;
};
Run Gate(const std::vector<int16_t>& a, hd::audio::VoiceGate::Options o = {}) {
    Run r;
    hd::audio::VoiceGate g(o, [&](const int16_t*, size_t n) { r.sent_s += n / 16000.0; }, [&] { ++r.segments; });
    for (size_t i = 0; i < a.size(); i += 512) g.Feed(a.data() + i, std::min<size_t>(512, a.size() - i));
    g.Flush();
    return r;
}

void Expect(const char* name, bool ok, const Run& r) {
    failures += !ok;
    std::printf("%-58s %-4s %d segment(s), %.2f s sent\n", name, ok ? "ok" : "FAIL", r.segments, r.sent_s);
}

}  // namespace

int main() {
    {  // a quiet room: nothing is sent
        std::vector<int16_t> a;
        Add(&a, 10, -60);
        const auto r = Gate(a);
        Expect("10 s of a quiet room: nothing sent", r.segments == 0 && r.sent_s == 0, r);
    }
    {  // a fan (-40 dBFS): still nothing (the floor follows the room)
        std::vector<int16_t> a;
        Add(&a, 10, -40);
        const auto r = Gate(a);
        Expect("10 s of fan noise (-40 dBFS): nothing sent", r.segments == 0, r);
    }
    {  // two sentences with a 3 s pause between them, in a quiet room
        std::vector<int16_t> a;
        Add(&a, 2, -60), Add(&a, 3, -60, -18), Add(&a, 3, -60), Add(&a, 2.5, -60, -18), Add(&a, 4, -60);
        const auto r = Gate(a);
        // sent: each sentence + its pre-roll (<= 0.3 s) + the pause that ended it (0.9 s); not the 9 s of silence
        Expect("2 sentences, 3 s apart: 2 segments, silence not sent", r.segments == 2 && r.sent_s < 5.5 + 2 * 1.3, r);
    }
    {  // a short breath (0.4 s) inside a sentence does not split it
        std::vector<int16_t> a;
        Add(&a, 1, -60), Add(&a, 1.5, -60, -18), Add(&a, 0.4, -60), Add(&a, 1.5, -60, -18), Add(&a, 2, -60);
        const auto r = Gate(a);
        Expect("a 0.4 s pause inside a sentence: 1 segment", r.segments == 1, r);
    }
    {  // speech over the fan
        std::vector<int16_t> a;
        Add(&a, 3, -40), Add(&a, 3, -40, -20), Add(&a, 3, -40);
        const auto r = Gate(a);
        Expect("a sentence over fan noise: 1 segment", r.segments == 1 && r.sent_s > 3, r);
    }
    {  // a 40 s monologue is cut at 15 s
        std::vector<int16_t> a;
        Add(&a, 1, -60), Add(&a, 40, -60, -18), Add(&a, 2, -60);
        const auto r = Gate(a);
        Expect("a 40 s monologue: cut into 3 segments", r.segments == 3, r);
    }
    {  // the pre-roll keeps the start: the first frame sent is from before the detector was sure
        std::vector<int16_t> a;
        Add(&a, 1, -60), Add(&a, 1, -60, -18), Add(&a, 2, -60);
        const auto r = Gate(a);
        Expect("pre-roll: more sent than the 1 s of speech alone", r.sent_s >= 1.0 + 0.9, r);
    }
    std::printf("%s (%d failure(s))\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
