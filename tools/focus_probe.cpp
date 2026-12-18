// Prints the focused window (app id, title) whenever it changes, for N seconds (default 10).
// focus_probe --list: prints every open window once ("app_id<TAB>title" per line) and exits (task checks).
// focus_probe --close APP...: asks every window whose app id contains APP to close (task set-up), then exits.
// focus_probe --field [SECONDS]: prints what has the keyboard focus (input::FocusedField) whenever it changes.
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "capture/focus_watcher.h"
#include "input/focused_field.h"

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--field") {
        hd::input::FocusedField f;
        f.Start();
        const double secs = argc > 2 ? std::stod(argv[2]) : 10;
        std::string last = "\x01";
        const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(secs);
        while (std::chrono::steady_clock::now() < end) {
            const std::string d = f.Describe();
            if (d != last) std::printf("field: %s\n", d.empty() ? "(unknown)" : d.c_str()), std::fflush(stdout), last = d;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return 0;
    }
    const bool list = argc > 1 && std::string(argv[1]) == "--list";
    const double secs = argc > 1 && !list && std::string(argv[1]) != "--close" ? std::stod(argv[1]) : 10;
    hd::capture::FocusWatcher w;
    std::string err;
    if (!w.Start(&err)) {
        std::fprintf(stderr, "focus: %s\n", err.c_str());
        return 1;
    }
    if (argc > 2 && std::string(argv[1]) == "--close") {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        for (int i = 2; i < argc; ++i) w.CloseApp(argv[i]);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));  // the watcher thread sends the requests
        return 0;
    }
    if (list) {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));  // the compositor reports the windows
        for (const auto& x : w.Windows()) std::printf("%s\t%s\n", x.app_id.c_str(), x.title.c_str());
        return 0;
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
