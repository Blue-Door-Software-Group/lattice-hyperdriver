// click_at FX FY [N] [BUTTON]: move a separate absolute pointer to (FX, FY) (fractions of the screen) and click N times with BUTTON
// (left, right or middle; default left). N 0: move only.
// Uses a Hyperdriver-named device, so the client does not count it as the user taking control. UI tests.
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "input/input_sink.h"

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: click_at FX FY [N] [left|right|middle]\n");
        return 2;
    }
    hd::input::InputSink s;
    std::string err;
    if (!s.Open(&err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(800));  // the compositor picks up the new device
    s.Move(std::stod(argv[1]), std::stod(argv[2]));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const std::string b = argc > 4 ? argv[4] : "left";
    const int button = b == "right" ? 1 : b == "middle" ? 2 : 0;
    if (b != "left" && b != "right" && b != "middle") {
        std::fprintf(stderr, "button: left, right or middle\n");
        return 2;
    }
    if (argc < 4 || std::stoi(argv[3]) > 0) s.Click(button, argc > 3 ? std::stoi(argv[3]) : 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    return 0;
}
