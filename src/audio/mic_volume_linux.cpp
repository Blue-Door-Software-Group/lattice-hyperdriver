// The default microphone's volume on Linux: WirePlumber's wpctl, else pipewire-pulse's pactl.

#include "audio/mic_level.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace hd::audio {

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
