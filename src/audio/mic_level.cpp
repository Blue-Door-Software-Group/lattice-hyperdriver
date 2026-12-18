#include "audio/mic_level.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace hd::audio {

void MicLevel::Feed(const int16_t* x, size_t n) {
    std::lock_guard<std::mutex> g(mu_);
    for (size_t i = 0; i < n; ++i) {
        const int a = std::abs(static_cast<int>(x[i]));
        peak_ = std::max(peak_, a);
        if (a >= 32000) ++clipped_;  // within 0.2 dB of full scale
    }
    n_ += n;
}

size_t MicLevel::Samples() const {
    std::lock_guard<std::mutex> g(mu_);
    return n_;
}

MicLevel::Decision MicLevel::End() {
    size_t n, clipped;
    int peak;
    {
        std::lock_guard<std::mutex> g(mu_);
        n = n_, clipped = clipped_, peak = peak_;
        n_ = clipped_ = 0;
        peak_ = 0;
    }
    Decision d;
    if (n < kMinSamples) return d;
    const double peak_db = 20 * std::log10(std::max(peak, 1) / 32768.0);
    if (peak_db < kSilence) return d;
    char buf[96];
    if (clipped >= 5 || clipped * 10000 > n) {  // a handful of samples, or more than 0.01 %
        std::snprintf(buf, sizeof(buf), "the last sentence clipped (%zu samples at full scale)", clipped);
        d.db = -4, d.why = buf;
    } else if (peak_db > kHot) {
        std::snprintf(buf, sizeof(buf), "the last sentence nearly clipped (peak %.1f dBFS)", peak_db);
        d.db = -2, d.why = buf;
    } else if (peak_db < kQuiet) {
        std::snprintf(buf, sizeof(buf), "the last sentence was quiet (peak %.1f dBFS)", peak_db);
        d.db = std::min(6.0, kAim - peak_db), d.why = buf;
    }
    return d;
}

double SystemMicVolume::Scaled(double v, double db) {
    return std::clamp(v * std::pow(10.0, db / 60.0), 0.05, 1.0);  // amplitude = v^3 -> v scales by 10^(db/20/3)
}

namespace {

std::string Run(const std::string& cmd, bool* ok) {
    std::string out;
    FILE* p = popen((cmd + " 2>/dev/null").c_str(), "r");
    if (!p) {
        *ok = false;
        return out;
    }
    char buf[256];
    while (std::fgets(buf, sizeof(buf), p)) out += buf;
    *ok = pclose(p) == 0;
    return out;
}

class Wpctl : public SystemMicVolume {
public:
    std::optional<double> Get() override {
        bool ok = false;
        const std::string out = Run("wpctl get-volume @DEFAULT_AUDIO_SOURCE@", &ok);  // "Volume: 0.50 [MUTED]"
        double v = 0;
        if (!ok || std::sscanf(out.c_str(), "Volume: %lf", &v) != 1) return std::nullopt;
        return v;
    }
    bool Set(double v) override {
        char cmd[96];
        std::snprintf(cmd, sizeof(cmd), "wpctl set-volume @DEFAULT_AUDIO_SOURCE@ %.3f", v);
        bool ok = false;
        Run(cmd, &ok);
        return ok;
    }
    std::string Name() const override { return "wpctl"; }
};

class Pactl : public SystemMicVolume {
public:
    std::optional<double> Get() override {
        bool ok = false;
        // "Volume: mono: 32768 /  50% / -18.06 dB": the percentage is the cubic slider value
        const std::string out = Run("pactl get-source-volume @DEFAULT_SOURCE@", &ok);
        const auto pct = out.find('%');
        if (!ok || pct == std::string::npos) return std::nullopt;
        auto start = out.rfind('/', pct);
        if (start == std::string::npos) return std::nullopt;
        return std::atof(out.c_str() + start + 1) / 100.0;
    }
    bool Set(double v) override {
        char cmd[96];
        std::snprintf(cmd, sizeof(cmd), "pactl set-source-volume @DEFAULT_SOURCE@ %d%%", static_cast<int>(v * 100 + 0.5));
        bool ok = false;
        Run(cmd, &ok);
        return ok;
    }
    std::string Name() const override { return "pactl"; }
};

}  // namespace

std::unique_ptr<SystemMicVolume> MakeSystemMicVolume() {
    {
        auto w = std::make_unique<Wpctl>();
        if (w->Get()) return w;
    }
    auto p = std::make_unique<Pactl>();
    if (p->Get()) return p;
    return nullptr;
}

}  // namespace hd::audio
