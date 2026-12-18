// reaction_bench: the end-to-end reaction benchmark on the controlled computer (PRD §8). A full-screen window shows a
// red square at random times and places; latency = from the square being painted to the click arriving in this app
// (so it includes the compositor, capture, network, the model and input injection). Writes one line per trial.
//
//   reaction_bench [--trials 20] [--size 80] [--min-idle 1.5] [--max-idle 3.0]
#include <QApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QRandomGenerator>
#include <QTimer>
#include <QWidget>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

using Clock = std::chrono::steady_clock;

class Bench : public QWidget {
public:
    Bench(int trials, int size, double min_idle, double max_idle)
        : trials_(trials), size_(size), min_idle_(min_idle), max_idle_(max_idle) {
        setWindowTitle("Hyperdriver reaction bench");
        QTimer::singleShot(2000, this, [this]() { Schedule(); });
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.fillRect(rect(), QColor(40, 70, 110));
        p.setPen(QColor(220, 220, 220));
        p.drawText(20, 30, QString("trial %1 of %2").arg(done_ + 1).arg(trials_));
        if (shown_) {
            p.fillRect(square_, QColor(220, 30, 30));
            if (!painted_) {
                painted_ = true;
                shown_at_ = Clock::now();
            }
        }
    }
    void mousePressEvent(QMouseEvent* e) override {
        const auto now = Clock::now();
        if (!shown_) {
            ++false_clicks_;
            std::printf("{\"event\":\"click_without_square\",\"x\":%d,\"y\":%d}\n", static_cast<int>(e->position().x()),
                        static_cast<int>(e->position().y()));
            std::fflush(stdout);
            return;
        }
        const bool hit = square_.contains(e->position().toPoint());
        if (!hit) {
            ++off_;
            return;
        }
        const double ms = std::chrono::duration<double, std::milli>(now - shown_at_).count();
        lat_.push_back(ms);
        std::printf("{\"trial\":%d,\"latency_ms\":%.1f}\n", done_ + 1, ms);
        std::fflush(stdout);
        Next();
    }

private:
    void Schedule() {
        const double idle = min_idle_ + QRandomGenerator::global()->generateDouble() * (max_idle_ - min_idle_);
        QTimer::singleShot(static_cast<int>(idle * 1000), this, [this]() {
            const int x = QRandomGenerator::global()->bounded(40, std::max(41, width() - size_ - 40));
            const int y = QRandomGenerator::global()->bounded(60, std::max(61, height() - size_ - 60));
            square_ = QRect(x, y, size_, size_);
            shown_ = true;
            painted_ = false;
            update();
            const int trial = done_;
            QTimer::singleShot(5000, this, [this, trial]() {  // a miss after 5 s
                if (shown_ && done_ == trial) {
                    ++misses_;
                    std::printf("{\"trial\":%d,\"miss\":true}\n", done_ + 1);
                    std::fflush(stdout);
                    Next();
                }
            });
        });
    }
    void Next() {
        shown_ = false;
        update();
        if (++done_ >= trials_) {
            std::sort(lat_.begin(), lat_.end());
            auto pct = [&](double q) { return lat_.empty() ? 0.0 : lat_[std::min(lat_.size() - 1, static_cast<size_t>(q * (lat_.size() - 1) + 0.5))]; };
            std::printf("{\"summary\":true,\"hits\":%zu,\"misses\":%d,\"off_target\":%d,\"clicks_without_square\":%d,"
                        "\"p50_ms\":%.1f,\"p90_ms\":%.1f,\"max_ms\":%.1f}\n",
                        lat_.size(), misses_, off_, false_clicks_, pct(0.5), pct(0.9), pct(1.0));
            std::fflush(stdout);
            QTimer::singleShot(300, qApp, &QApplication::quit);
            return;
        }
        Schedule();
    }
    int trials_, size_;
    double min_idle_, max_idle_;
    int done_ = 0, misses_ = 0, off_ = 0, false_clicks_ = 0;
    bool shown_ = false, painted_ = false;
    QRect square_;
    Clock::time_point shown_at_;
    std::vector<double> lat_;
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    int trials = 20, size = 80;
    double min_idle = 1.5, max_idle = 3.0;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        if (a == "--trials") trials = std::atoi(argv[i + 1]);
        else if (a == "--size") size = std::atoi(argv[i + 1]);
        else if (a == "--min-idle") min_idle = std::atof(argv[i + 1]);
        else if (a == "--max-idle") max_idle = std::atof(argv[i + 1]);
    }
    Bench b(trials, size, min_idle, max_idle);
    b.showFullScreen();
    return app.exec();
}
