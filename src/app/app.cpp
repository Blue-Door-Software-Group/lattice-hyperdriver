// hyperdriver: the desktop client (PRD R2). A docked panel (connection, instructions, Carry on / Stop / Watch only,
// narration, activity log) and a click-through overlay (agent state, narration and questions). On wlroots compositors
// (labwc, sway) and KDE both are layer-shell surfaces at known positions, so they are blanked out of the frames the
// agent sees (FR-C-26); elsewhere they are ordinary windows.
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImageReader>
#include <QJsonArray>
#include <QKeyEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QProcessEnvironment>
#include <QProcess>
#include <QScreen>
#include <QSocketNotifier>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>

#ifdef HD_LAYER_SHELL
#include <LayerShellQt/Window>
#endif

#ifdef __APPLE__
#include "app/mac_focus.h"
#endif
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <csignal>
#include <cstdio>
#include <memory>

#include "session/client_session.h"
#include "session/setup_check.h"

namespace {

bool LayerShell() {
#ifdef HD_LAYER_SHELL
    return QGuiApplication::platformName() == "wayland";
#else
    return false;
#endif
}

// ---- settings: ~/.config/lattice-hyperdriver/client.json ----
struct Settings {
    QString host = "127.0.0.1", pin, token, output;
    int port = 47800;
    // safety (D9): confirm-before-act categories, window deny list, limits
    QStringList confirm{"delete"}, deny_windows;  // Enter is how the agent browses: asking each time is too much
    double max_actions_per_s = 10;
    int max_type_chars = 400;
    // diagnostics recording (FR-C-70) and privacy masks (FR-C-25: "x y w h" in percent of the screen, ";"-separated)
    bool record = true;
    int retention_days = 7;
    // after the user takes control, hand it back once they have left mouse and keyboard alone this long (0: only Carry
    // on or a new instruction hands it back)
    double auto_resume_s = 2.0;
    QString ptt_key = "rightctrl";  // push-to-talk (FR-C-31: the default way to talk); "" = off
    bool auto_mic_level = true;     // adjust the system microphone volume between sentences
    bool advanced = false;          // show the advanced panel (connection, log, ...) besides the badge
    QJsonObject caption;            // the captions' style (CaptionStyle), as the agent last set it
    QString masks;
    std::vector<std::array<double, 4>> Masks() const {
        std::vector<std::array<double, 4>> out;
        for (const auto& part : masks.split(';', Qt::SkipEmptyParts)) {
            const auto v = part.simplified().split(' ', Qt::SkipEmptyParts);
            if (v.size() != 4) continue;
            std::array<double, 4> m{};
            bool ok = true;
            for (int i = 0; i < 4; ++i) m[i] = std::clamp(v[i].toDouble(&ok) / 100.0, 0.0, 1.0);
            if (ok) out.push_back(m);
        }
        return out;
    }
    hd::PolicyConfig Policy() const {
        hd::PolicyConfig p;
        for (const auto& c : confirm) p.confirm.insert(c.toStdString());
        for (const auto& d : deny_windows)
            if (!d.trimmed().isEmpty()) p.deny_windows.push_back(d.trimmed().toStdString());
        p.max_actions_per_s = max_actions_per_s;
        p.max_type_chars = static_cast<size_t>(max_type_chars);
        return p;
    }
    static QString Path() {
        return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/lattice-hyperdriver/client.json";
    }
    void Load() {
        QFile f(Path());
        if (!f.open(QIODevice::ReadOnly)) return;
        const auto o = QJsonDocument::fromJson(f.readAll()).object();
        host = o.value("host").toString(host);
        port = o.value("port").toInt(port);
        pin = o.value("pin").toString();
        token = o.value("token").toString();
        output = o.value("output").toString();
        if (o.contains("confirm")) {
            confirm.clear();
            for (const auto& v : o.value("confirm").toArray()) confirm << v.toString();
        }
        deny_windows.clear();
        for (const auto& v : o.value("deny_windows").toArray()) deny_windows << v.toString();
        max_actions_per_s = o.value("max_actions_per_s").toDouble(max_actions_per_s);
        max_type_chars = o.value("max_type_chars").toInt(max_type_chars);
        record = o.value("record").toBool(record);
        retention_days = o.value("retention_days").toInt(retention_days);
        auto_resume_s = o.value("auto_resume_s").toDouble(auto_resume_s);
        masks = o.value("privacy_masks").toString();
        ptt_key = o.value("ptt_key").toString(ptt_key);
        auto_mic_level = o.value("auto_mic_level").toBool(auto_mic_level);
        advanced = o.value("advanced_panel").toBool(advanced);
        caption = o.value("caption_style").toObject();
    }
    void Save() const {
        QDir().mkpath(QFileInfo(Path()).absolutePath());
        QFile f(Path());
        if (!f.open(QIODevice::WriteOnly)) return;
        f.write(QJsonDocument(QJsonObject{{"host", host},
                                          {"port", port},
                                          {"pin", pin},
                                          {"token", token},
                                          {"output", output},
                                          {"confirm", QJsonArray::fromStringList(confirm)},
                                          {"deny_windows", QJsonArray::fromStringList(deny_windows)},
                                          {"max_actions_per_s", max_actions_per_s},
                                          {"max_type_chars", max_type_chars},
                                          {"record", record},
                                          {"retention_days", retention_days},
                                          {"auto_resume_s", auto_resume_s},
                                          {"privacy_masks", masks},
                                          {"ptt_key", ptt_key},
                                          {"auto_mic_level", auto_mic_level},
                                          {"advanced_panel", advanced},
                                          {"caption_style", caption}})
                    .toJson());
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);  // the token is a secret
    }
};

// ---- the agent's captions ----
// How the captions look. White on black at the top by default; the user can ask the agent to change it (the
// style_captions action), and the change is kept.
struct CaptionStyle {
    QColor fg = QColor(255, 255, 255), bg = QColor(0x0b, 0x0d, 0x11);
    int size = 16;              // text pixels
    QString position = "top";   // top (under the badge) / center / bottom
    QJsonObject ToJson() const {
        return {{"text_color", fg.name()}, {"background", bg.name()}, {"size", size}, {"position", position}};
    }
    // style_captions params (also the saved form): "same", size 0, or anything not understood keeps a setting;
    // "default" restores it
    void Apply(const QJsonObject& o) {
        const CaptionStyle d;
        auto color = [](const QJsonValue& v, QColor* c, const QColor& def) {
            const QString s = v.toString().trimmed().toLower();
            if (s.isEmpty() || s == "same") return;
            if (s == "default") {
                *c = def;
                return;
            }
            const QColor n = QColor::fromString(s);  // SVG names (red, darkblue) and #rrggbb
            if (n.isValid()) *c = n;
        };
        color(o.value("text_color"), &fg, d.fg);
        color(o.value("background"), &bg, d.bg);
        const QJsonValue sz = o.value("size");
        const double n = sz.isString() ? sz.toString().toDouble() : sz.toDouble();
        if (n >= 1) size = std::clamp(static_cast<int>(n + 0.5), 10, 96);
        const QString pos = o.value("position").toString().trimmed().toLower();
        if (pos == "default") position = d.position;
        else if (pos == "top" || pos == "center" || pos == "bottom") position = pos;
    }
};

// ---- overlay: full screen, click-through (ADR 0001 D12 Overlay, in its fallback order) ----
// What the panel needs from an overlay: show the agent's words and marks, and say where it draws (to mask those
// regions out of the frames, FR-C-26). The agent's state is the badge's (below).
class OverlayIf {
public:
    virtual ~OverlayIf() = default;
    // the agent's words, streamed (done: the sentence is complete)
    virtual void SetSay(const QString& t, bool done) = 0;
    // a mark on the screen (fractions of the captured output): "point", where the agent's words point (FR-C-61),
    // shown with the words; "action", where it just acted, for a moment (FR-C-63)
    virtual void SetMark(double fx, double fy, const QString& kind) = 0;
    virtual void SetCaptionStyle(const CaptionStyle& s) = 0;
    virtual void SetCaptionTop(int y) = 0;  // pixels from the screen's top: where "top" captions start
    [[nodiscard]] virtual std::vector<std::array<double, 4>> Masks() const = 0;
};

class Overlay : public QWidget, public OverlayIf {
public:
    // x11: an override-redirect X window (an X11 session, or the GNOME helper under XWayland): above other windows
    // without a window manager's help, click-through through an empty input shape
    explicit Overlay(bool x11 = false) {
        if (x11) setWindowFlag(Qt::X11BypassWindowManagerHint, true);
        setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowTransparentForInput | Qt::Tool);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_MacAlwaysShowToolWindow);  // macOS hides tool windows of an app in the background
        anim_.setInterval(30);
        connect(&anim_, &QTimer::timeout, this, [this]() { Animate(); });
        hold_.setSingleShot(true);
        connect(&hold_, &QTimer::timeout, this, [this]() {
            fading_ = true;
            anim_.start();
        });
        mark_fade_.setSingleShot(true);
        connect(&mark_fade_, &QTimer::timeout, this, [this]() {
            if (mark_kind_ == "action") mark_kind_.clear(), update();
        });
    }
    void Place() {
        winId();
        if (LayerShell()) {
#ifdef HD_LAYER_SHELL
            auto* lw = LayerShellQt::Window::get(windowHandle());
            lw->setLayer(LayerShellQt::Window::LayerOverlay);
            lw->setAnchors(LayerShellQt::Window::Anchors(LayerShellQt::Window::AnchorTop | LayerShellQt::Window::AnchorBottom |
                                                         LayerShellQt::Window::AnchorLeft | LayerShellQt::Window::AnchorRight));
            lw->setExclusiveZone(-1);
            lw->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityNone);
            lw->setScope("hyperdriver-overlay");
#endif
        }
        windowHandle()->setFlag(Qt::WindowTransparentForInput, true);
        setGeometry(QGuiApplication::primaryScreen()->geometry());
        show();
