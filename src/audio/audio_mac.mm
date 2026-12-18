// macOS microphone (docs/mac-client.md, milestone 4): AVAudioEngine's input node, converted to 16 kHz mono signed
// 16-bit (like the PipeWire source on Linux) with AVAudioConverter, delivered in small pieces. Needs the Microphone
// permission. target "" = the system's default input.

#include "audio/audio_source.h"

#import <AVFoundation/AVFoundation.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace hd::audio {

namespace {

class MacMicrophone : public AudioSource {
public:
    ~MacMicrophone() override { Stop(); }

    bool Start(Sink sink, std::string* err) override {
        if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] != AVAuthorizationStatusAuthorized) {
            *err = "the microphone is not allowed (System Settings → Privacy & Security → Microphone)";
            return false;
        }
        sink_ = std::move(sink);
        engine_ = [[AVAudioEngine alloc] init];
        AVAudioInputNode* in = engine_.inputNode;
        AVAudioFormat* hw = [in outputFormatForBus:0];
        rate_ = hw.sampleRate;
        channels_ = hw.channelCount;
        if (hw.sampleRate <= 0 || hw.channelCount == 0) {
            *err = "no microphone";
            return false;
        }
        out_ = [[AVAudioFormat alloc] initWithCommonFormat:AVAudioPCMFormatInt16
                                                sampleRate:16000
                                                  channels:1
                                               interleaved:YES];
        conv_ = [[AVAudioConverter alloc] initFromFormat:hw toFormat:out_];
        if (!conv_) {
            *err = "cannot convert the microphone's audio to 16 kHz mono";
            return false;
        }
        MacMicrophone* self = this;
        [in installTapOnBus:0
                 bufferSize:static_cast<AVAudioFrameCount>(hw.sampleRate / 50)  // ~20 ms
                     format:hw
                      block:^(AVAudioPCMBuffer* buf, AVAudioTime*) { self->OnBuffer(buf); }];
        NSError* e = nil;
        [engine_ prepare];
        if (![engine_ startAndReturnError:&e]) {
            [in removeTapOnBus:0];
            *err = std::string("microphone: ") + (e ? e.localizedDescription.UTF8String : "could not start");
            return false;
        }
        return true;
    }

    void Stop() override {
        if (!engine_) return;
        [engine_.inputNode removeTapOnBus:0];
        [engine_ stop];
        engine_ = nil;
        // diagnostics: what came in and what went out
        std::fprintf(stderr, "microphone: %.0f Hz x %u in, %llu frames in, %llu samples out, peak %.1f dBFS\n", rate_,
                     channels_, static_cast<unsigned long long>(in_frames_.load()),
                     static_cast<unsigned long long>(out_samples_.load()),
                     20 * std::log10(std::max(1, peak_.load()) / 32768.0));
    }

private:
    void OnBuffer(AVAudioPCMBuffer* buf) {
        in_frames_ += buf.frameLength;
        const double ratio = 16000.0 / buf.format.sampleRate;
        const auto cap = static_cast<AVAudioFrameCount>(buf.frameLength * ratio + 64);
        AVAudioPCMBuffer* out = [[AVAudioPCMBuffer alloc] initWithPCMFormat:out_ frameCapacity:cap];
        __block bool fed = false;
        NSError* e = nil;
        [conv_ convertToBuffer:out
                         error:&e
            withInputFromBlock:^AVAudioBuffer*(AVAudioPacketCount, AVAudioConverterInputStatus* status) {
                if (fed) {
                    *status = AVAudioConverterInputStatus_NoDataNow;
                    return nil;
                }
                fed = true;
                *status = AVAudioConverterInputStatus_HaveData;
                return buf;
            }];
        if (e) std::fprintf(stderr, "microphone: convert: %s\n", e.localizedDescription.UTF8String);
        if (out.frameLength > 0 && sink_) {
            const int16_t* x = out.int16ChannelData[0];
            int p = peak_.load();
            for (AVAudioFrameCount i = 0; i < out.frameLength; ++i) p = std::max(p, std::abs(static_cast<int>(x[i])));
            peak_ = p;
            out_samples_ += out.frameLength;
            sink_(x, out.frameLength);
        }
    }

    Sink sink_;
    double rate_ = 0;
    unsigned channels_ = 0;
    std::atomic<uint64_t> in_frames_{0}, out_samples_{0};
    std::atomic<int> peak_{0};
    AVAudioEngine* engine_ = nil;
    AVAudioFormat* out_ = nil;
    AVAudioConverter* conv_ = nil;
};

}  // namespace

std::unique_ptr<AudioSource> MakeMicrophone(const std::string&) { return std::make_unique<MacMicrophone>(); }

}  // namespace hd::audio
