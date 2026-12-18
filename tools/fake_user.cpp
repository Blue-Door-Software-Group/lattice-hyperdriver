// fake_user: a stand-in for the person at the computer, for override / kill tests. Creates a uinput mouse + keyboard
// that is not ours (the client treats it as physical input) and plays a script:
//   fake_user move N          N small relative mouse moves, 50 ms apart
//   fake_user esc2            Escape twice within 400 ms (the kill switch)
//   fake_user key NAME        press and release one key (evdev code number)
//   fake_user hold CODE SECS  hold one key down for SECS seconds (push-to-talk)
#include <fcntl.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

static void Emit(int fd, int type, int code, int value) {
    input_event e{};
    e.type = static_cast<uint16_t>(type);
    e.code = static_cast<uint16_t>(code);
    e.value = value;
    (void)!write(fd, &e, sizeof(e));
}
static void Sync(int fd) { Emit(fd, EV_SYN, SYN_REPORT, 0); }
static void Ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: fake_user move N | esc2 | key CODE | hold CODE SECS\n");
        return 2;
    }
    const int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        std::perror("/dev/uinput");
        return 1;
    }
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
    ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);
    for (int k = KEY_ESC; k <= KEY_COMPOSE; ++k) ioctl(fd, UI_SET_KEYBIT, k);  // incl. the push-to-talk keys
    ioctl(fd, UI_SET_EVBIT, EV_REL);
    ioctl(fd, UI_SET_RELBIT, REL_X);
    ioctl(fd, UI_SET_RELBIT, REL_Y);
    uinput_setup s{};
    s.id.bustype = BUS_USB;
    s.id.vendor = 0x046d;
    s.id.product = 0xc077;
    std::snprintf(s.name, UINPUT_MAX_NAME_SIZE, "Test USB mouse and keyboard");
    ioctl(fd, UI_DEV_SETUP, &s);
    ioctl(fd, UI_DEV_CREATE);
    Ms(800);  // the client's monitor rescans every 2 s; the compositor needs a moment too
    const std::string cmd = argv[1];
    if (cmd == "move") {
        const int n = argc > 2 ? std::atoi(argv[2]) : 10;
        for (int i = 0; i < n; ++i) {
            Emit(fd, EV_REL, REL_X, (i % 2) ? 3 : -3);
            Sync(fd);
            Ms(50);
        }
    } else if (cmd == "esc2") {
        for (int i = 0; i < 2; ++i) {
            Emit(fd, EV_KEY, KEY_ESC, 1), Sync(fd);
            Emit(fd, EV_KEY, KEY_ESC, 0), Sync(fd);
            Ms(150);
        }
    } else if (cmd == "key") {
        const int code = argc > 2 ? std::atoi(argv[2]) : KEY_A;
        Emit(fd, EV_KEY, code, 1), Sync(fd);
        Emit(fd, EV_KEY, code, 0), Sync(fd);
    } else if (cmd == "hold") {
        const int code = argc > 2 ? std::atoi(argv[2]) : KEY_RIGHTCTRL;
        const double secs = argc > 3 ? std::atof(argv[3]) : 1.0;
        Emit(fd, EV_KEY, code, 1), Sync(fd);
        Ms(static_cast<int>(secs * 1000));
        Emit(fd, EV_KEY, code, 0), Sync(fd);
    }
    Ms(200);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
}