#ifdef __APPLE__
        hd::mac::ConfigureOverlay(static_cast<unsigned long long>(winId()));
#endif
    }
    void SetSay(const QString& t, bool done) override {
        if (t.isEmpty() && !done) return;
        // a new sentence starts again from the dot; a longer one keeps what is already shown
        if (!t.startsWith(target_.left(shown_)) || fading_ || target_.isEmpty()) shown_ = 0;
        target_ = t;
        done_ = done;
        fading_ = false;
        alpha_ = 1;
        hold_.stop();
        held_ = false;
        anim_.start();
        update();
    }
    void SetMark(double fx, double fy, const QString& kind) override {
        if (kind == "action" && mark_kind_ == "point" && !target_.isEmpty()) return;  // the words' mark stays
        mark_ = QPointF(fx * width(), fy * height());
        mark_kind_ = kind;
        if (kind == "action") mark_fade_.start(700);
        update();
    }
    void SetCaptionStyle(const CaptionStyle& s) override {
        style_ = s;
        update();
    }
    void SetCaptionTop(int y) override {
        if (y == caption_top_) return;
        caption_top_ = y;
        update();
    }
    // the regions this overlay draws on (fractions of the screen), for masking: the caption at its full length,
    // so the mask does not grow with each character
    std::vector<std::array<double, 4>> Masks() const override {
        std::vector<std::array<double, 4>> m;
        const double W = width(), H = height();
        if (W <= 0 || H <= 0) return m;
        for (const QRect& r : {target_.isEmpty() ? QRect() : CaptionRect(target_), MarkRect()})
            if (!r.isEmpty()) m.push_back({r.x() / W, r.y() / H, r.width() / W, r.height() / H});
        return m;
    }

protected:
    // the caption's geometry for a text (the bubble grows as the text streams in)
    struct Layout {
        QRect bubble, text;
        QPointF dot;
        double dot_r = 0;
        QFont font;
    };
    Layout CaptionLayout(const QString& text) const {
        Layout l;
        const double k = style_.size / 16.0;
        l.font = font();
        l.font.setPixelSize(style_.size);
        l.font.setWeight(QFont::Medium);
        const QFontMetrics fm(l.font);
        const int padv = static_cast<int>(8 * k + 0.5), padh = static_cast<int>(18 * k + 0.5);
        const int dot = static_cast<int>(13 * k + 0.5), gap = static_cast<int>(6 * k + 0.5);
        const int max_w = std::min(static_cast<int>(480 * k), width() * 9 / 10);
        const int max_text = std::max(40, max_w - 2 * padh - gap - dot);
        QRect tr = text.isEmpty() ? QRect(0, 0, 0, fm.height())
                                  : fm.boundingRect(QRect(0, 0, max_text, 100000), Qt::TextWordWrap | Qt::AlignHCenter, text);
        tr.setHeight(std::max(tr.height(), fm.height()));
        const int bw = tr.width() + 2 * padh + (text.isEmpty() ? 0 : gap) + dot;
        const int bh = std::max(tr.height(), dot) + 2 * padv;
        int y = caption_top_;
        if (style_.position == "center") y = (height() - bh) / 2;
        else if (style_.position == "bottom") y = height() - bh - 90;
        l.bubble = QRect((width() - bw) / 2, y, bw, bh);
        l.text = QRect(l.bubble.x() + padh, l.bubble.y() + (bh - tr.height()) / 2, tr.width(), tr.height());
        l.dot_r = dot / 2.0;
        l.dot = QPointF(l.text.right() + 1 + (text.isEmpty() ? 0 : gap) + l.dot_r, l.bubble.center().y() + 0.5);
        return l;
    }
    QRect CaptionRect(const QString& text) const { return CaptionLayout(text).bubble.adjusted(-2, -2, 2, 6); }
    QRect MarkRect() const {
        if (mark_kind_.isEmpty()) return {};
        return QRect(static_cast<int>(mark_.x()) - 34, static_cast<int>(mark_.y()) - 34, 68, 68);
    }
    void Animate() {
        bool more = false;
        if (shown_ < target_.size()) {  // stream out of the dot; catch up quickly when the words arrive fast
            shown_ = std::min<int>(target_.size(), shown_ + std::max<int>(1, (target_.size() - shown_) / 5));
            more = true;
        }
        const bool streaming = !done_ || shown_ < target_.size();
        if (streaming) {
            dot_ = 1;
        } else if (dot_ > 0) {
            dot_ = std::max(0.0, dot_ - 30.0 / 400);
            more = true;
        }
        if (!streaming && !held_ && !fading_) {  // the whole sentence is out: keep it a while, longer for a question
            held_ = true;
            const bool question = target_.trimmed().endsWith('?');
            hold_.start(question ? 30000 : std::clamp(2500 + 60 * static_cast<int>(target_.size()), 4000, 12000));
        }
        if (fading_) {
            alpha_ -= 30.0 / 300;
            if (alpha_ <= 0) {
                alpha_ = 0;
                fading_ = false;
                target_.clear();
                shown_ = 0;
                if (mark_kind_ == "point") mark_kind_.clear();
            } else {
                more = true;
            }
        }
        if (!more) anim_.stop();
        update();
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (!target_.isEmpty()) {
            const QString text = target_.left(shown_);
            const Layout l = CaptionLayout(text);
            p.setOpacity(alpha_);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 0, 0, 60));  // a soft shadow
            const double r = std::min(18.0 * style_.size / 16, l.bubble.height() / 2.0);
            p.drawRoundedRect(QRectF(l.bubble).translated(0, 3).adjusted(-1, 0, 1, 2), r, r);
            p.setBrush(style_.bg);
            p.drawRoundedRect(l.bubble, r, r);
            p.setPen(style_.fg);
            p.setFont(l.font);
            p.drawText(l.text, Qt::TextWordWrap | Qt::AlignHCenter | Qt::AlignVCenter, text);
            if (dot_ > 0) {
                p.setOpacity(alpha_ * dot_);
                p.setPen(Qt::NoPen);
                p.setBrush(style_.fg);
                p.drawEllipse(l.dot, l.dot_r, l.dot_r);
            }
            p.setOpacity(1);
        }
        if (!mark_kind_.isEmpty()) {  // a ring at the mark
            const bool point = mark_kind_ == "point";
            const QColor c = point ? QColor(0xff, 0xb5, 0x47) : QColor(90, 160, 255);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(c, 3));
            p.drawEllipse(mark_, 26, 26);
            p.setPen(QPen(QColor(20, 24, 32, 200), 1.5));
            p.drawEllipse(mark_, 29, 29);
        }
    }

private:
    CaptionStyle style_;
    int caption_top_ = 120;
    QString target_;   // the sentence so far
    int shown_ = 0;    // characters of it on screen
    bool done_ = false, held_ = false, fading_ = false;
    double alpha_ = 1, dot_ = 1;
    QTimer anim_, hold_, mark_fade_;
    QPointF mark_;
    QString mark_kind_;
};

// GNOME Wayland has no layer-shell: the overlay runs as a helper process (this binary, --overlay-helper) on Qt's
// xcb backend under XWayland, since one Qt process cannot use two display backends. JSON lines both ways:
// to the helper {"say", "done"} / {"mark", "kind"} / {"style"} / {"caption_top"}; from it {"masks": [[x, y, w, h], ...]}.
class OverlayHelper : public QObject, public OverlayIf {
public:
    bool Start(QString* err) {
        p_.setProgram(QCoreApplication::applicationFilePath());
        p_.setArguments({"--overlay-helper"});
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("QT_QPA_PLATFORM", "xcb");
        p_.setProcessEnvironment(env);
        p_.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        connect(&p_, &QProcess::readyReadStandardOutput, this, [this]() {
            while (p_.canReadLine()) {
                const auto o = QJsonDocument::fromJson(p_.readLine()).object();
                if (!o.contains("masks")) continue;
                std::vector<std::array<double, 4>> m;
                for (const auto& r : o.value("masks").toArray()) {
                    const auto a = r.toArray();
                    if (a.size() == 4) m.push_back({a[0].toDouble(), a[1].toDouble(), a[2].toDouble(), a[3].toDouble()});
                }
                masks_ = m;
            }
        });
        p_.start();
        if (!p_.waitForStarted(3000)) {
            *err = p_.errorString();
            return false;
        }
        return true;
    }
    ~OverlayHelper() override {
        if (p_.state() != QProcess::NotRunning) {
            p_.closeWriteChannel();  // the helper quits at the end of its input
            if (!p_.waitForFinished(1000)) p_.kill();
        }
    }
    void SetSay(const QString& t, bool done) override { Write(QJsonObject{{"say", t}, {"done", done}}); }
    void SetMark(double fx, double fy, const QString& kind) override {
        Write(QJsonObject{{"mark", QJsonArray{fx, fy}}, {"kind", kind}});
    }
    void SetCaptionStyle(const CaptionStyle& s) override { Write(QJsonObject{{"style", s.ToJson()}}); }
    void SetCaptionTop(int y) override { Write(QJsonObject{{"caption_top", y}}); }
    std::vector<std::array<double, 4>> Masks() const override { return masks_; }

private:
    void Write(const QJsonObject& o) {
        if (p_.state() == QProcess::Running) p_.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n");
    }
    QProcess p_;
    std::vector<std::array<double, 4>> masks_;
};

// No overlay at all: the panel shows the words (the last resort in the ADR's order).
class NoOverlay : public OverlayIf {
public:
    void SetSay(const QString&, bool) override {}
    void SetMark(double, double, const QString&) override {}
    void SetCaptionStyle(const CaptionStyle&) override {}
    void SetCaptionTop(int) override {}
    std::vector<std::array<double, 4>> Masks() const override { return {}; }
};

