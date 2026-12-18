// capture_probe: opens the platform's screen capture (Linux: compositor or portal; macOS: ScreenCaptureKit), reports
// the size, the time to the first frame and how many changed frames arrive in a few seconds, and saves the first
// frame as a PPM image.   capture_probe [--output NAME] [--seconds 3] [--save frame.ppm]
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>

#include "capture/screen_source.h"

int main(int argc, char** argv) {
    std::string output, save = "frame.ppm";
    double seconds = 3;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--output" && i + 1 < argc) output = argv[++i];
        else if (a == "--seconds" && i + 1 < argc) seconds = std::stod(argv[++i]);
        else if (a == "--save" && i + 1 < argc) save = argv[++i];
    }
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    std::string used, err;
    auto src = hd::capture::OpenScreenSource("auto", output, "", &used, &err);
    if (!src) {
        std::fprintf(stderr, "capture: %s\n", err.c_str());
        return 1;
    }
    std::printf("capture: %s, output %s, %dx%d, opened in %.0f ms\n", used.c_str(), src->OutputName().c_str(),
                src->Width(), src->Height(), std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
    int frames = 0;
    double first_ms = -1;
    const auto end = Clock::now() + std::chrono::duration<double>(seconds);
    while (Clock::now() < end) {
        const uint8_t* px = nullptr;
        int stride = 0;
        if (!src->Next(&px, &stride, 200, &err)) {
            if (!err.empty()) {
                std::fprintf(stderr, "capture: %s\n", err.c_str());
                return 1;
            }
            continue;
        }
        ++frames;
        if (first_ms < 0) {
            first_ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            std::ofstream f(save, std::ios::binary);
            f << "P6\n" << src->Width() << " " << src->Height() << "\n255\n";
            for (int y = 0; y < src->Height(); ++y)
                for (int x = 0; x < src->Width(); ++x) {
                    const uint8_t* p = px + static_cast<size_t>(y) * stride + x * 4;
                    const char rgb[3] = {static_cast<char>(src->RgbOrder() ? p[0] : p[2]), static_cast<char>(p[1]),
                                         static_cast<char>(src->RgbOrder() ? p[2] : p[0])};
                    f.write(rgb, 3);
                }
        }
    }
    std::printf("first frame after %.0f ms; %d changed frame(s) in %.1f s; saved %s\n", first_ms, frames, seconds,
                save.c_str());
    return frames > 0 ? 0 : 2;
}
