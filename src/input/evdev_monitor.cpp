#include "input/evdev_monitor.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/inotify.h>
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
    // hot-plugged devices: rescan as soon as udev creates a node or sets its permissions
    const int ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ino >= 0) inotify_add_watch(ino, "/dev/input", IN_CREATE | IN_ATTRIB | IN_DELETE);
    auto last_scan = Clock::now() - std::chrono::seconds(10);
    Clock::time_point last_esc{};
    bool rescan_now = true;
    while (!stop_) {
        if (rescan_now || Clock::now() - last_scan > std::chrono::seconds(5)) {
            for (auto it = open_fds.begin(); it != open_fds.end();)  // forget unreadable entries: their mode may change
                it = it->second < 0 ? open_fds.erase(it) : std::next(it);
            rescan();
            last_scan = Clock::now();
            rescan_now = false;
        }
        std::vector<pollfd> p;
        if (ino >= 0) p.push_back({ino, POLLIN, 0});
        for (auto& [path, fd] : open_fds)
            if (fd >= 0) p.push_back({fd, POLLIN, 0});
        if (p.empty() || poll(p.data(), p.size(), 100) <= 0) continue;
        if (ino >= 0 && (p[0].revents & POLLIN)) {
            char buf[4096];
            while (read(ino, buf, sizeof(buf)) > 0) {
            }
            rescan_now = true;
        }
        for (auto& q : p) {
            if (q.fd == ino) continue;
            if (!(q.revents & POLLIN)) {
                if (q.revents & (POLLERR | POLLHUP)) {  // unplugged: forget it, so a re-plug is opened again
                    for (auto it = open_fds.begin(); it != open_fds.end(); ++it)
                        if (it->second == q.fd) {
                            close(it->second);
                            open_fds.erase(it);
                            break;
                        }
                }
                continue;
            }
            input_event ev[64];
            const ssize_t n = read(q.fd, ev, sizeof(ev));
            for (ssize_t i = 0; i < n / static_cast<ssize_t>(sizeof(input_event)); ++i) {
                const auto& e = ev[i];
                if (e.type == EV_SYN || e.type == EV_MSC) continue;
                if (e.type == EV_KEY && e.code == ptt_code_.load()) {  // push-to-talk: not an override
                    if (e.value != 2 && on_ptt) on_ptt(e.value == 1);
                    continue;
                }
                const auto now = Clock::now();
                last_ = now.time_since_epoch().count();
                Kind kind = Kind::kMotion;
                if (e.type == EV_KEY) {
                    // touchpad contact and tool reports are motion, not a press
                    const bool touch = e.code == BTN_TOUCH || (e.code >= BTN_TOOL_PEN && e.code <= BTN_TOOL_QUADTAP) ||
                                       e.code == BTN_TOOL_QUINTTAP;
                    if (e.value == 0) continue;  // release
                    kind = touch ? Kind::kMotion : (e.code >= BTN_MISC && e.code < KEY_OK ? Kind::kPointer : Kind::kKey);
                } else if (e.type == EV_REL && (e.code == REL_WHEEL || e.code == REL_HWHEEL || e.code == REL_WHEEL_HI_RES ||
                                                e.code == REL_HWHEEL_HI_RES)) {
                    kind = Kind::kPointer;
                }
                if (on_input) on_input(now, kind);
                if (e.type == EV_KEY && e.code == KEY_ESC && e.value == 1) {
                    if (now - last_esc < std::chrono::milliseconds(400) && on_kill) on_kill();
                    last_esc = now;
                }
            }
        }
    }
    for (auto& [path, fd] : open_fds)
        if (fd >= 0) close(fd);
    if (ino >= 0) close(ino);
}

int EvdevMonitor::KeyCode(const std::string& name) {
    static const std::pair<const char*, int> kKeys[] = {
        {"rightctrl", KEY_RIGHTCTRL}, {"rightalt", KEY_RIGHTALT}, {"f9", KEY_F9},       {"f10", KEY_F10},
        {"f11", KEY_F11},             {"f12", KEY_F12},           {"scrolllock", KEY_SCROLLLOCK},
        {"pause", KEY_PAUSE},         {"menu", KEY_COMPOSE}};
    for (const auto& [n, c] : kKeys)
        if (name == n) return c;
    return -1;
}

}  // namespace hd::input