// --overlay-helper: the overlay alone, driven by JSON lines on stdin; reports where it draws on stdout
int RunOverlayHelper(QApplication& app) {
    Overlay ov(/*x11=*/true);
    ov.Place();
    QSocketNotifier in(0, QSocketNotifier::Read);
    QByteArray buf;
    QObject::connect(&in, &QSocketNotifier::activated, &app, [&]() {
        char chunk[4096];
        const ssize_t n = read(0, chunk, sizeof(chunk));
        if (n <= 0) {  // the app went away
            QCoreApplication::quit();
            return;
        }
        buf.append(chunk, static_cast<int>(n));
        int nl;
        while ((nl = buf.indexOf('\n')) >= 0) {
            const auto o = QJsonDocument::fromJson(buf.left(nl)).object();
            buf.remove(0, nl + 1);
            if (o.contains("say")) ov.SetSay(o.value("say").toString(), o.value("done").toBool());
            if (o.contains("mark")) {
                const auto m = o.value("mark").toArray();
                if (m.size() == 2) ov.SetMark(m[0].toDouble(), m[1].toDouble(), o.value("kind").toString());
            }
            if (o.contains("style")) {
                CaptionStyle s;
                s.Apply(o.value("style").toObject());
                ov.SetCaptionStyle(s);
            }
            if (o.contains("caption_top")) ov.SetCaptionTop(o.value("caption_top").toInt());
        }
    });
    QString last;
    QTimer t;
    QObject::connect(&t, &QTimer::timeout, &app, [&]() {  // where we draw, whenever it changes
        QJsonArray a;
        for (const auto& m : ov.Masks()) a.append(QJsonArray{m[0], m[1], m[2], m[3]});
        const QString line = QJsonDocument(QJsonObject{{"masks", a}}).toJson(QJsonDocument::Compact);
        if (line != last) {
            last = line;
            std::printf("%s\n", line.toUtf8().constData());
            std::fflush(stdout);
        }
    });
    t.start(100);
    return app.exec();
}

// A top-level window of ours at a known place on the primary screen. Layer surfaces cannot learn where the
// compositor put them, so each one places itself and remembers where (screen pixels, from the top left).
QRect ScreenRect(QWidget* w, const QRect& placed) {
    if (!w || !w->isVisible()) return {};
    if (LayerShell()) return placed;
    const QRect g = w->frameGeometry();
    return g.translated(-QGuiApplication::primaryScreen()->geometry().topLeft());
}
std::array<double, 4> Frac(const QRect& r) {
    const QRect s = QGuiApplication::primaryScreen()->geometry();
    return {static_cast<double>(r.x()) / s.width(), static_cast<double>(r.y()) / s.height(),
            static_cast<double>(r.width()) / s.width(), static_cast<double>(r.height()) / s.height()};
}

// ---- the badge: the compact UI (top centre) ----
// A dark disc with the rocket, ringed in the agent's state colour, and under it the status pill: "Listening" /
// "Working" with a stop button, or a Talk button. The disc opens the menu (type an instruction, settings, the
// advanced panel). It never takes the keyboard.
class Badge : public QWidget {
public:
    enum class Mode { Off, Connecting, Idle, Listening, Working, Paused };
    std::function<void()> on_pill;
    std::function<void(QPoint at)> on_menu;  // at: where the menu opens (global)
    std::function<void(bool over)> on_hover;

    static constexpr int kW = 240, kH = 112, kTop = 6;
    static constexpr int kCy = 42, kRing = 32, kHalo = 38;  // disc centre and radii
    static constexpr int kPillTop = kCy + kRing - 4, kPillH = 32;

    Badge() {
        setWindowTitle("Hyperdriver");
        setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool | Qt::WindowDoesNotAcceptFocus);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_MacAlwaysShowToolWindow);
        setFocusPolicy(Qt::NoFocus);
        setMouseTracking(true);
        resize(kW, kH);
        // the rocket (Lucide's, ISC licence), through Qt's SVG image plugin when present
        static const char kRocket[] =
            "<svg xmlns='http://www.w3.org/2000/svg' width='24' height='24' viewBox='0 0 24 24' fill='none' "
            "stroke='#fff' stroke-width='1.8' stroke-linecap='round' stroke-linejoin='round'>"
            "<path d='M4.5 16.5c-1.5 1.26-2 5-2 5s3.74-.5 5-2c.71-.84.7-2.13-.09-2.91a2.18 2.18 0 0 0-2.91-.09z'/>"
            "<path d='M12 15l-3-3a22 22 0 0 1 2-3.95A12.88 12.88 0 0 1 22 2c0 2.72-.78 7.5-6 11a22.35 22.35 0 0 1-4 2z'/>"
            "<path d='M9 12H4s.55-3.03 2-4c1.62-1.08 5 0 5 0'/><path d='M12 15v5s3.03-.55 4-2c1.08-1.62 0-5 0-5'/></svg>";
        QByteArray data(kRocket);
        QBuffer buf(&data);
        QImageReader r(&buf, "svg");
        const qreal dpr = QGuiApplication::primaryScreen() ? QGuiApplication::primaryScreen()->devicePixelRatio() : 1;
        r.setScaledSize(QSize(static_cast<int>(28 * dpr), static_cast<int>(28 * dpr)));
        rocket_ = r.read();
        rocket_.setDevicePixelRatio(dpr);
    }
    void Place() {
        winId();
        const QRect s = QGuiApplication::primaryScreen()->geometry();
        placed_ = QRect((s.width() - kW) / 2, kTop, kW, kH);
        if (LayerShell()) {
#ifdef HD_LAYER_SHELL
            auto* lw = LayerShellQt::Window::get(windowHandle());
            lw->setLayer(LayerShellQt::Window::LayerOverlay);
            lw->setAnchors(LayerShellQt::Window::Anchors(LayerShellQt::Window::AnchorTop));
            lw->setMargins(QMargins(0, kTop, 0, 0));
            lw->setExclusiveZone(-1);  // over any top bar, at a place we know (for masks)
            lw->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityNone);
            lw->setScope("hyperdriver-badge");
#endif
        } else {
            const QRect a = QGuiApplication::primaryScreen()->availableGeometry();
            move(a.x() + (a.width() - kW) / 2, a.y() + kTop);
            placed_ = QRect(a.x() + (a.width() - kW) / 2 - s.x(), a.y() + kTop - s.y(), kW, kH);
        }
        show();
#ifdef __APPLE__
        hd::mac::ConfigureControl(static_cast<unsigned long long>(winId()));
#endif
    }
    void SetMode(Mode m) {
        if (m == mode_) return;
        mode_ = m;
        update();
    }
    [[nodiscard]] Mode GetMode() const { return mode_; }
    // on the screen (pixels): all of it, and where the pill ends (captions and cards go below)
    [[nodiscard]] QRect Rect() const { return ScreenRect(const_cast<Badge*>(this), placed_); }
    [[nodiscard]] int PillBottom() const { return Rect().y() + kPillTop + kPillH; }
    // the parts that take clicks (for the agent's guard): the disc and the pill
    [[nodiscard]] QRect HitRect() const {
        const QRect r = Rect();
        if (r.isEmpty()) return r;
        const QRect p = PillRect();
        const int x0 = std::min(p.left(), kW / 2 - kHalo), x1 = std::max(p.right(), kW / 2 + kHalo);
        return QRect(r.x() + x0, r.y() + kCy - kHalo, x1 - x0 + 1, kPillTop + kPillH - (kCy - kHalo));
    }

