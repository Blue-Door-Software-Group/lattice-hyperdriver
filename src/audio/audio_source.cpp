#include "audio/audio_source.h"

#include <chrono>
#include <cstring>
#include <fstream>
#include <mutex>
#include <vector>

namespace hd::audio {

namespace {

// ---- PipeWire ----
class WavSource : public AudioSource {
public:
    WavSource(std::string path, std::function<void()> on_end) : path_(std::move(path)), on_end_(std::move(on_end)) {}
    ~WavSource() override { Stop(); }

    bool Start(Sink sink, std::string* err) override {
        std::ifstream f(path_, std::ios::binary);
        if (!f) {
            *err = "cannot read " + path_;
            return false;
        }
        std::vector<char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        // minimal RIFF parse: find "fmt " and "data"
        auto find = [&](const char* id, size_t from) -> size_t {
            for (size_t i = from; i + 8 <= d.size();) {
                uint32_t len;
                std::memcpy(&len, &d[i + 4], 4);
                if (std::memcmp(&d[i], id, 4) == 0) return i;
                i += 8 + len + (len & 1);
            }
            return std::string::npos;
        };
        const size_t fmt = find("fmt ", 12), data = find("data", 12);
        if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4) || fmt == std::string::npos || data == std::string::npos) {
            *err = path_ + " is not a WAV file";
            return false;
        }
        uint16_t channels, bits;
        uint32_t rate, len;
        std::memcpy(&channels, &d[fmt + 10], 2);
        std::memcpy(&rate, &d[fmt + 12], 4);
        std::memcpy(&bits, &d[fmt + 22], 2);
        std::memcpy(&len, &d[data + 4], 4);
        if (channels != 1 || rate != 16000 || bits != 16) {
            *err = path_ + ": need 16 kHz mono 16-bit";
            return false;
        }
        len = std::min<uint32_t>(len, static_cast<uint32_t>(d.size() - data - 8));
        samples_.resize(len / 2);
        std::memcpy(samples_.data(), &d[data + 8], samples_.size() * 2);
        sink_ = std::move(sink);
        th_ = std::thread([this]() {
            auto next = std::chrono::steady_clock::now();
            for (size_t i = 0; i < samples_.size() && !stop_; i += 320) {  // 20 ms
                sink_(samples_.data() + i, std::min<size_t>(320, samples_.size() - i));
                next += std::chrono::milliseconds(20);
                std::this_thread::sleep_until(next);
            }
            if (!stop_ && on_end_) on_end_();
        });
        return true;
    }

    void Stop() override {
        stop_ = true;
        if (th_.joinable()) th_.join();
    }

private:
    std::string path_;
    std::function<void()> on_end_;
    std::vector<int16_t> samples_;
    Sink sink_;
    std::thread th_;
    std::atomic<bool> stop_{false};
};

}  // namespace

std::unique_ptr<AudioSource> MakeWavSource(const std::string& path, std::function<void()> on_end) {
    return std::make_unique<WavSource>(path, std::move(on_end));
}

}  // namespace hd::audio
