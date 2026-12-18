#include "media/frame_encoder.h"

#include <turbojpeg.h>

#include <algorithm>
#include <chrono>

namespace hd::media {

namespace {
double Ms(std::chrono::steady_clock::time_point a) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
}
}  // namespace

FrameEncoder::FrameEncoder(int out_w, int out_h, int quality) : w_(out_w), h_(out_h), q_(quality) {
    tj_ = tjInitCompress();
    rgb_.resize(static_cast<size_t>(w_) * h_ * 3);
}

FrameEncoder::~FrameEncoder() {
    if (tj_) tjDestroy(static_cast<tjhandle>(tj_));
}

void FrameEncoder::Scale(const uint8_t* src, int sw, int sh, int stride, bool rgb_order) {
    if (sw != map_w_ || sh != map_h_) {  // source box of each output column / row (area average)
        x0_.resize(w_), x1_.resize(w_), y0_.resize(h_), y1_.resize(h_);
        for (int x = 0; x < w_; ++x) {
            x0_[x] = static_cast<int>(static_cast<int64_t>(x) * sw / w_);
            x1_[x] = std::max(x0_[x] + 1, static_cast<int>(static_cast<int64_t>(x + 1) * sw / w_));
        }
        for (int y = 0; y < h_; ++y) {
            y0_[y] = static_cast<int>(static_cast<int64_t>(y) * sh / h_);
            y1_[y] = std::max(y0_[y] + 1, static_cast<int>(static_cast<int64_t>(y + 1) * sh / h_));
        }
        map_w_ = sw, map_h_ = sh;
    }
    for (int y = 0; y < h_; ++y) {
        uint8_t* o = &rgb_[static_cast<size_t>(y) * w_ * 3];
        const int ya = y0_[y], yb = y1_[y];
        for (int x = 0; x < w_; ++x) {
            const int xa = x0_[x], xb = x1_[x];
            uint32_t b = 0, g = 0, r = 0;
            for (int yy = ya; yy < yb; ++yy) {
                const uint8_t* p = src + static_cast<size_t>(yy) * stride + static_cast<size_t>(xa) * 4;
                for (int xx = xa; xx < xb; ++xx, p += 4) b += p[0], g += p[1], r += p[2];
            }
            const uint32_t n = static_cast<uint32_t>((yb - ya) * (xb - xa));
            if (rgb_order) std::swap(r, b);  // the loop summed channel 0 into b and channel 2 into r
            o[0] = static_cast<uint8_t>((r + n / 2) / n);
            o[1] = static_cast<uint8_t>((g + n / 2) / n);
            o[2] = static_cast<uint8_t>((b + n / 2) / n);
            o += 3;
        }
    }
}

bool FrameEncoder::Encode(const uint8_t* src, int sw, int sh, int stride, bool rgb_order, std::vector<uint8_t>* jpeg) {
    auto t0 = std::chrono::steady_clock::now();
    Scale(src, sw, sh, stride, rgb_order);
    scale_ms_ = Ms(t0);
    t0 = std::chrono::steady_clock::now();
    unsigned char* buf = nullptr;
    unsigned long size = 0;
    const int r = tjCompress2(static_cast<tjhandle>(tj_), rgb_.data(), w_, 0, h_, TJPF_RGB, &buf, &size, TJSAMP_420,
                              q_, TJFLAG_FASTDCT);
    if (r != 0) return false;
    jpeg->assign(buf, buf + size);
    tjFree(buf);
    jpeg_ms_ = Ms(t0);
    return true;
}

}  // namespace hd::media
