#pragma once

#include <cstdlib>

// Where frames come from (ADR 0001 D12 ScreenSource). Two Wayland back ends:
//   - wlr: ext-image-copy-capture-v1 straight from the compositor (wlroots 0.19+: labwc, sway, Wayfire); no prompt;
//   - portal: xdg-desktop-portal ScreenCast + PipeWire (GNOME, KDE, and wlroots through xdg-desktop-portal-wlr); the
//     desktop asks the user once, then the restore token skips the question.
// MakeScreenSource("auto") tries wlr first, then the portal.

#include <cstdint>
#include <memory>
#include <string>

namespace hd::capture {

// Whether frames show the mouse pointer. Off by default: after a click the pointer sits on what was clicked and
// hides small controls (a star that filled in), and computer-use models learn from screenshots without one.
// HD_CAPTURE_CURSOR=1 shows it.
inline bool CaptureCursor() {
    const char* v = std::getenv("HD_CAPTURE_CURSOR");
    return v && v[0] == '1';
}

class ScreenSource {
public:
    virtual ~ScreenSource() = default;
    // Start capturing `output` ("" = the first one; the portal lets the user choose instead).
    virtual bool Open(const std::string& output, std::string* err) = 0;
    [[nodiscard]] virtual int Width() const = 0;
    [[nodiscard]] virtual int Height() const = 0;
    [[nodiscard]] virtual const std::string& OutputName() const = 0;
    // memory order of a pixel: false B, G, R, X; true R, G, B, X
    [[nodiscard]] virtual bool RgbOrder() const = 0;
    // +1 every time the captured size changes mid-session (FR-C-27)
    [[nodiscard]] virtual int GeometryGeneration() const = 0;
    // Wait (up to timeout_ms) for the next changed frame; *px: Height() rows of *stride bytes, valid until the next
    // call. False with an empty *err: no frame yet (or the size changed: check GeometryGeneration()).
    virtual bool Next(const uint8_t** px, int* stride, int timeout_ms, std::string* err) = 0;
    [[nodiscard]] virtual const char* Kind() const = 0;  // "wlr" or "portal"
};

// kind: "auto", "wlr" or "portal". restore_token_file: where the portal's permission token is kept ("" = none).
std::unique_ptr<ScreenSource> MakeScreenSource(const std::string& kind, const std::string& restore_token_file);
// Open with fallback: for "auto", wlr first and then the portal. *used names the back end that worked.
std::unique_ptr<ScreenSource> OpenScreenSource(const std::string& kind, const std::string& output,
                                               const std::string& restore_token_file, std::string* used,
                                               std::string* err);

}  // namespace hd::capture
