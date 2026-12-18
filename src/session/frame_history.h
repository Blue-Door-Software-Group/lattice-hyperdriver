#pragma once

// The last frames sent, kept small (half-resolution grayscale), to answer one question before a click: did the screen
// change under the click point since the frame the model decided on? A layout shift (a banner pushing the page down)
// or a page still loading (a spinner turning into content) changes it; a click there would hit something else.

#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace hd {

class FrameHistory {
public:
    // a frame as sent: RGB, w x h
    void Add(uint64_t id, const uint8_t* rgb, int w, int h);
    // Did the region around (fx, fy) (fractions of the frame) change between frame `since` and the newest frame?
    // false when `since` is the newest, or unknown (too old, or 0): then nothing can be said and the click goes ahead.
    [[nodiscard]] bool ChangedAround(uint64_t since, double fx, double fy) const;
    static constexpr int kRadius = 12;            // half-resolution pixels around the point (~60 screen px at 2560 wide)
    static constexpr int kPixelDiff = 24;         // grey levels: a pixel that changed
    static constexpr double kChangedShare = 0.12; // of the patch's pixels: the region changed

private:
    struct Thumb {
        uint64_t id;
        int w, h;
        std::vector<uint8_t> g;
    };
    mutable std::mutex mu_;
    std::deque<Thumb> frames_;  // oldest first, at most 64
};

}  // namespace hd
