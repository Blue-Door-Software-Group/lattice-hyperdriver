#pragma once

// Screen capture on wlroots-family compositors (labwc, sway, ...) through the standard ext-image-copy-capture-v1
// protocol. The compositor completes a capture only once the output has changed since the previous one, so Next()
// returns changed frames only. Pixels arrive as 32-bit XRGB / ARGB or XBGR / ABGR (see RgbOrder) in a reused shm buffer.

#include <cstdint>
#include <memory>
#include <string>

#include "capture/screen_source.h"

namespace hd::capture {

class WaylandCapture : public ScreenSource {
public:
    WaylandCapture();
    ~WaylandCapture() override;
    // Connect to $WAYLAND_DISPLAY and capture output `output_name` ("" = the first one), cursor painted in.
    bool Open(const std::string& output_name, std::string* err) override;
    [[nodiscard]] int Width() const override;
    [[nodiscard]] int Height() const override;
    [[nodiscard]] const std::string& OutputName() const override;
    // memory order of a pixel: false B, G, R, X (XRGB8888 / ARGB8888); true R, G, B, X (XBGR8888 / ABGR8888)
    [[nodiscard]] bool RgbOrder() const override;
    // +1 every time the output changes size (resolution, scale) mid-session; Width / Height then report the new size
    // (FR-C-27). A Next() that fails because of the change returns false with an empty *err.
    [[nodiscard]] int GeometryGeneration() const override;
    // Wait (up to timeout_ms) for the next changed frame. On success *px points at Height() rows of `*stride` bytes,
    // valid until the next call.
    bool Next(const uint8_t** px, int* stride, int timeout_ms, std::string* err) override;
    [[nodiscard]] const char* Kind() const override { return "wlr"; }

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace hd::capture
