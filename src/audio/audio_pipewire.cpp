#include "audio/audio_source.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <cstring>
#include <mutex>

namespace hd::audio {

namespace {

class PipeWireSource : public AudioSource {
public:
    explicit PipeWireSource(std::string target) : target_(std::move(target)) {}
    ~PipeWireSource() override { Stop(); }

    bool Start(Sink sink, std::string* err) override {
        sink_ = std::move(sink);
        pw_init(nullptr, nullptr);
        loop_ = pw_thread_loop_new("hd-mic", nullptr);
        if (!loop_) {
            *err = "pw_thread_loop_new failed";
            return false;
        }
        pw_properties* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
                                                 PW_KEY_MEDIA_ROLE, "Communication", PW_KEY_APP_NAME, "Hyperdriver",
                                                 nullptr);
        if (!target_.empty()) pw_properties_set(props, PW_KEY_TARGET_OBJECT, target_.c_str());
        static const pw_stream_events events = {
            .version = PW_VERSION_STREAM_EVENTS,
            .process = [](void* data) { static_cast<PipeWireSource*>(data)->Process(); },
        };
        stream_ = pw_stream_new_simple(pw_thread_loop_get_loop(loop_), "hyperdriver-microphone", props, &events, this);
        uint8_t buf[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
        spa_audio_info_raw info{};
        info.format = SPA_AUDIO_FORMAT_S16_LE;
        info.rate = 16000;
        info.channels = 1;
        const spa_pod* params[1] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};
        if (pw_stream_connect(stream_, PW_DIRECTION_INPUT, PW_ID_ANY,
                              static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS |
                                                           PW_STREAM_FLAG_RT_PROCESS),
                              params, 1) < 0) {
            *err = "pw_stream_connect failed";
            return false;
        }
        pw_thread_loop_start(loop_);
        return true;
    }

    void Stop() override {
        if (loop_) pw_thread_loop_stop(loop_);
        if (stream_) pw_stream_destroy(stream_);
        if (loop_) pw_thread_loop_destroy(loop_);
        stream_ = nullptr;
        loop_ = nullptr;
    }

private:
    void Process() {
        pw_buffer* b = pw_stream_dequeue_buffer(stream_);
        if (!b) return;
        spa_buffer* buf = b->buffer;
        if (buf->datas[0].data && sink_) {
            const uint32_t off = std::min(buf->datas[0].chunk->offset, buf->datas[0].maxsize);
            const uint32_t size = std::min(buf->datas[0].chunk->size, buf->datas[0].maxsize - off);
            sink_(reinterpret_cast<const int16_t*>(static_cast<uint8_t*>(buf->datas[0].data) + off), size / 2);
        }
        pw_stream_queue_buffer(stream_, b);
    }
    std::string target_;
    Sink sink_;
    pw_thread_loop* loop_ = nullptr;
    pw_stream* stream_ = nullptr;
};

// ---- WAV file at real time ----

}  // namespace

std::unique_ptr<AudioSource> MakePipeWireSource(const std::string& target) {
    return std::make_unique<PipeWireSource>(target);
}

}  // namespace hd::audio