protected:
    QString Label() const {
        switch (mode_) {
            case Mode::Connecting: return "Connecting…";
            case Mode::Listening: return "Listening";
            case Mode::Working: return "Working";
            case Mode::Paused: return "Paused";
            default: return "Talk";
        }
    }
    bool Talk() const { return mode_ == Mode::Off || mode_ == Mode::Idle; }
    QFont PillFont() const {
        QFont f = font();
        f.setPixelSize(14);
        f.setWeight(QFont::Medium);
        return f;
    }
    QRect PillRect() const {
        const int tw = QFontMetrics(PillFont()).horizontalAdvance(Label());
        int w;
        if (Talk()) w = 12 + 14 + 8 + tw + 12;
        else if (mode_ == Mode::Connecting) w = 14 + tw + 14;
        else w = 12 + tw + 8 + 24 + 6;
        return QRect((kW - w) / 2, kPillTop, w, kPillH);
    }
    QColor Ring() const {
        switch (mode_) {
            case Mode::Listening: return QColor(0x2f, 0xe0, 0xa0);
            case Mode::Working: return QColor(0xff, 0xb5, 0x47);
            case Mode::Paused: return QColor(0x78, 0xa0, 0xff);
            default: return QColor(0x5b, 0x65, 0x73);
        }
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QPointF c(kW / 2.0, kCy);
        // the pill first: it sits behind the disc, its top tucked under the ring
        const QRect pill = PillRect();
        p.setPen(Qt::NoPen);
        for (int i = 3; i >= 1; --i) {  // a soft shadow
            p.setBrush(QColor(0, 0, 0, 22));
            p.drawRoundedRect(QRectF(pill).adjusted(-i, -i + 3, i, i + 3), 16 + i, 16 + i);
        }
        p.setBrush(QColor(244, 246, 249));
        p.drawRoundedRect(pill, 16, 16);
        const QColor ink(0x14, 0x18, 0x1f);
        p.setFont(PillFont());
        const QFontMetrics fm(PillFont());
        if (Talk()) {  // a microphone, then "Talk"
            const double ix = pill.x() + 12, iy = pill.center().y() - 7 + 0.5, k = 14.0 / 24;
            p.setPen(QPen(ink, 2.4 * k, Qt::SolidLine, Qt::RoundCap));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(ix + 9 * k, iy + 3 * k, 6 * k, 12 * k), 3 * k, 3 * k);
            p.drawArc(QRectF(ix + 5 * k, iy + 4 * k, 14 * k, 14 * k), 180 * 16, 180 * 16);
            p.drawLine(QPointF(ix + 12 * k, iy + 18 * k), QPointF(ix + 12 * k, iy + 21 * k));
            p.setPen(ink);
            p.drawText(QRect(pill.x() + 12 + 14 + 8, pill.y(), fm.horizontalAdvance(Label()) + 2, pill.height()),
                       Qt::AlignVCenter | Qt::AlignLeft, Label());
        } else if (mode_ == Mode::Connecting) {
            p.setPen(ink);
            p.drawText(pill, Qt::AlignCenter, Label());
        } else {  // the label, then a dark round button: stop (a square) or carry on (a triangle)
            p.setPen(ink);
            p.drawText(QRect(pill.x() + 12, pill.y(), fm.horizontalAdvance(Label()) + 2, pill.height()),
                       Qt::AlignVCenter | Qt::AlignLeft, Label());
            const QPointF b(pill.right() - 6 - 12 + 1, pill.center().y() + 0.5);
            p.setPen(Qt::NoPen);
            p.setBrush(ink);
            p.drawEllipse(b, 12, 12);
            p.setBrush(Qt::white);
            if (mode_ == Mode::Paused) {
                QPainterPath tri;
                tri.moveTo(b + QPointF(-3, -5));
                tri.lineTo(b + QPointF(5, 0));
                tri.lineTo(b + QPointF(-3, 5));
                tri.closeSubpath();
                p.drawPath(tri);
            } else {
                p.drawRoundedRect(QRectF(b.x() - 4.5, b.y() - 4.5, 9, 9), 2, 2);
            }
        }
        // the disc: halo, ring, dark face, rocket
        const QColor ring = Ring();
        p.setPen(Qt::NoPen);
        if (mode_ == Mode::Listening || mode_ == Mode::Working || mode_ == Mode::Paused) {
            p.setBrush(QColor(ring.red(), ring.green(), ring.blue(), 64));
            p.drawEllipse(c, kHalo, kHalo);
        }
        p.setBrush(ring);
        p.drawEllipse(c, kRing, kRing);
        p.setBrush(QColor(0x11, 0x16, 0x1d));
        p.drawEllipse(c, kRing - 3, kRing - 3);
        if (!rocket_.isNull()) {
            p.drawImage(QPointF(c.x() - 14, c.y() - 14), rocket_);
        } else {  // no SVG plugin: a plain rocket
            QPainterPath r;
            r.moveTo(c + QPointF(9, -9));
            r.cubicTo(c + QPointF(9, -2), c + QPointF(4, 3), c + QPointF(-1, 6));
            r.lineTo(c + QPointF(-6, 1));
            r.cubicTo(c + QPointF(-3, -4), c + QPointF(2, -9), c + QPointF(9, -9));
            p.setPen(QPen(Qt::white, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(r);
            p.drawLine(c + QPointF(-5, 5), c + QPointF(-9, 9));
        }
    }
    int Hit(const QPoint& pt) const {  // 1 the pill, 2 the disc, 0 neither
        if (PillRect().contains(pt)) return 1;
        const QPointF d = QPointF(pt) - QPointF(kW / 2.0, kCy);
        return d.x() * d.x() + d.y() * d.y() <= kRing * kRing ? 2 : 0;
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        const int h = Hit(e->position().toPoint());
        setCursor(h == 2 || (h == 1 && mode_ != Mode::Connecting) ? Qt::PointingHandCursor : Qt::ArrowCursor);
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton && e->button() != Qt::RightButton) return;
        const int h = Hit(e->position().toPoint());
        if (h == 1 && e->button() == Qt::LeftButton && on_pill) on_pill();
        else if ((h == 2 || e->button() == Qt::RightButton) && on_menu)
            on_menu(mapToGlobal(QPoint(kW / 2 - 30, kCy + kRing + 2)));
    }
    void enterEvent(QEnterEvent* e) override {
        if (on_hover) on_hover(true);
        QWidget::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        if (on_hover) on_hover(false);
        QWidget::leaveEvent(e);
    }

private:
    Mode mode_ = Mode::Off;
    QRect placed_;
    QImage rocket_;
};

// ---- cards under the badge: typing an instruction, or a question before an action ----
class Card : public QWidget {
public:
    std::function<void(bool over)> on_hover;
    // keyboard: the card takes the keyboard while shown (typing an instruction); otherwise it never does
    Card(const char* scope, bool keyboard) : scope_(scope), keyboard_(keyboard) {
        setWindowTitle("Hyperdriver");
        setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool |
                       (keyboard ? Qt::WindowFlags() : Qt::WindowDoesNotAcceptFocus));
        if (!keyboard) setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_MacAlwaysShowToolWindow);
        setAttribute(Qt::WA_TranslucentBackground);
        auto* outer = new QVBoxLayout(this);
        outer->setContentsMargins(6, 4, 6, 10);  // room for the shadow
        box_ = new QFrame();
        box_->setObjectName("card");
        box_->setStyleSheet("#card { background: rgb(244,246,249); border-radius: 14px; }"
                            "QLabel { color: #14181f; }"
                            "QLineEdit { border: none; background: transparent; font-size: 15px; color: #14181f; }"
                            "QPushButton { border: none; border-radius: 13px; padding: 5px 14px; font-weight: 500; "
                            "background: #dde2e9; color: #14181f; }"
                            "QPushButton#primary { background: #14181f; color: white; }");
        auto* shadow = new QGraphicsDropShadowEffect(box_);
        shadow->setBlurRadius(14);
        shadow->setOffset(0, 3);
        shadow->setColor(QColor(0, 0, 0, 70));
        box_->setGraphicsEffect(shadow);
        outer->addWidget(box_);
        body_ = new QVBoxLayout(box_);
        body_->setContentsMargins(16, 10, 16, 10);
    }
    QVBoxLayout* Body() { return body_; }
    // show centred at y (screen pixels from the top)
    void ShowAt(int y) {
        const bool keyboard = keyboard_;
        winId();
        setFixedWidth(kW);
        adjustSize();
        const QRect s = QGuiApplication::primaryScreen()->geometry();
        placed_ = QRect((s.width() - width()) / 2, y, width(), height());
        if (LayerShell()) {
#ifdef HD_LAYER_SHELL
            auto* lw = LayerShellQt::Window::get(windowHandle());
            lw->setLayer(LayerShellQt::Window::LayerOverlay);
            lw->setAnchors(LayerShellQt::Window::Anchors(LayerShellQt::Window::AnchorTop));
            lw->setMargins(QMargins(0, y, 0, 0));
            lw->setExclusiveZone(-1);
            lw->setKeyboardInteractivity(keyboard ? LayerShellQt::Window::KeyboardInteractivityExclusive
                                                  : LayerShellQt::Window::KeyboardInteractivityNone);
            lw->setScope(scope_);
#endif
        } else {
            move(s.x() + placed_.x(), s.y() + y);
        }
        show();
        raise();
#ifdef __APPLE__
        hd::mac::ConfigureControl(static_cast<unsigned long long>(winId()));
#endif
        if (keyboard) activateWindow();
    }
    [[nodiscard]] QRect Rect() const { return ScreenRect(const_cast<Card*>(this), placed_); }
    static constexpr int kW = 440;

protected:
    void enterEvent(QEnterEvent* e) override {
        if (on_hover) on_hover(true);
        QWidget::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        if (on_hover) on_hover(false);
        QWidget::leaveEvent(e);
    }

private:
    const char* scope_;
    bool keyboard_;
    QFrame* box_;
    QVBoxLayout* body_;
    QRect placed_;
};

QString PttLabel(const QString& k) {
    if (k == "rightctrl") return "Right Ctrl";
    if (k == "rightalt") return "Right Alt";
    if (k == "scrolllock") return "Scroll Lock";
    return k.toUpper();
}

