// The default microphone's input volume on macOS (CoreAudio): the device's gain in decibels where it reports one
// (kAudioDevicePropertyVolumeDecibels, within its range), else its scalar volume (0..1). The main element first,
// else every channel (many built-in and USB microphones only expose per-channel volume).

#include "audio/mic_level.h"

#import <CoreAudio/CoreAudio.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace hd::audio {

namespace {

AudioObjectPropertyAddress Addr(AudioObjectPropertySelector sel, AudioObjectPropertyElement el) {
    return AudioObjectPropertyAddress{sel, kAudioDevicePropertyScopeInput, el};
}

class CoreAudioMicVolume : public SystemMicVolume {
public:
    std::optional<double> Get() override {
        Refresh();
        float v = 0;
        if (els_.empty() || !Read(kAudioDevicePropertyVolumeScalar, els_[0], &v)) return std::nullopt;
        return v;
    }
    bool Set(double v) override {
        Refresh();
        bool ok = !els_.empty();
        for (auto el : els_) ok = Write(kAudioDevicePropertyVolumeScalar, el, static_cast<float>(std::clamp(v, 0.0, 1.0))) && ok;
        return ok;
    }
    bool Adjust(double db, double* from, double* to) override {
        Refresh();
        if (els_.empty()) return false;
        float s0 = 0, d0 = 0;
        if (!Read(kAudioDevicePropertyVolumeScalar, els_[0], &s0)) return false;
        *from = *to = s0;
        AudioValueRange range{};
        UInt32 n = sizeof(range);
        auto ra = Addr(kAudioDevicePropertyVolumeRangeDecibels, els_[0]);
        if (Read(kAudioDevicePropertyVolumeDecibels, els_[0], &d0) &&
            AudioObjectGetPropertyData(dev_, &ra, 0, nullptr, &n, &range) == noErr) {
            const float d1 = static_cast<float>(std::clamp(static_cast<double>(d0) + db, range.mMinimum, range.mMaximum));
            if (std::abs(d1 - d0) < 0.25f) return false;  // at the end of its range
            for (auto el : els_) Write(kAudioDevicePropertyVolumeDecibels, el, d1);
        } else {  // no decibel scale: the scalar, as a cubic slider like the others
            const double s1 = Scaled(s0, db);
            if (std::abs(s1 - s0) < 0.005) return false;
            for (auto el : els_) Write(kAudioDevicePropertyVolumeScalar, el, static_cast<float>(s1));
        }
        float s1 = s0;
        Read(kAudioDevicePropertyVolumeScalar, els_[0], &s1);
        *to = s1;
        return true;
    }
    std::string Name() const override { return "coreaudio"; }

    bool Available() {
        Refresh();
        return !els_.empty();
    }

private:
    // the current default input and the elements whose volume can be set
    void Refresh() {
        AudioObjectPropertyAddress a{kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal,
                                     kAudioObjectPropertyElementMain};
        AudioDeviceID d = 0;
        UInt32 n = sizeof(d);
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &n, &d) != noErr) d = 0;
        if (d == dev_ && !els_.empty()) return;
        dev_ = d;
        els_.clear();
        if (!dev_) return;
        if (Settable(kAudioObjectPropertyElementMain)) {
            els_.push_back(kAudioObjectPropertyElementMain);
            return;
        }
        for (AudioObjectPropertyElement el = 1; el <= 8; ++el)
            if (Settable(el)) els_.push_back(el);
    }
    bool Settable(AudioObjectPropertyElement el) {
        auto a = Addr(kAudioDevicePropertyVolumeScalar, el);
        Boolean s = false;
        return AudioObjectHasProperty(dev_, &a) && AudioObjectIsPropertySettable(dev_, &a, &s) == noErr && s;
    }
    bool Read(AudioObjectPropertySelector sel, AudioObjectPropertyElement el, float* v) {
        auto a = Addr(sel, el);
        UInt32 n = sizeof(*v);
        return AudioObjectHasProperty(dev_, &a) && AudioObjectGetPropertyData(dev_, &a, 0, nullptr, &n, v) == noErr;
    }
    bool Write(AudioObjectPropertySelector sel, AudioObjectPropertyElement el, float v) {
        auto a = Addr(sel, el);
        return AudioObjectSetPropertyData(dev_, &a, 0, nullptr, sizeof(v), &v) == noErr;
    }

    AudioDeviceID dev_ = 0;
    std::vector<AudioObjectPropertyElement> els_;
};

}  // namespace

std::unique_ptr<SystemMicVolume> MakeSystemMicVolume() {
    auto v = std::make_unique<CoreAudioMicVolume>();
    if (!v->Available()) return nullptr;
    return v;
}

}  // namespace hd::audio
