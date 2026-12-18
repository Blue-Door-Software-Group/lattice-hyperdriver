#pragma once

// Microphone audio for Hyperdriver voice input: 16 kHz mono signed 16-bit, delivered in small pieces.
//   PipeWire capture of the default source (or a named node), or a WAV file played at real time (tests).

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace hd::audio {

using Sink = std::function<void(const int16_t* samples, size_t n)>;

class AudioSource {
public:
    virtual ~AudioSource() = default;
    virtual bool Start(Sink sink, std::string* err) = 0;
    virtual void Stop() = 0;
};

// PipeWire capture (needs a running PipeWire session; target "" = the default microphone)
// the microphone: Linux PipeWire, macOS AVAudioEngine (target "" = the default input)
std::unique_ptr<AudioSource> MakeMicrophone(const std::string& target = "");
// A 16 kHz mono s16 WAV file, delivered in 20 ms pieces at real time; on_end runs when it has been played
std::unique_ptr<AudioSource> MakeWavSource(const std::string& path, std::function<void()> on_end);

}  // namespace hd::audio
