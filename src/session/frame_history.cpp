#include "session/frame_history.h"

#include <algorithm>
#include <cstdlib>

namespace hd {

void FrameHistory::Add(uint64_t id, const uint8_t* rgb, int w, int h) {
    Thumb t{id, w / 2, h / 2, {}};
    t.g.resize(static_cast<size_t>(t.w) * t.h);
    for (int y = 0; y < t.h; ++y)
        for (int x = 0; x < t.w; ++x) {
            const uint8_t* p = rgb + (static_cast<size_t>(2 * y) * w + 2 * x) * 3;
            t.g[static_cast<size_t>(y) * t.w + x] = static_cast<uint8_t>((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8);
        }
    std::lock_guard<std::mutex> g(mu_);
    frames_.push_back(std::move(t));
    while (frames_.size() > 64) frames_.pop_front();
}

bool FrameHistory::ChangedAround(uint64_t since, double fx, double fy) const {
    std::lock_guard<std::mutex> g(mu_);
    if (!since || frames_.empty() || frames_.back().id == since) return false;
    const Thumb* old = nullptr;
    for (const auto& t : frames_)
        if (t.id == since) old = &t;
    const Thumb& now = frames_.back();
    if (!old || old->w != now.w || old->h != now.h) return false;
    const int cx = static_cast<int>(fx * now.w), cy = static_cast<int>(fy * now.h);
    int changed = 0, n = 0;
    for (int y = std::max(0, cy - kRadius); y <= std::min(now.h - 1, cy + kRadius); ++y)
        for (int x = std::max(0, cx - kRadius); x <= std::min(now.w - 1, cx + kRadius); ++x) {
            const size_t i = static_cast<size_t>(y) * now.w + x;
            changed += std::abs(int(now.g[i]) - int(old->g[i])) > kPixelDiff;
            ++n;
        }
    return n > 0 && changed > kChangedShare * n;
}

}  // namespace hd