// ---- settings dialog ----
class SettingsDialog : public QDialog {
public:
    explicit SettingsDialog(Settings* s, QWidget* parent) : QDialog(parent), s_(s) {
        setWindowTitle("Hyperdriver backend");
        auto* f = new QFormLayout(this);
        host_ = new QLineEdit(s->host);
        port_ = new QSpinBox();
        port_->setRange(1, 65535);
        port_->setValue(s->port);
        pin_ = new QLineEdit(s->pin);
        token_ = new QLineEdit(s->token);
        token_->setEchoMode(QLineEdit::Password);
        output_ = new QLineEdit(s->output);
        output_->setPlaceholderText("first output");
        f->addRow("Host", host_);
        f->addRow("Port (UDP)", port_);
        f->addRow("Certificate SHA-256", pin_);
        f->addRow("Token", token_);
        f->addRow("Screen (output)", output_);
        auto* sep = new QLabel("<b>Safety</b>");
        f->addRow(sep);
        struct Cat {
            const char* key;
            const char* label;
        };
        static const Cat kCats[] = {{"type", "Typing anything"},
                                    {"send", "Sending (Enter)"},
                                    {"delete", "Deleting (Delete key)"},
                                    {"shortcut", "Keyboard shortcuts"},
                                    {"all", "Every action"}};
        auto* cats = new QVBoxLayout();
        for (const auto& c : kCats) {
            auto* cb = new QCheckBox(c.label);
            cb->setChecked(s->confirm.contains(c.key));
            cb->setProperty("key", c.key);
            cats->addWidget(cb);
            cats_.push_back(cb);
        }
        f->addRow("Ask me before", cats);
        deny_ = new QLineEdit(s->deny_windows.join(", "));
        deny_->setPlaceholderText("e.g. keepassxc, bank");
        deny_->setToolTip("The agent may not act while a window whose app or title contains one of these has focus");
        f->addRow("Never act in windows", deny_);
        rate_ = new QDoubleSpinBox();
        rate_->setRange(1, 50);
        rate_->setValue(s->max_actions_per_s);
        f->addRow("Max actions per second", rate_);
        chars_ = new QSpinBox();
        chars_->setRange(1, 10000);
        chars_->setValue(s->max_type_chars);
        f->addRow("Max characters per typing", chars_);
        resume_ = new QDoubleSpinBox();
        resume_->setRange(0, 30);
        resume_->setSingleStep(0.5);
        resume_->setDecimals(1);
        resume_->setSuffix(" s idle");
        resume_->setSpecialValueText("only on Carry on");
        resume_->setValue(s->auto_resume_s);
        resume_->setToolTip("When you use the mouse or keyboard the agent pauses. It carries on by itself once you have "
                            "left them alone this long.");
        f->addRow("Hand control back after", resume_);
        f->addRow(new QLabel("<b>Voice</b>"));
        ptt_ = new QComboBox();
        static const std::pair<const char*, const char*> kPtt[] = {{"rightctrl", "Hold Right Ctrl"},
                                                                    {"rightalt", "Hold Right Alt"},
                                                                    {"f9", "Hold F9"},
                                                                    {"scrolllock", "Hold Scroll Lock"},
                                                                    {"pause", "Hold Pause"},
                                                                    {"", "Off (Mic button only)"}};
        for (const auto& [k, label] : kPtt) ptt_->addItem(label, QString(k));
        ptt_->setCurrentIndex(std::max(0, ptt_->findData(s->ptt_key)));
        ptt_->setToolTip("Push to talk: speak while holding the key. The Mic button keeps listening until you turn it off.");
        f->addRow("Push to talk", ptt_);
        mic_level_ = new QCheckBox("Adjust the microphone level automatically");
        mic_level_->setChecked(s->auto_mic_level);
        mic_level_->setToolTip("Between sentences, turns the system's microphone volume down when your voice clipped "
                               "and up when it was too quiet.");
        f->addRow(mic_level_);
        f->addRow(new QLabel("<b>Privacy</b>"));
        masks_ = new QLineEdit(s->masks);
        masks_->setPlaceholderText("e.g. 0 0 30 100; 70 0 30 10");
        masks_->setToolTip("Screen regions blacked out before frames leave this computer or are recorded: x y width "
                           "height in percent of the screen, several separated by ';'");
        f->addRow("Privacy masks (%)", masks_);
        record_ = new QCheckBox("Record sessions on this computer (frames and actions, for diagnostics)");
        record_->setChecked(s->record);
        f->addRow(record_);
        keep_ = new QSpinBox();
        keep_->setRange(0, 365);
        keep_->setValue(s->retention_days);
        keep_->setSpecialValueText("forever");
        keep_->setSuffix(" days");
        f->addRow("Keep recordings", keep_);
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        f->addRow(bb);
        connect(bb, &QDialogButtonBox::accepted, this, [this]() {
            s_->host = host_->text().trimmed();
            s_->port = port_->value();
            s_->pin = pin_->text().trimmed();
            s_->token = token_->text().trimmed();
            s_->output = output_->text().trimmed();
            s_->confirm.clear();
            for (auto* cb : cats_)
                if (cb->isChecked()) s_->confirm << cb->property("key").toString();
            s_->deny_windows.clear();
            for (const auto& d : deny_->text().split(',', Qt::SkipEmptyParts))
                if (!d.trimmed().isEmpty()) s_->deny_windows << d.trimmed();
            s_->max_actions_per_s = rate_->value();
            s_->max_type_chars = chars_->value();
            s_->auto_resume_s = resume_->value();
            s_->masks = masks_->text().trimmed();
            s_->ptt_key = ptt_->currentData().toString();
            s_->auto_mic_level = mic_level_->isChecked();
            s_->record = record_->isChecked();
            s_->retention_days = keep_->value();
            s_->Save();
            accept();
        });
        connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    }

private:
    Settings* s_;
    QLineEdit *host_, *pin_, *token_, *output_, *deny_, *masks_;
    QSpinBox *port_, *chars_, *keep_;
    QCheckBox *record_, *mic_level_;
    QComboBox* ptt_;
    QDoubleSpinBox *rate_, *resume_;
    std::vector<QCheckBox*> cats_;
};

// ---- the panel ----
// The controller: it owns the session. Shown as the advanced panel (connection, instruction field, log); the
// compact UI is the badge, its menu and the cards under it.
class Panel : public QWidget {
public:
    // compact: the badge is the UI (where the overlay works: layer shell, X11, macOS); otherwise the panel only
    Panel(OverlayIf* ov, bool compact) : ov_(ov), compact_(compact) {
        setWindowTitle("Hyperdriver");
        settings_.Load();
        style_.Apply(settings_.caption);
        ov_->SetCaptionStyle(style_);
        BuildCompact();
        // opaque: a layer surface shows whatever is under it where the widget does not paint
        QPalette pal = palette();
        pal.setColor(QPalette::Window, QColor(246, 247, 249));
        setPalette(pal);
        setAutoFillBackground(true);
        auto* v = new QVBoxLayout(this);
        auto* top = new QHBoxLayout();
        state_ = new QLabel("disconnected");
        connect_ = new QPushButton("Connect");
        auto* gear = new QPushButton("Settings…");
        for (QWidget* w : std::initializer_list<QWidget*>{connect_, gear}) w->setFocusPolicy(Qt::NoFocus);
        top->addWidget(state_, 1);
        top->addWidget(gear);
        top->addWidget(connect_);
        v->addLayout(top);
        auto* in = new QHBoxLayout();
        text_ = new QLineEdit();
        text_->setPlaceholderText("Tell the agent what to do…");
        auto* send = new QPushButton("Send");
        in->addWidget(text_, 1);
        in->addWidget(send);
        v->addLayout(in);
        auto* ctl = new QHBoxLayout();
        carry_ = new QPushButton("Carry on");
        carry_->setEnabled(false);
        auto* stop = new QPushButton("Stop");
        watch_ = new QCheckBox("Watch only");
        mic_ = new QPushButton("Mic");
        mic_->setCheckable(true);
        mic_->setToolTip("Listen until clicked again: just talk, while the agent works or waits (only speech is sent, "
                         "a pause ends a sentence). To talk only while holding a key, use push to talk.");
        // only the instruction field takes keyboard focus: keys the agent sends can never press a panel button
        for (QWidget* w : std::initializer_list<QWidget*>{send, carry_, stop, watch_, mic_}) w->setFocusPolicy(Qt::NoFocus);
        ctl->addWidget(mic_);
        ctl->addWidget(carry_);
        ctl->addWidget(stop);
        ctl->addWidget(watch_);
        ctl->addStretch(1);
        v->addLayout(ctl);
        heard_ = new QLabel();
        heard_->setWordWrap(true);
        heard_->setStyleSheet("QLabel { color: #555; font-style: italic; }");
        v->addWidget(heard_);
        confirm_box_ = new QFrame();
        confirm_box_->setFrameShape(QFrame::StyledPanel);
        confirm_box_->setStyleSheet("QFrame { background: #f3e8fb; border: 1px solid #b06ee6; border-radius: 4px; }"
                                    "QLabel { border: none; }");
        auto* cb = new QVBoxLayout(confirm_box_);
        confirm_what_ = new QLabel();
        confirm_what_->setWordWrap(true);
        confirm_what_->setStyleSheet("QLabel { font-weight: bold; }");
        confirm_why_ = new QLabel();
        confirm_why_->setWordWrap(true);
        confirm_why_->setStyleSheet("QLabel { color: #555; font-size: 11px; }");
        auto* cbb = new QHBoxLayout();
        auto* allow = new QPushButton("Allow");
        auto* deny = new QPushButton("Deny");
        allow->setFocusPolicy(Qt::NoFocus);  // keys the agent sends must never press these
        deny->setFocusPolicy(Qt::NoFocus);
        cbb->addStretch(1);
        cbb->addWidget(deny);
        cbb->addWidget(allow);
        cb->addWidget(confirm_what_);
        cb->addWidget(confirm_why_);
        cb->addLayout(cbb);
        confirm_box_->hide();
        v->addWidget(confirm_box_);
        connect(allow, &QPushButton::clicked, this, [this]() { Answer(true); });
        connect(deny, &QPushButton::clicked, this, [this]() { Answer(false); });
        say_ = new QLabel();
        say_->setWordWrap(true);
        say_->setMinimumHeight(40);
        say_->setStyleSheet("QLabel { font-size: 13px; padding: 4px; }");
        v->addWidget(say_);
        log_ = new QPlainTextEdit();
        log_->setReadOnly(true);
        log_->setMaximumBlockCount(500);
        v->addWidget(log_, 1);
        hint_ = new QLabel(HintText());
        hint_->setWordWrap(true);
        hint_->setStyleSheet("QLabel { color: gray; font-size: 11px; }");
        v->addWidget(hint_);

        connect(gear, &QPushButton::clicked, this, [this]() { OpenSettings(); });
        connect(connect_, &QPushButton::clicked, this, [this]() { session_ ? Disconnect() : Connect(); });
        connect(send, &QPushButton::clicked, this, [this]() { Send(); });
        text_->installEventFilter(this);
        connect(text_, &QLineEdit::returnPressed, this, [this]() { Send(); });
        connect(carry_, &QPushButton::clicked, this, [this]() {
            ReleaseKeyboard();
            if (session_) session_->Resume();
        });
        connect(stop, &QPushButton::clicked, this, [this]() {
            Log("stopped from the panel");
            Disconnect();
        });
        connect(mic_, &QPushButton::toggled, this, [this](bool on) {
            ReleaseKeyboard();
            if (!session_) {
                mic_->setChecked(false);
                return;
            }
            std::string err;
            // Mic: listen until clicked again (only speech is sent; a pause ends a sentence)
            if (on && !session_->StartListening(&err)) {
                Notice("microphone: " + QString::fromStdString(err));
                mic_->setChecked(false);
            } else if (!on) {
                session_->StopMic();  // also stops listening
            }
            UpdateBadge();
        });
        connect(watch_, &QCheckBox::toggled, this, [this](bool on) {
            ReleaseKeyboard();
            if (session_) session_->SetWatchOnly(on);
            Log(on ? "watch only: the agent will not act" : "the agent may act");
        });
        // the agent's keys must never reach this app: tell the session whenever one of our windows has the keyboard
        connect(qApp, &QGuiApplication::focusWindowChanged, this, [this](QWindow*) { UpdateUiFocus(); });
        poll_.setInterval(200);
        connect(&poll_, &QTimer::timeout, this, [this]() { Poll(); });
        poll_.start();
    }

