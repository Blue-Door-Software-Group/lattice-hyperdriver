// mic_level_check: MicLevel's decisions on synthetic utterances (no system calls). Exit 0 when all pass.
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "audio/mic_level.h"

namespace {

int failures = 0;

// an utterance: a 200 Hz tone at the given peak (dBFS), seconds long; clip: drive it past full scale by that much
std::vector<int16_t> Tone(double peak_db, double seconds, double clip_db = 0) {
    std::vector<int16_t> x(static_cast<size_t>(seconds * 16000));
    const double a = 32767 * std::pow(10.0, (peak_db + clip_db) / 20.0);
    for (size_t i = 0; i < x.size(); ++i) {
        const double v = a * std::sin(2 * M_PI * 200 * i / 16000.0);
        x[i] = static_cast<int16_t>(std::max(-32768.0, std::min(32767.0, v)));
    }
    return x;
}

void Expect(const char* name, const std::vector<int16_t>& x, double lo, double hi) {
    hd::audio::MicLevel m;
    for (size_t i = 0; i < x.size(); i += 320) m.Feed(x.data() + i, std::min<size_t>(320, x.size() - i));
    const auto d = m.End();
    const bool ok = d.db >= lo && d.db <= hi;
    failures += !ok;
    std::printf("%-34s %+5.1f dB %-4s %s\n", name, d.db, ok ? "ok" : "FAIL", d.why.c_str());
}

}  // namespace

int main() {
    Expect("clipped (driven 6 dB over)", Tone(0, 2, 6), -4, -4);
    Expect("hot (peak -0.5 dBFS)", Tone(-0.5, 2), -2, -2);
    Expect("good (peak -6 dBFS)", Tone(-6, 2), 0, 0);
    Expect("good (peak -15 dBFS)", Tone(-15, 2), 0, 0);
    Expect("quiet (peak -24 dBFS)", Tone(-24, 2), 6, 6);
    Expect("quieter (peak -30 dBFS): capped", Tone(-30, 2), 6, 6);
    Expect("a bit quiet (peak -19 dBFS)", Tone(-19, 2), 6, 6);
    Expect("silence (peak -50 dBFS)", Tone(-50, 2), 0, 0);
    Expect("too short (0.3 s, clipped)", Tone(0, 0.3, 6), 0, 0);
    // the slider is cubic: -4 dB of signal from 0.5
    const double v = hd::audio::SystemMicVolume::Scaled(0.5, -4);
    const bool ok = std::abs(20 * std::log10(std::pow(v, 3) / std::pow(0.5, 3)) + 4) < 0.01;
    failures += !ok;
    std::printf("%-34s %.3f       %s\n", "slider 0.5, -4 dB", v, ok ? "ok" : "FAIL");
    std::printf("%s (%d failure(s))\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
