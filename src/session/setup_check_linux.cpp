#include "session/setup_check.h"

#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "capture/screen_source.h"

namespace hd {

namespace {

bool InGroup(const char* name) {
    const group* g = getgrnam(name);
    if (!g) return false;
    if (getegid() == g->gr_gid) return true;
    gid_t gs[256];
    const int n = getgroups(256, gs);
    for (int i = 0; i < n; ++i)
        if (gs[i] == g->gr_gid) return true;
    return false;
}

}  // namespace

std::vector<SetupItem> CheckSetup(bool check_capture) {
    std::vector<SetupItem> out;
    {  // input injection: /dev/uinput writable
        SetupItem it{"Input injection (/dev/uinput)"};
        const int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
        it.ok = fd >= 0;
        if (fd >= 0) close(fd);
        it.detail = it.ok ? "writable" : std::string("cannot open: ") + std::strerror(errno);
        if (!it.ok)
            it.fix = "one-time setup as root:\n"
                     "  echo 'KERNEL==\"uinput\", SUBSYSTEM==\"misc\", GROUP=\"input\", MODE=\"0660\", "
                     "OPTIONS+=\"static_node=uinput\"' | sudo tee /etc/udev/rules.d/60-hyperdriver-uinput.rules\n"
                     "  echo uinput | sudo tee /etc/modules-load.d/uinput.conf\n"
                     "  sudo modprobe uinput && sudo udevadm control --reload-rules && sudo udevadm trigger\n"
                     "and be in the input group (below)";
        out.push_back(it);
    }
    {  // override detection: the physical keyboards and pointers readable
        SetupItem it{"Taking control back (reading the keyboard and mouse)"};
        int readable = 0, total = 0;
        if (DIR* d = opendir("/dev/input")) {
            while (dirent* e = readdir(d)) {
                if (std::strncmp(e->d_name, "event", 5) != 0) continue;
                ++total;
                const std::string p = std::string("/dev/input/") + e->d_name;
                const int fd = open(p.c_str(), O_RDONLY | O_NONBLOCK);
                if (fd >= 0) ++readable, close(fd);
            }
            closedir(d);
        }
        it.ok = total > 0 && readable == total;
        it.detail = std::to_string(readable) + " of " + std::to_string(total) + " input devices readable" +
                    (InGroup("input") ? "" : "; not in the input group");
        if (!it.ok)
            it.fix = "sudo usermod -aG input $USER, then log out and in again (moving the mouse or typing must be "
                     "able to stop the agent, so this is required)";
        out.push_back(it);
    }
    if (check_capture) {  // a way to see the screen
        SetupItem it{"Screen capture"};
        const char* wl = std::getenv("WAYLAND_DISPLAY");
        if (!wl || !*wl) {
            it.detail = "no Wayland session (X11 capture is not supported yet)";
            it.fix = "log in to a Wayland session (Ubuntu: choose \"Ubuntu\", not \"Ubuntu on Xorg\", on the login screen)";
        } else {
            std::string used, err;
            auto s = capture::OpenScreenSource("wlr", "", "", &used, &err);
            if (s) {
                it.ok = true;
                it.detail = "the compositor shares the screen directly (" + s->OutputName() + " " +
                            std::to_string(s->Width()) + "x" + std::to_string(s->Height()) + ")";
            } else {
                // the portal asks the user, so only check that one is there
                const bool portal = std::filesystem::exists("/usr/share/dbus-1/services/org.freedesktop.portal.Desktop.service") ||
                                    std::filesystem::exists("/usr/libexec/xdg-desktop-portal") ||
                                    std::filesystem::exists("/usr/lib/xdg-desktop-portal");
                it.ok = portal;
                it.detail = portal ? "through the desktop portal (the desktop will ask which screen to share once)"
                                   : "no compositor capture and no desktop portal";
                if (!portal) it.fix = "install xdg-desktop-portal and your desktop's portal (GNOME: xdg-desktop-portal-gnome)";
            }
        }
        out.push_back(it);
    }
    {  // the microphone (optional: typing works without it)
        SetupItem it{"Microphone (PipeWire)"};
        it.required = false;
        const char* rt = std::getenv("XDG_RUNTIME_DIR");
        const bool pw = rt && std::filesystem::exists(std::string(rt) + "/pipewire-0");
        it.ok = pw;
        it.detail = pw ? "PipeWire is running" : "no PipeWire session";
        if (!pw) it.fix = "voice needs PipeWire (standard on Ubuntu 22.10 and later); typing works without it";
        out.push_back(it);
    }
    {  // the accessibility bus (optional): tells the agent which field its typing went into
        SetupItem it{"Accessibility bus (AT-SPI)"};
        it.required = false;
        it.ok = std::filesystem::exists("/usr/share/dbus-1/services/org.a11y.Bus.service");
        it.detail = it.ok ? "installed" : "not installed";
        if (!it.ok)
            it.fix = "sudo apt install at-spi2-core, then log out and in (lets the agent see which field it typed into)";
        out.push_back(it);
    }
    return out;
}

std::string FormatSetup(const std::vector<SetupItem>& items) {
    std::string s;
    for (const auto& it : items) {
        s += std::string(it.ok ? "[ok]      " : it.required ? "[MISSING] " : "[missing] ") + it.what + ": " + it.detail + "\n";
        if (!it.ok && !it.fix.empty()) s += "          fix: " + it.fix + "\n";
    }
    return s;
}

}  // namespace hd
