// macOS back ends not written yet (docs/mac-client.md milestone 4): the focus watcher (window deny list, focus
// restore) and the microphone.

#include <string>
#include <vector>

#include "audio/audio_source.h"
#include "capture/focus_watcher.h"

namespace hd::capture {

struct FocusWatcher::State {};
FocusWatcher::FocusWatcher() = default;
FocusWatcher::~FocusWatcher() = default;
bool FocusWatcher::Start(std::string* err) {
    *err = "the focused window is not known on macOS yet";
    return false;
}
void FocusWatcher::Stop() {}
FocusWatcher::Window FocusWatcher::Focused() const { return {}; }
uint64_t FocusWatcher::FocusedToken() const { return 0; }
bool FocusWatcher::Activate(uint64_t) { return false; }
std::vector<FocusWatcher::Window> FocusWatcher::Windows() const { return {}; }
void FocusWatcher::CloseApp(const std::string&) {}

}  // namespace hd::capture

namespace hd::audio {

namespace {
class NoMicrophone : public AudioSource {
public:
    bool Start(Sink, std::string* err) override {
        *err = "the microphone is not supported on macOS yet";
        return false;
    }
    void Stop() override {}
};
}  // namespace

std::unique_ptr<AudioSource> MakePipeWireSource(const std::string&) { return std::make_unique<NoMicrophone>(); }

}  // namespace hd::audio
