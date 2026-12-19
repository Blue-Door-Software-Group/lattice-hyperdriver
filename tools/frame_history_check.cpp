// frame_history_check: the stale-click guard's question on synthetic frames. Exit 0 when all pass.
#include <cstdio>
#include <vector>

#include "session/frame_history.h"

namespace {
int failures = 0;
const int W = 992, H = 416;
// a page: white, with a dark "button" at (bx, by) 60 x 24
std::vector<uint8_t> Page(int bx, int by) {
    std::vector<uint8_t> f(static_cast<size_t>(W) * H * 3, 250);
    for (int y = by; y < by + 24 && y < H; ++y)
        for (int x = bx; x < bx + 60 && x < W; ++x)
            for (int c = 0; c < 3; ++c) f[(static_cast<size_t>(y) * W + x) * 3 + c] = 40;
    return f;
}
void Expect(const char* name, bool got, bool want) {
    failures += got != want;
    std::printf("%-62s %s\n", name, got == want ? "ok" : "FAIL");
}
}  // namespace

int main() {
    hd::FrameHistory h;
    const auto a = Page(600, 200);
    h.Add(1, a.data(), W, H);
    const double fx = 630.0 / W, fy = 212.0 / H;  // the button's centre
    Expect("the frame decided on is the newest: no change", h.ChangedAround(1, fx, fy), false);
    h.Add(2, a.data(), W, H);
    Expect("a newer identical frame: no change", h.ChangedAround(1, fx, fy), false);
    const auto shifted = Page(600, 260);  // a banner pushed the page down 60 px
    h.Add(3, shifted.data(), W, H);
    Expect("the button moved away (layout shift): changed", h.ChangedAround(1, fx, fy), true);
    Expect("a far-away region in the same frames: no change", h.ChangedAround(1, 100.0 / W, 50.0 / H), false);
    Expect("an unknown frame id: say nothing (click goes ahead)", h.ChangedAround(99, fx, fy), false);
    Expect("frame id 0 (an old backend): say nothing", h.ChangedAround(0, fx, fy), false);
    std::printf("%s (%d failure(s))\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
