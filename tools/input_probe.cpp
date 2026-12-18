// input_probe: a full-screen window that reports, for every pointer event it gets, which buttons the compositor says
// are held, as JSON lines (to see whether a button is stuck after a client dies mid-press).
#include <QApplication>
#include <QMouseEvent>
#include <QWidget>

#include <cstdio>

class Probe : public QWidget {
protected:
    void mouseMoveEvent(QMouseEvent* e) override { Report("move", e); }
    void mousePressEvent(QMouseEvent* e) override { Report("press", e); }
    void mouseReleaseEvent(QMouseEvent* e) override { Report("release", e); }
    void Report(const char* what, QMouseEvent* e) {
        std::printf("{\"event\":\"%s\",\"buttons\":%d}\n", what, static_cast<int>(e->buttons()));
        std::fflush(stdout);
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    Probe p;
    p.setMouseTracking(true);
    p.showFullScreen();
    return app.exec();
}
