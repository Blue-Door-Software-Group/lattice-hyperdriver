// hd-tools (macOS test bundle, signed like the app, needs Accessibility): stand-ins for the gate tests of
// docs/mac-client.md milestone 3.
//   user move N | user click FX FY | user esc2 | user key NAME | user hold NAME SECS
//       the person at the computer: events WITHOUT the injected marker (the monitor must see them as the user)
//   click-at FX FY [N]   the agent: InputSink (marked), N clicks at fractions of the main display
//   click-grid N MS      the agent: one click at each point of an N x N grid (fractions 0.1 .. 0.9), MS apart
//   probe SECS FILE      a full-screen window that writes each click it receives ("fx fy" per line) to FILE
#include <ApplicationServices/ApplicationServices.h>
#include <Carbon/Carbon.h>

#include <QApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QTimer>
#include <QWidget>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <thread>

#include "input/input_sink.h"

namespace {

void Sleep(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

void Post(CGEventRef e) {  // no marker: this is "the user"
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

CGPoint Where(double fx, double fy) {
    const CGRect b = CGDisplayBounds(CGMainDisplayID());
    return CGPointMake(b.origin.x + fx * (b.size.width - 1), b.origin.y + fy * (b.size.height - 1));
}

int User(int argc, char** argv) {
    const std::string what = argc > 2 ? argv[2] : "";
    CGEventSourceRef src = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    static const std::map<std::string, CGKeyCode> keys = {
        {"escape", kVK_Escape}, {"a", kVK_ANSI_A}, {"rightctrl", kVK_RightControl}, {"rightalt", kVK_RightOption},
        {"f9", kVK_F9}, {"space", kVK_Space}};
    if (what == "move") {
        const int n = argc > 3 ? std::stoi(argv[3]) : 10;
        CGEventRef cur = CGEventCreate(nullptr);
        CGPoint p = CGEventGetLocation(cur);
        CFRelease(cur);
        for (int i = 0; i < n; ++i) {
            p.x += (i % 2 ? -12 : 12);
            Post(CGEventCreateMouseEvent(src, kCGEventMouseMoved, p, kCGMouseButtonLeft));
            Sleep(50);
        }
    } else if (what == "click" && argc > 4) {
        const CGPoint p = Where(std::stod(argv[3]), std::stod(argv[4]));
        Post(CGEventCreateMouseEvent(src, kCGEventMouseMoved, p, kCGMouseButtonLeft));
        Sleep(20);
        Post(CGEventCreateMouseEvent(src, kCGEventLeftMouseDown, p, kCGMouseButtonLeft));
        Sleep(20);
        Post(CGEventCreateMouseEvent(src, kCGEventLeftMouseUp, p, kCGMouseButtonLeft));
    } else if (what == "esc2") {
        for (int i = 0; i < 2; ++i) {
            Post(CGEventCreateKeyboardEvent(src, kVK_Escape, true));
            Post(CGEventCreateKeyboardEvent(src, kVK_Escape, false));
            Sleep(150);
        }
    } else if ((what == "key" || what == "hold") && argc > 3 && keys.count(argv[3])) {
        const CGKeyCode k = keys.at(argv[3]);
        const bool modifier = k == kVK_RightControl || k == kVK_RightOption;
        const CGEventFlags f = k == kVK_RightControl ? kCGEventFlagMaskControl : kCGEventFlagMaskAlternate;
        auto press = [&](bool down) {
            if (modifier) {  // modifiers arrive as flag changes
                CGEventRef e = CGEventCreate(src);
                CGEventSetType(e, kCGEventFlagsChanged);
                CGEventSetIntegerValueField(e, kCGKeyboardEventKeycode, k);
                CGEventSetFlags(e, down ? f : 0);
                Post(e);
            } else {
                Post(CGEventCreateKeyboardEvent(src, k, down));
            }
        };
        press(true);
        Sleep(what == "hold" && argc > 4 ? static_cast<int>(std::stod(argv[4]) * 1000) : 30);
        press(false);
    } else {
        std::fprintf(stderr, "user: move N | click FX FY | esc2 | key NAME | hold NAME SECS\n");
        return 2;
    }
    if (src) CFRelease(src);
    return 0;
}

int ClickAt(int argc, char** argv) {
    if (argc < 4) return 2;
    hd::input::InputSink s;
    std::string err;
    if (!s.Open(&err)) {
        std::fprintf(stderr, "click-at: %s\n", err.c_str());
        return 1;
    }
    const int n = argc > 4 ? std::stoi(argv[4]) : 1;
    s.Move(std::stod(argv[2]), std::stod(argv[3]));
    Sleep(30);
    s.Click(0, n);
    Sleep(50);
    return 0;
}

class Probe : public QWidget {
public:
    explicit Probe(const std::string& file) : out_(file) {}

protected:
    void mousePressEvent(QMouseEvent* e) override {
        const QPointF g = e->globalPosition();
        const QRect r = screen()->geometry();
        out_ << (g.x() - r.x()) / (r.width() - 1) << " " << (g.y() - r.y()) / (r.height() - 1) << "\n";
        out_.flush();
        last_ = e->position();
        update();
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), Qt::white);
        p.setPen(Qt::red);
        p.drawEllipse(last_, 10, 10);
    }

private:
    std::ofstream out_;
    QPointF last_{-50, -50};
};

int ClickGrid(int argc, char** argv) {
    const int n = argc > 2 ? std::stoi(argv[2]) : 5, ms = argc > 3 ? std::stoi(argv[3]) : 300;
    hd::input::InputSink s;
    std::string err;
    if (!s.Open(&err)) {
        std::fprintf(stderr, "click-grid: %s\n", err.c_str());
        return 1;
    }
    for (int r = 0; r < n; ++r)
        for (int c = 0; c < n; ++c) {
            const double fx = 0.1 + 0.8 * c / (n - 1), fy = 0.1 + 0.8 * r / (n - 1);
            s.Move(fx, fy);
            Sleep(30);
            s.Click(0, 1);
            std::printf("%.4f %.4f\n", fx, fy);
            std::fflush(stdout);
            Sleep(ms);
        }
    return 0;
}

int RunProbe(int argc, char** argv) {
    if (argc < 4) return 2;
    QApplication app(argc, argv);
    Probe w(argv[3]);
    w.setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    w.setGeometry(w.screen()->geometry());  // the whole screen, without a fullscreen Space of its own
    w.show();
    w.raise();
    w.activateWindow();
    QTimer::singleShot(static_cast<int>(std::stod(argv[2]) * 1000), &app, &QApplication::quit);
    return app.exec();
}

}  // namespace

int main(int argc, char** argv) {
    const std::string cmd = argc > 1 ? argv[1] : "";
    if (cmd == "user") return User(argc, argv);
    if (cmd == "click-at") return ClickAt(argc, argv);
    if (cmd == "click-grid") return ClickGrid(argc, argv);
    if (cmd == "probe") return RunProbe(argc, argv);
    std::fprintf(stderr, "hd-tools: user ... | click-at FX FY [N] | probe SECS FILE\n");
    return 2;
}