    // FR-C-04: at start, say plainly what this computer still needs (capture is checked when connecting)
    void CheckSetupAtStart() {
        const auto items = hd::CheckSetup(/*check_capture=*/false);
        bool missing = false;
        for (const auto& it : items) missing = missing || (!it.ok && it.required);
        if (!missing) return;
        const QString text = QString::fromStdString(hd::FormatSetup(items));
        Log("setup check:\n" + text);
        std::fprintf(stderr, "setup check:\n%s", text.toUtf8().constData());
#ifdef __APPLE__
        hd::RequestMissingPermissions();  // macOS shows its own prompts and lists the app in those panes
#endif
        auto* box = new QMessageBox(QMessageBox::Warning, "Hyperdriver setup",
                                    "This computer still needs some one-time setup:", QMessageBox::Ok, this);
        box->setDetailedText(text);
        box->setInformativeText(text.left(600));
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->show();  // not modal: the panel stays usable (and the app can be driven while the box is open)
    }

    // --connect: connect at start; --text: then send this instruction
    // audio_file (tests: the task set): a 16 kHz mono WAV played as the microphone 2 s after connecting
    void AutoStart(bool connect_now, const QString& first, const QString& audio_file = QString()) {
        if (!connect_now && first.isEmpty() && audio_file.isEmpty()) return;
        QTimer::singleShot(500, this, [this, first, audio_file]() {
            Connect();
            if (session_ && !first.isEmpty()) {
                text_->setText(first);
                Send();
            }
            if (session_ && !audio_file.isEmpty())
                QTimer::singleShot(2000, this, [this, audio_file]() {
                    std::string err;
                    if (session_ && !session_->StartAudioFile(audio_file.toStdString(), &err))
                        Log("audio file: " + QString::fromStdString(err));
                });
        });
    }

    void Place() {
        if (compact_) {
            badge_->Place();
            RelayoutTop();
        }
        if (compact_ && !settings_.advanced) return;  // the advanced panel stays hidden until asked for
        PlacePanel();
    }
    void PlacePanel() {
        winId();
        const QSize sz(440, 460);
        if (LayerShell()) {
#ifdef HD_LAYER_SHELL
            auto* lw = LayerShellQt::Window::get(windowHandle());
            lw->setLayer(LayerShellQt::Window::LayerTop);
            lw->setAnchors(LayerShellQt::Window::Anchors(LayerShellQt::Window::AnchorBottom | LayerShellQt::Window::AnchorRight));
            lw->setMargins(QMargins(0, 0, 12, 12));
            lw->setExclusiveZone(0);
            lw->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityNone);  // see SetKeyboard
            lw->setScope("hyperdriver-panel");
#endif
        }
        resize(sz);
        show();
        panel_placed_ = true;
    }

    // the panel on the screen (pixels), when shown and its position is known (layer shell: bottom-right)
    QRect PanelRect() const {
        if (!isVisible()) return {};
        if (!LayerShell()) return frameGeometry().translated(-QGuiApplication::primaryScreen()->geometry().topLeft());
        const QRect s = QGuiApplication::primaryScreen()->geometry();
        return QRect(s.width() - width() - 12, s.height() - height() - 12, width(), height());
    }

