#pragma once

// Captured screen (32-bit B, G, R, X) -> the negotiated frame size (area-average downscale) -> RGB -> JPEG.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace hd::media {

class FrameEncoder {
public:
    FrameEncoder(int out_w, int out_h, int quality = 85);
    ~FrameEncoder();
    // Scale and encode; returns false on encoder failure. `rgb` (out_w x out_h x 3) stays available after.
    // rgb_order: source pixels are R, G, B, X in memory (else B, G, R, X)
    bool Encode(const uint8_t* src, int src_w, int src_h, int src_stride, bool rgb_order, std::vector<uint8_t>* jpeg);
    [[nodiscard]] const std::vector<uint8_t>& Rgb() const { return rgb_; }
    // Regions (fractions 0..1: x, y, w, h) filled with a flat neutral grey after scaling (the client's own UI).
    void SetMasks(std::vector<std::array<double, 4>> m) { masks_ = std::move(m); }
    [[nodiscard]] double LastScaleMs() const { return scale_ms_; }
    [[nodiscard]] double LastJpegMs() const { return jpeg_ms_; }

private:
    void Scale(const uint8_t* src, int src_w, int src_h, int src_stride, bool rgb_order);
    int w_, h_, q_;
    void* tj_ = nullptr;
    std::vector<uint8_t> rgb_;
    std::vector<int> x0_, x1_, y0_, y1_;  // source box per output column / row
    int map_w_ = 0, map_h_ = 0;
    double scale_ms_ = 0, jpeg_ms_ = 0;
    std::vector<std::array<double, 4>> masks_;
};

}  // namespace hd::media
