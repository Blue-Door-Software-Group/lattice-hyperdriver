// Prints the focused window (app id, title) whenever it changes, for N seconds (default 10).
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "capture/focus_watcher.h"

int main(int argc, char** argv) {
    const double secs = argc > 1 ? std::stod(argv[1]) : 10;
    hd::capture::FocusWatcher w;
    std::string err;
    if (!w.Start(&err)) {
        std::fprintf(stderr, "focus: %s\n", err.c_str());
        return 1;
    }
    std::string last = "\x01";
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(secs);
    while (std::chrono::steady_clock::now() < end) {
        const auto f = w.Focused();
        const std::string cur = f.app_id + " | " + f.title;
        if (cur != last) std::printf("focus: %s\n", cur.c_str()), std::fflush(stdout), last = cur;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return 0;
}
