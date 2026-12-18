// macOS back ends not written yet (docs/mac-client.md milestones 3 and 4): input injection (CGEvent), the override
// and kill-switch monitor (event tap), the focus watcher and the microphone. Until they exist the app runs in Watch
// only on macOS (the agent sees and talks but every input action is refused), so nothing here is ever asked to act.

#include <string>
#include <vector>

#include "audio/audio_source.h"
#include "capture/focus_watcher.h"
#include "input/input_monitor.h"
#include "input/input_sink.h"

namespace hd::input {

struct InputSink::Impl {};
InputSink::InputSink() : impl_(std::make_unique<Impl>()) {}
InputSink::~InputSink() = default;
bool InputSink::Open(std::string*) { return true; }  // watch only: never asked to act
void InputSink::Move(double, double) {}
void InputSink::Click(int, int) {}
void InputSink::Down(int) {}
void InputSink::Up(int) {}
void InputSink::Scroll(int, int) {}
bool InputSink::Keys(const std::vector<std::string>&) { return false; }
std::string InputSink::Type(const std::string& text) { return text; }
void InputSink::ReleaseAll() {}

InputMonitor::~InputMonitor() { Stop(); }
bool InputMonitor::Start(std::string*) { return true; }  // no override / kill switch yet: watch only
void InputMonitor::Stop() {}
void InputMonitor::Loop() {}
int InputMonitor::KeyCode(const std::string& name) {
    return name == "rightctrl" || name == "rightalt" || name == "f9" || name == "f10" || name == "f11" ||
                   name == "f12" || name == "scrolllock" || name == "pause" || name == "menu"
               ? 0
               : -1;
}

}  // namespace hd::input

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
