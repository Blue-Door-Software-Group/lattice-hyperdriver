// crash_press: fault injection for stuck inputs (NFR-REL-01). Opens the client's input devices, moves to (fx, fy),
// presses the left button (or holds a key) and dies with SIGKILL without releasing anything.
//   crash_press FX FY
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "input/uinput_sink.h"

int main(int argc, char** argv) {
    hd::input::UinputSink sink;
    std::string err;
    if (!sink.Open(&err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    sink.Move(argc > 1 ? std::atof(argv[1]) : 0.5, argc > 2 ? std::atof(argv[2]) : 0.5);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    sink.Down(0);
    std::printf("pressed; dying without release\n");
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    std::raise(SIGKILL);
    return 0;
}