private:
    void Log(const QString& m) {
        log_->appendPlainText(m);
        std::fprintf(stderr, "%s\n", m.toUtf8().constData());  // the same lines on stderr, for diagnostics
    }
    void SetState(const QString& s) {
        std::fprintf(stderr, "state: %s\n", s.toUtf8().constData());
        state_name_ = s;
        state_->setText(s);
        carry_->setEnabled(s == "paused");
        if (s != "watching" && s != "connecting") task_sent_ = false;  // the backend has the task (or it ended)
        UpdateBadge();
    }

    void Connect() {
        if (settings_.pin.isEmpty() || settings_.token.isEmpty()) {
            SettingsDialog(&settings_, this).exec();
            if (settings_.pin.isEmpty() || settings_.token.isEmpty()) return;
        }
        hd::ClientOptions o;
        o.host = settings_.host.toStdString();
        o.port = settings_.port;
        o.pin = settings_.pin.toStdString();
        o.token = settings_.token.toStdString();
        o.output = settings_.output.toStdString();
        o.auto_resume_s = settings_.auto_resume_s;
        o.client_name = "hyperdriver-app";
        // the badge and its cards (compact), or the panel: masked out of the frames as plain grey, so without a word the agent takes the
        // box for part of the app under it (seen: a game's "restart button", clicked again and again)
        o.own_ui = compact_ ? "This assistant's own controls sit at the top centre of the screen, over the apps; in your view they are a "
                              "plain grey box (cards may open under it). They are not part of any app and cannot be clicked."
                            : "This assistant's own window shows in your view as a plain grey box. It is not part of any app and "
                              "cannot be clicked.";
        o.policy = settings_.Policy();
        o.record = settings_.record;
        o.record_retention_days = settings_.retention_days;
        o.privacy_masks = settings_.Masks();
        o.ptt_key = settings_.ptt_key.toStdString();
        o.auto_mic_level = settings_.auto_mic_level;
        session_ = std::make_unique<hd::ClientSession>(o);
        auto* self = this;
        session_->on_log = [self](const std::string& m) {
            QMetaObject::invokeMethod(self, [self, m]() { self->Log(QString::fromStdString(m)); }, Qt::QueuedConnection);
        };
        session_->on_status = [self](const std::string& s) {
            QMetaObject::invokeMethod(self, [self, s]() { self->SetState(QString::fromStdString(s)); }, Qt::QueuedConnection);
        };
        session_->on_transcript = [self](const std::string& t, bool final) {
            QMetaObject::invokeMethod(self, [self, t, final]() {
                self->heard_->setText((final ? "Heard: " : "Hearing: ") + QString::fromStdString(t));
                if (final) self->Log("you said: " + QString::fromStdString(t)), self->TaskSent();
            }, Qt::QueuedConnection);
        };
        session_->on_say = [self](const std::string& t, bool done) {
            QMetaObject::invokeMethod(self, [self, t, done]() {
                self->say_->setText(QString::fromStdString(t));
                self->ov_->SetSay(QString::fromStdString(t), done);
                if (done) self->Log("agent: " + QString::fromStdString(t));
            }, Qt::QueuedConnection);
        };
        session_->on_metrics = [self](const std::string& m) {
            QMetaObject::invokeMethod(self, [self, m]() {
                const auto o = QJsonDocument::fromJson(QByteArray::fromStdString(m)).object();
                auto f = [&](const char* k) { return QString::number(o.value(k).toDouble(), 'f', 0); };
                self->state_->setToolTip(QString("Backend, last 2 s: tick %1 ms (vision %2, prefill %3, decode %4); "
                                                 "frame capture to backend %5 ms; %6 frames, %7 dropped; context %8 "
                                                 "tokens, %9 rebases; GPU %10 GiB")
                                             .arg(f("tick_ms"), f("vit_ms"), f("prefill_ms"), f("decode_ms"),
                                                  f("receive_ms"), f("frames"), f("frames_dropped"),
                                                  f("context_tokens"), f("rebases"),
                                                  QString::number(o.value("gpu_gib").toDouble(), 'f', 1)));
            }, Qt::QueuedConnection);
        };
        session_->on_ptt = [self](bool talking) {
            QMetaObject::invokeMethod(self, [self, talking]() {
                if (talking) self->heard_->setText("Listening… (release the key when you are done)");
            }, Qt::QueuedConnection);
        };
        session_->on_point = [self](double fx, double fy) {
            QMetaObject::invokeMethod(self, [self, fx, fy]() {
                self->ov_->SetMark(fx, fy, "point");
                self->PushMasks();  // before the mark is painted, so no frame shows it to the agent
            }, Qt::QueuedConnection);
        };
        // No ring where the agent clicks: the overlay is blanked from the frames, so the ring hid exactly the spot the
        // agent had to look at to see what its click did (it clicked the menu icon again and again). The pointer
        // already moves there, which shows the user where it acted.
        session_->on_confirm = [self](uint64_t id, const std::string& what, const std::string& why, bool open) {
            QMetaObject::invokeMethod(self, [self, id, what, why, open]() {
                if (!open) {
                    if (self->confirm_id_ == id) self->confirm_id_ = 0, self->confirm_box_->hide(), self->HideConfirmCard();
                    if (!why.empty()) self->Log("not done: " + QString::fromStdString(what) + " (" + QString::fromStdString(why) + ")");
                    return;
                }
                self->confirm_id_ = id;
                self->confirm_what_->setText("Allow the agent to " + QString::fromStdString(what) + "?");
                self->confirm_why_->setText("Asking because: " + QString::fromStdString(why));
                self->confirm_box_->show();
                if (self->isVisible()) self->raise();
                self->ShowConfirmCard(QString::fromStdString(what), QString::fromStdString(why));
            }, Qt::QueuedConnection);
        };
        session_->on_style = [self](const std::string& params) {
            QMetaObject::invokeMethod(self, [self, params]() {
                self->style_.Apply(QJsonDocument::fromJson(QByteArray::fromStdString(params)).object());
                self->settings_.caption = self->style_.ToJson();
                self->settings_.Save();
                self->ov_->SetCaptionStyle(self->style_);
                self->Log("caption style: " + QString::fromUtf8(QJsonDocument(self->settings_.caption).toJson(QJsonDocument::Compact)));
            }, Qt::QueuedConnection);
        };
        std::string err;
        SetState("connecting");
        if (!session_->Start(&err)) {
            Notice("could not connect: " + QString::fromStdString(err));
            Log("setup check:\n" + QString::fromStdString(hd::FormatSetup(hd::CheckSetup())));
            session_.reset();
            SetState("disconnected");
            return;
        }
        session_->SetWatchOnly(watch_->isChecked());
        session_->SetUiFocused(ui_focused_);
        if (!settings_.deny_windows.isEmpty() && !session_->FocusKnown())
            Log("note: this desktop does not say which window has focus, so the window deny list cannot be enforced");
        connect_->setText("Disconnect");
        SetState("watching");
        // the panel does not keep the keyboard after connecting (macOS makes a launched app frontmost; a spoken
        // instruction never goes through the panel, so the agent would stay held)
        ReleaseKeyboard();
    }

    void Disconnect() {
        if (!session_) return;
        session_->Stop();
        session_.reset();
        confirm_id_ = 0;
        confirm_box_->hide();
        HideConfirmCard();
        mic_->setChecked(false);
        heard_->clear();
        connect_->setText("Connect");
        SetState("disconnected");
    }

    void Send() {
        const QString t = text_->text().trimmed();
        if (t.isEmpty()) return;
        if (!session_) Connect();
        if (!session_) return;
        session_->SendText(t.toStdString());  // hands control back too: typing it was the user's own input
        Log("you: " + t);
        text_->clear();
        TaskSent();
        ReleaseKeyboard();
    }

    // Keyboard focus is the panel's only while the user types an instruction (ADR D9: the agent's keys must never
    // reach the client). Layer surfaces: no keyboard by default; a click in the instruction field takes it at once
    // (exclusive); sending, Escape or the pointer leaving the panel gives it back to the window below.
    void SetKeyboard(bool take) {
#ifdef HD_LAYER_SHELL
        if (!LayerShell() || !windowHandle()) return;
        if (take == kbd_) return;
        kbd_ = take;
        LayerShellQt::Window::get(windowHandle())
            ->setKeyboardInteractivity(take ? LayerShellQt::Window::KeyboardInteractivityExclusive
                                            : LayerShellQt::Window::KeyboardInteractivityNone);
        update();
        if (take) text_->setFocus();
#else
        (void)take;
#endif
    }
    void ReleaseKeyboard() {
        SetKeyboard(false);
#ifdef __APPLE__
        // the panel is an ordinary window here: step back so the app the user was in has the keyboard again (the
        // agent is held while one of our windows has it)
        hd::mac::YieldKeyboardFocus();
#endif
    }

    QString HintText() const {
        QString t = settings_.ptt_key.isEmpty() ? "Click Mic to talk (until you click it again). "
                                                : "Click Mic to talk until you click it again, or hold " +
                                                      PttLabel(settings_.ptt_key) + " to talk. ";
        t += "Using the mouse or keyboard pauses the agent; ";
        t += settings_.auto_resume_s > 0 ? QString("it carries on when you stop for %1 s").arg(settings_.auto_resume_s)
                                         : QString("Carry on hands it back");
        return t + ". Escape twice stops it.";
    }

    bool eventFilter(QObject* o, QEvent* e) override {
        if (o == ask_edit_ && e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
            HideAsk();
            return true;
        }
        if (o == text_ && e->type() == QEvent::MouseButtonPress) SetKeyboard(true);
        if (o == text_ && e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape)
            SetKeyboard(false);
        return QWidget::eventFilter(o, e);
    }
    void enterEvent(QEnterEvent* e) override {
        SetHover(1, true);
        QWidget::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        SetKeyboard(false);
        SetHover(1, false);
        QWidget::leaveEvent(e);
    }
    // the pointer is over one of our windows (bits: 1 panel, 2 badge, 4 typing card, 8 question card)
    void SetHover(int bit, bool on) {
        hover_ = on ? (hover_ | bit) : (hover_ & ~bit);
        if (session_) session_->SetPointerOverUi(hover_ != 0);
    }

    void OpenSettings() {
        SettingsDialog(&settings_, this).exec();
        ReleaseKeyboard();
        hint_->setText(HintText());
        if (session_) session_->SetPolicy(settings_.Policy()), session_->SetPrivacyMasks(settings_.Masks());
    }

    // ---- the compact UI ----
    void BuildCompact() {
        badge_ = std::make_unique<Badge>();
        ask_ = std::make_unique<Card>("hyperdriver-ask", /*keyboard=*/true);
        confirm_card_ = std::make_unique<Card>("hyperdriver-confirm", /*keyboard=*/false);
        if (!compact_) return;
        badge_->on_pill = [this]() { OnPill(); };
        badge_->on_menu = [this](QPoint at) { ShowMenu(at); };
        badge_->on_hover = [this](bool on) { SetHover(2, on); };
        ask_->on_hover = [this](bool on) { SetHover(4, on); };
        confirm_card_->on_hover = [this](bool on) { SetHover(8, on); };
        ask_edit_ = new QLineEdit();
        ask_edit_->setPlaceholderText("Tell the agent what to do…");
        ask_edit_->installEventFilter(this);
        auto* hint = new QLabel("Enter sends · Esc closes");
        hint->setStyleSheet("QLabel { color: #5b6573; font-size: 11px; }");
        ask_->Body()->addWidget(ask_edit_);
        ask_->Body()->addWidget(hint);
        connect(ask_edit_, &QLineEdit::returnPressed, this, [this]() {
            const QString t = ask_edit_->text().trimmed();
            HideAsk();
            // the card is gone: the keyboard is not ours any more (Qt reports that later), so the instruction
            // does not arrive while the agent is still held for the card
            ui_focused_ = false;
            if (session_) session_->SetUiFocused(false);
            if (t.isEmpty()) return;
            text_->setText(t);
            Send();
        });
        ask_idle_.setSingleShot(true);
        ask_idle_.setInterval(30000);  // the agent is held while we have the keyboard: give it back eventually
        connect(&ask_idle_, &QTimer::timeout, this, [this]() { HideAsk(); });
        connect(ask_edit_, &QLineEdit::textEdited, this, [this]() { ask_idle_.start(); });
        card_what_ = new QLabel();
        card_what_->setWordWrap(true);
        card_what_->setStyleSheet("QLabel { font-weight: 600; font-size: 14px; }");
        card_why_ = new QLabel();
        card_why_->setWordWrap(true);
        card_why_->setStyleSheet("QLabel { color: #5b6573; font-size: 12px; }");
        auto* row = new QHBoxLayout();
        auto* deny = new QPushButton("Deny");
        auto* allow = new QPushButton("Allow");
        allow->setObjectName("primary");
        for (auto* b : {deny, allow}) b->setFocusPolicy(Qt::NoFocus), b->setCursor(Qt::PointingHandCursor);
        row->addStretch(1);
        row->addWidget(deny);
        row->addWidget(allow);
        confirm_card_->Body()->addWidget(card_what_);
        confirm_card_->Body()->addWidget(card_why_);
        confirm_card_->Body()->addLayout(row);
        connect(allow, &QPushButton::clicked, this, [this]() { Answer(true); });
        connect(deny, &QPushButton::clicked, this, [this]() { Answer(false); });
        task_hold_.setSingleShot(true);
        task_hold_.setInterval(4000);
        connect(&task_hold_, &QTimer::timeout, this, [this]() {
            task_sent_ = false;
            UpdateBadge();
        });
    }
    // the user gave the agent a task: Working until the backend's own state takes over
    void TaskSent() {
        task_sent_ = true;
        task_hold_.start();
        UpdateBadge();
    }
    void UpdateBadge() {
        if (!compact_) return;
        using M = Badge::Mode;
        const QString& s = state_name_;
        M m;
        if (s == "connecting") m = M::Connecting;
        else if (!session_) m = M::Off;
        else if (s == "disconnected" || !session_->Connected()) m = M::Connecting;  // reconnecting
        else if (s == "paused") m = M::Paused;
        else if (task_sent_ || confirm_id_ || s == "acting" || s == "waiting" || s == "thinking" || s == "confirming")
            m = M::Working;
        else if (mic_->isChecked()) m = M::Listening;
        else m = M::Idle;
        badge_->SetMode(m);
    }
    void OnPill() {
        using M = Badge::Mode;
        switch (badge_->GetMode()) {
            case M::Off:  // Talk, not connected yet: connect and listen
                Connect();
                if (session_) mic_->setChecked(true);
                break;
            case M::Idle: mic_->setChecked(true); break;
            case M::Listening: mic_->setChecked(false); break;
            case M::Working:  // stop the task; stay connected (and listening)
                task_sent_ = false;
                if (session_) session_->Halt();
                Log("stopped from the badge");
                break;
            case M::Paused:
                if (session_) session_->Resume();
                break;
            default: break;
        }
        UpdateBadge();
        ReleaseKeyboard();
    }
    void ShowMenu(QPoint at) {
        auto* m = new QMenu(badge_.get());
        m->setAttribute(Qt::WA_DeleteOnClose);
        m->addAction("Type an instruction…", this, [this]() { ShowAsk(); });
        m->addAction("Carry on", this, [this]() {
             if (session_) session_->Resume();
         })->setEnabled(session_ && state_name_ == "paused");
        auto* watch = m->addAction("Watch only");
        watch->setCheckable(true);
        watch->setChecked(watch_->isChecked());
        connect(watch, &QAction::toggled, watch_, &QCheckBox::setChecked);
        m->addSeparator();
        auto* adv = m->addAction("Advanced panel");
        adv->setCheckable(true);
        adv->setChecked(isVisible());
        connect(adv, &QAction::toggled, this, [this](bool on) { SetAdvanced(on); });
        m->addAction("Settings…", this, [this]() { OpenSettings(); });
        m->addAction(session_ ? "Disconnect" : "Connect", this, [this]() {
            session_ ? Disconnect() : Connect();
            UpdateBadge();
        });
        m->addSeparator();
        m->addAction("Quit Hyperdriver", qApp, &QCoreApplication::quit);
        connect(m, &QMenu::aboutToHide, this, [this]() { ReleaseKeyboard(); });
        m->popup(at - QPoint(m->sizeHint().width() / 2 - 30, 0));  // centred under the disc
    }
    void SetAdvanced(bool on) {
        settings_.advanced = on;
        settings_.Save();
        if (!on) {
            hide();
            return;
        }
        if (!panel_placed_) PlacePanel();
        else show();
    }
    int TopY() const { return badge_->PillBottom() + 9; }  // under the badge
    void ShowAsk() {
        if (!compact_) return;
        ask_edit_->clear();
        ask_->ShowAt(confirm_card_->isVisible() ? confirm_card_->Rect().bottom() + 4 : TopY());
        ask_edit_->setFocus();
        ask_idle_.start();
        RelayoutTop();
    }
    void HideAsk() {
        ask_idle_.stop();
        if (!ask_->isVisible()) return;
        ask_->hide();
        RelayoutTop();
        ReleaseKeyboard();
    }
    void ShowConfirmCard(const QString& what, const QString& why) {
        if (!compact_) return;
        HideAsk();
        card_what_->setText("Allow the agent to " + what + "?");
        card_why_->setText("Asking because: " + why);
        confirm_card_->ShowAt(TopY());
        RelayoutTop();
    }
    void HideConfirmCard() {
        if (!compact_ || !confirm_card_->isVisible()) return;
        confirm_card_->hide();
        RelayoutTop();
    }
    // captions go under the badge and any card
    void RelayoutTop() {
        if (!compact_) {
            ov_->SetCaptionTop(12);
            return;
        }
        int y = TopY();
        for (Card* c : {confirm_card_.get(), ask_.get()})
            if (c->isVisible()) y = std::max(y, c->Rect().bottom() + 4);
        ov_->SetCaptionTop(y);
        PushMasks();
    }
    // a message for the user: in the log, and as a caption when the panel is hidden
    void Notice(const QString& m) {
        Log(m);
        if (compact_ && !isVisible()) ov_->SetSay(m, true);
    }

    // The client's own UI is blanked from every frame (FR-C-26), and the agent may not click its buttons.
    void PushMasks() {
        if (!session_) return;
        std::vector<std::array<double, 4>> controls;
        for (const QRect& r : {compact_ ? badge_->HitRect() : QRect(), compact_ ? ask_->Rect() : QRect(),
                               compact_ ? confirm_card_->Rect() : QRect(), PanelRect()})
            if (!r.isEmpty()) controls.push_back(Frac(r));
        session_->SetControlRects(controls);
#ifdef __APPLE__
        return;  // ScreenCaptureKit leaves this app's windows out of the frames: nothing to blank
#endif
        auto m = ov_->Masks();
        if (LayerShell() || QGuiApplication::platformName() == "xcb") {  // where our windows' places are known
            for (const QRect& r : {compact_ ? badge_->HitRect() : QRect(), compact_ ? ask_->Rect() : QRect(),
                                   compact_ ? confirm_card_->Rect() : QRect(), PanelRect()})
                if (!r.isEmpty()) m.push_back(Frac(r));
        }
        session_->SetMasks(m);
    }

    void Answer(bool approve) {
        ReleaseKeyboard();
        if (!session_ || !confirm_id_) return;
        session_->Confirm(confirm_id_, approve);
        Log(QString(approve ? "allowed: " : "denied: ") + confirm_what_->text());
        confirm_id_ = 0;
        confirm_box_->hide();
        HideConfirmCard();
    }

    // Whether one of our windows has the keyboard. Also checked on every poll: on Wayland, when a dialog closes and no
    // window of ours takes the keyboard, Qt may not report the change, and the agent would stay held.
    void UpdateUiFocus() {
        QWindow* w = QGuiApplication::focusWindow();
        const bool f = w && w->isVisible() && QGuiApplication::applicationState() == Qt::ApplicationActive;
        if (f == ui_focused_) return;
        ui_focused_ = f;
        std::fprintf(stderr, "keyboard focus: %s\n", f ? w->title().toUtf8().constData() : "(not ours)");
        if (session_) session_->SetUiFocused(ui_focused_);
    }

    void Poll() {
        UpdateUiFocus();
        if (session_ && !session_->Running()) {
            Log("session ended");
            Disconnect();
        }
        if (session_) {  // FR-C-12: connection quality next to the state
            const double rtt = session_->RttMs();
            QString c = !session_->Connected() ? "  ·  reconnecting…"
                        : rtt < 0             ? ""
                                              : QString("  ·  %1 ms%2").arg(rtt, 0, 'f', 0).arg(rtt > 100 ? " (slow link)" : "");
            state_->setText(state_name_ + c);
            UpdateBadge();
            PushMasks();
        }
    }

    OverlayIf* ov_;
    Settings settings_;
    std::unique_ptr<hd::ClientSession> session_;
    QLabel *state_, *say_, *hint_, *heard_;
    QPushButton *connect_, *carry_, *mic_;
    QCheckBox* watch_;
    QFrame* confirm_box_;
    QLabel *confirm_what_, *confirm_why_;
    uint64_t confirm_id_ = 0;
    bool ui_focused_ = false;
    bool kbd_ = false;
    QString state_name_ = "disconnected";  // the panel holds keyboard interactivity (layer shell)
    bool compact_ = true, task_sent_ = false, panel_placed_ = false;
    int hover_ = 0;
    CaptionStyle style_;
    std::unique_ptr<Badge> badge_;
    std::unique_ptr<Card> ask_, confirm_card_;
    QLineEdit* ask_edit_ = nullptr;
    QLabel *card_what_ = nullptr, *card_why_ = nullptr;
    QTimer ask_idle_, task_hold_;
    QLineEdit* text_;
    QPlainTextEdit* log_;
    QTimer poll_;
};

}  // namespace

