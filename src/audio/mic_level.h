#pragma once

// Automatic microphone level (FR-C-31 voice input): watches each utterance as it is captured and, between
// utterances, turns the system's input volume down when speech clipped and up when it was too quiet. Clipping cannot
// be undone after the converter, so the level has to change at the source: the system input volume, which on
// PipeWire drives the device's hardware gain where it has one.
//
// MicLevel is the decision only (no system calls, testable); SystemMicVolume reads and sets the default input's
// volume (Linux: WirePlumber's wpctl, else pipewire-pulse's pactl).

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace hd::audio {

class MicLevel {
public:
    struct Decision {
        double db = 0;    // change of the signal level (dB): < 0 down, > 0 up, 0 none
        std::string why;  // for the log, e.g. "the last sentence clipped (peak 0.0 dBFS)"
    };
    // target band for an utterance's peak (dBFS): above kHot it is turned down, below kQuiet up toward kAim
    static constexpr double kHot = -1.0, kQuiet = -18.0, kAim = -9.0;
    void Feed(const int16_t* x, size_t n);  // capture thread
    // The utterance ended (push-to-talk released, or a listening window): decide, and start a new utterance.
    // Fewer than kMinSamples, or no sound above kSilence: no decision (nothing was said).
    Decision End();
    [[nodiscard]] size_t Samples() const;
    static constexpr size_t kMinSamples = 8000;  // 0.5 s at 16 kHz
    static constexpr double kSilence = -40.0;    // peak below this: nothing was said

private:
    mutable std::mutex mu_;
    size_t n_ = 0, clipped_ = 0;
    int peak_ = 0;
};

class SystemMicVolume {
public:
    virtual ~SystemMicVolume() = default;
    // the default input's volume as the system shows it (0..1, cubic like the volume sliders); nullopt: unknown
    virtual std::optional<double> Get() = 0;
    virtual bool Set(double v) = 0;
    virtual std::string Name() const = 0;  // "wpctl" / "pactl" / "coreaudio"
    // the volume that changes the signal by db (the slider is cubic: signal amplitude = volume^3)
    static double Scaled(double v, double db);
    // Change the signal by db. *from / *to: the volume before / after as the system shows it. False: unknown or no
    // change possible (at the end of its range: *to == *from). Default: Get, Scaled, Set (a cubic slider);
    // macOS sets the device's gain in decibels directly.
    virtual bool Adjust(double db, double* from, double* to) {
        const auto v = Get();
        if (!v) return false;
        *from = *v;
        *to = Scaled(*v, db);
        if (*to - *from < 0.005 && *from - *to < 0.005) {
            *to = *from;
            return false;
        }
        return Set(*to);
    }
};

// the platform's control of the default input (Linux: wpctl, else pactl; macOS: CoreAudio); nullptr when none
std::unique_ptr<SystemMicVolume> MakeSystemMicVolume();

}  // namespace hd::audio
