#include "input/evdev_monitor.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace hd::input {

EvdevMonitor::~EvdevMonitor() { Stop(); }

bool EvdevMonitor::Start(std::string* err) {
    DIR* d = opendir("/dev/input");
    if (!d) {
        *err = "cannot list /dev/input";
        return false;
    }
    closedir(d);
    th_ = std::thread([this]() { Loop(); });
    return true;
}

void EvdevMonitor::Stop() {
    stop_ = true;
    if (th_.joinable()) th_.join();
}

void EvdevMonitor::Loop() {
    std::map<std::string, int> open_fds;  // path -> fd
    auto rescan = [&]() {
        DIR* d = opendir("/dev/input");
        if (!d) return;
        while (dirent* e = readdir(d)) {
            if (std::strncmp(e->d_name, "event", 5) != 0) continue;
            const std::string path = std::string("/dev/input/") + e->d_name;
            if (open_fds.count(path)) continue;
            const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK);
            if (fd < 0) {
                open_fds[path] = -1;  // not readable: remember, do not retry every scan
                continue;
            }
            char name[256] = {};
            ioctl(fd, EVIOCGNAME(sizeof(name)), name);
            unsigned long ev = 0;
            ioctl(fd, EVIOCGBIT(0, sizeof(ev)), &ev);
            const bool keys_or_motion = (ev & (1UL << EV_KEY)) || (ev & (1UL << EV_REL)) || (ev & (1UL << EV_ABS));
            if (std::strncmp(name, "Hyperdriver", 11) == 0 || !keys_or_motion) {  // ours, or not an input device
                close(fd);
                open_fds[path] = -1;
                continue;
            }
            open_fds[path] = fd;
        }
        closedir(d);
    };
    auto last_scan = Clock::now() - std::chrono::seconds(10);
    Clock::time_point last_esc{};
    while (!stop_) {
        if (Clock::now() - last_scan > std::chrono::seconds(2)) {
            rescan();
            last_scan = Clock::now();
        }
        std::vector<pollfd> p;
        for (auto& [path, fd] : open_fds)
            if (fd >= 0) p.push_back({fd, POLLIN, 0});
        if (p.empty() || poll(p.data(), p.size(), 100) <= 0) continue;
        for (auto& q : p) {
            if (!(q.revents & POLLIN)) {
                if (q.revents & (POLLERR | POLLHUP)) {  // unplugged
                    for (auto& [path, fd] : open_fds)
                        if (fd == q.fd) close(fd), fd = -1;
                }
                continue;
            }
            input_event ev[64];
            const ssize_t n = read(q.fd, ev, sizeof(ev));
            for (ssize_t i = 0; i < n / static_cast<ssize_t>(sizeof(input_event)); ++i) {
                const auto& e = ev[i];
                if (e.type == EV_SYN || e.type == EV_MSC) continue;
                const auto now = Clock::now();
                last_ = now.time_since_epoch().count();
                if (on_input) on_input(now);
                if (e.type == EV_KEY && e.code == KEY_ESC && e.value == 1) {
                    if (now - last_esc < std::chrono::milliseconds(400) && on_kill) on_kill();
                    last_esc = now;
                }
            }
        }
    }
    for (auto& [path, fd] : open_fds)
        if (fd >= 0) close(fd);
}

}  // namespace hd::input