// SIGINT / SIGTERM quit the app normally, so the session ends with a bye and releases held inputs
int g_sig_fd[2] = {-1, -1};
void OnSignal(int) {
    const char c = 1;
    (void)!write(g_sig_fd[1], &c, 1);
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_sig_fd) == 0) {
        auto* sn = new QSocketNotifier(g_sig_fd[0], QSocketNotifier::Read, &app);
        QObject::connect(sn, &QSocketNotifier::activated, &app, []() { QCoreApplication::quit(); });
        std::signal(SIGINT, OnSignal);
        std::signal(SIGTERM, OnSignal);
    }
    app.setApplicationName("hyperdriver");
#ifdef __APPLE__
    hd::mac::PreventAppNap();
    if (!isatty(2)) {  // launched from Finder or open(1): keep the log (diagnostics; stderr goes nowhere otherwise)
        const QString dir = QDir::homePath() + "/Library/Logs/Hyperdriver";
        QDir().mkpath(dir);
        if (std::freopen((dir + "/hyperdriver.log").toUtf8().constData(), "a", stderr)) setvbuf(stderr, nullptr, _IOLBF, 0);
    }
#endif
    std::fprintf(stderr, "---- hyperdriver started %s (pid %d)\n",
                 QDateTime::currentDateTime().toString(Qt::ISODate).toUtf8().constData(), static_cast<int>(getpid()));
    QTimer heartbeat;  // when the log stops, the app stopped near then
    QObject::connect(&heartbeat, &QTimer::timeout, &app, []() {
        std::fprintf(stderr, "heartbeat %s\n", QDateTime::currentDateTime().toString(Qt::ISODate).toUtf8().constData());
    });
    heartbeat.start(60000);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, []() { std::fprintf(stderr, "---- hyperdriver quitting\n"); });
    bool connect_now = false;
    QString first, overlay = "auto", audio_file;
    const QStringList args = app.arguments();
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == "--connect") connect_now = true;
        else if (args[i] == "--text" && i + 1 < args.size()) first = args[++i];
        else if (args[i] == "--audio-file" && i + 1 < args.size()) audio_file = args[++i], connect_now = true;
        else if (args[i] == "--overlay" && i + 1 < args.size()) overlay = args[++i];
        else if (args[i] == "--overlay-helper") return RunOverlayHelper(app);
    }
    // the overlay, in the ADR's order: layer-shell (wlroots, KDE); an X11 window (X11 session); the XWayland helper
    // (GNOME Wayland); none (the panel only)
    const bool wayland = QGuiApplication::platformName() == "wayland";
    const bool xcb = QGuiApplication::platformName() == "xcb";
    if (overlay == "auto")
#ifdef __APPLE__
        overlay = "mac";
#else
        overlay = LayerShell() ? "layer" : xcb ? "x11" : (wayland && qEnvironmentVariableIsSet("DISPLAY")) ? "helper" : "none";
#endif
    std::unique_ptr<OverlayIf> ov;
    if (overlay == "layer" || overlay == "x11" || overlay == "mac") {
        auto o = std::make_unique<Overlay>(/*x11=*/overlay == "x11");
        o->Place();
        ov = std::move(o);
    } else if (overlay == "helper") {
        auto h = std::make_unique<OverlayHelper>();
        QString err;
        if (h->Start(&err)) ov = std::move(h);
        else std::fprintf(stderr, "overlay helper: %s\n", err.toUtf8().constData());
    }
    if (!ov) ov = std::make_unique<NoOverlay>();
    std::fprintf(stderr, "overlay: %s\n", overlay.toUtf8().constData());
    // the compact UI (the badge) where our windows can sit on top at a known place; else the panel alone
    const bool compact = overlay == "layer" || overlay == "x11" || overlay == "mac";
    Panel panel(ov.get(), compact);
    panel.Place();
    QTimer::singleShot(300, &panel, [&panel]() { panel.CheckSetupAtStart(); });
    panel.AutoStart(connect_now, first, audio_file);
    return app.exec();
}
