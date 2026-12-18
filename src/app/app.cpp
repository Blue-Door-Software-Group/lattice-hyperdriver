// hyperdriver: the desktop client (PRD R2). A docked panel (connection, instructions, Carry on / Stop / Watch only,
// narration, activity log) and a click-through overlay (agent state, narration and questions). On wlroots compositors
// (labwc, sway) and KDE both are layer-shell surfaces at known positions, so they are blanked out of the frames the
// agent sees (FR-C-26); elsewhere they are ordinary windows.
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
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
                                          {"auto_mic_level", auto_mic_level}})
                    .toJson());
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);  // the token is a secret
    }
};

QColor StateColor(const QString& s) {
    if (s == "acting") return QColor(255, 170, 40);
    if (s == "paused") return QColor(120, 160, 255);
    if (s == "confirming") return QColor(190, 110, 230);
    if (s == "stopped" || s == "disconnected") return QColor(220, 70, 70);
    return QColor(90, 200, 120);  // watching
}

// ---- overlay: full screen, click-through (ADR 0001 D12 Overlay, in its fallback order) ----
// What the panel needs from an overlay: show the agent's state and words, and say where it draws (to mask those
// regions out of the frames, FR-C-26).
class OverlayIf {
public:
    virtual ~OverlayIf() = default;
    virtual void SetState(const QString& s) = 0;
    virtual void SetSay(const QString& t, bool done) = 0;
    // a mark on the screen (fractions of the captured output): "point", where the agent's words point (FR-C-61),
    // shown with the words; "action", where it just acted, for a moment (FR-C-63)
    virtual void SetMark(double fx, double fy, const QString& kind) = 0;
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
        fade_.setSingleShot(true);
        connect(&fade_, &QTimer::timeout, this, [this]() {
            say_.clear();
            if (mark_kind_ == "point") mark_kind_.clear();
            update();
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
    void SetState(const QString& s) override {
        std::fprintf(stderr, "state: %s\n", s.toUtf8().constData());
        state_ = s;
        update();
    }
    void SetSay(const QString& t, bool done) override {
        say_ = t;
        if (done) fade_.start(8000);
        update();
    }
    void SetMark(double fx, double fy, const QString& kind) override {
        if (kind == "action" && mark_kind_ == "point" && fade_.isActive()) return;  // the words' mark stays
        mark_ = QPointF(fx * width(), fy * height());
        mark_kind_ = kind;
        if (kind == "action") mark_fade_.start(700);
        update();
    }
    // the regions this overlay draws on (fractions of the screen), for masking
    std::vector<std::array<double, 4>> Masks() const override {
        std::vector<std::array<double, 4>> m;
        const double W = width(), H = height();
        if (W <= 0 || H <= 0) return m;
        for (const QRect& r : {PillRect(), say_.isEmpty() ? QRect() : BubbleRect(), MarkRect()})
            if (!r.isEmpty()) m.push_back({r.x() / W, r.y() / H, r.width() / W, r.height() / H});
        return m;
    }

protected:
    QRect PillRect() const { return QRect(width() / 2 - 160, 6, 320, 30); }
    QRect BubbleRect() const { return QRect(width() / 2 - 380, 42, 760, 64); }
    QRect MarkRect() const {
        if (mark_kind_.isEmpty()) return {};
        return QRect(static_cast<int>(mark_.x()) - 34, static_cast<int>(mark_.y()) - 34, 68, 68);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRect pill = PillRect();
        p.setBrush(QColor(20, 24, 32, 215));
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(pill, 15, 15);
        p.setBrush(StateColor(state_));
        p.drawEllipse(QPoint(pill.left() + 18, pill.center().y() + 1), 6, 6);
        p.setPen(QColor(235, 238, 245));
        QFont f = p.font();
        f.setPointSize(11);
        p.setFont(f);
        p.drawText(pill.adjusted(32, 0, -10, 0), Qt::AlignVCenter | Qt::AlignLeft, "Hyperdriver — " + state_);
        if (!say_.isEmpty()) {
            const QRect b = BubbleRect();
            const bool question = say_.trimmed().endsWith('?');
            p.setPen(Qt::NoPen);
            p.setBrush(question ? QColor(40, 60, 110, 230) : QColor(20, 24, 32, 215));
            p.drawRoundedRect(b, 12, 12);
            p.setPen(QColor(240, 242, 248));
            f.setPointSize(12);
            p.setFont(f);
            p.drawText(b.adjusted(14, 6, -14, -6), Qt::AlignVCenter | Qt::AlignLeft | Qt::TextWordWrap, say_);
        }
        if (!mark_kind_.isEmpty()) {  // a ring at the mark; the words' mark is tied to the bubble by a line
            const bool point = mark_kind_ == "point";
            const QColor c = point ? QColor(255, 190, 40) : QColor(90, 160, 255);
            if (point && !say_.isEmpty()) {
                p.setPen(QPen(QColor(c.red(), c.green(), c.blue(), 170), 2, Qt::DashLine));
                p.drawLine(QPointF(BubbleRect().center().x(), BubbleRect().bottom()), mark_);
            }
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(c, 4));
            p.drawEllipse(mark_, 26, 26);
            p.setPen(QPen(QColor(20, 24, 32, 200), 1.5));
            p.drawEllipse(mark_, 29, 29);
        }
    }

private:
    QString state_ = "disconnected", say_;
    QTimer fade_, mark_fade_;
    QPointF mark_;
    QString mark_kind_;
};

// GNOME Wayland has no layer-shell: the overlay runs as a helper process (this binary, --overlay-helper) on Qt's
// xcb backend under XWayland, since one Qt process cannot use two display backends. JSON lines both ways:
// to the helper {"state"} / {"say", "done"}; from it {"masks": [[x, y, w, h], ...]}.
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
    void SetState(const QString& s) override { Write(QJsonObject{{"state", s}}); }
    void SetSay(const QString& t, bool done) override { Write(QJsonObject{{"say", t}, {"done", done}}); }
    void SetMark(double fx, double fy, const QString& kind) override {
        Write(QJsonObject{{"mark", QJsonArray{fx, fy}}, {"kind", kind}});
    }
    std::vector<std::array<double, 4>> Masks() const override { return masks_; }

private:
    void Write(const QJsonObject& o) {
        if (p_.state() == QProcess::Running) p_.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n");
    }
    QProcess p_;
    std::vector<std::array<double, 4>> masks_;
};

// No overlay at all: the panel shows state and words (the last resort in the ADR's order).
class NoOverlay : public OverlayIf {
public:
    void SetState(const QString&) override {}
    void SetSay(const QString&, bool) override {}
    void SetMark(double, double, const QString&) override {}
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
            if (o.contains("state")) ov.SetState(o.value("state").toString());
            if (o.contains("say")) ov.SetSay(o.value("say").toString(), o.value("done").toBool());
            if (o.contains("mark")) {
                const auto m = o.value("mark").toArray();
                if (m.size() == 2) ov.SetMark(m[0].toDouble(), m[1].toDouble(), o.value("kind").toString());
            }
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
class Panel : public QWidget {
public:
    Panel(OverlayIf* ov) : ov_(ov) {
        setWindowTitle("Hyperdriver");
        settings_.Load();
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

        connect(gear, &QPushButton::clicked, this, [this]() {
            SettingsDialog(&settings_, this).exec();
            ReleaseKeyboard();
            hint_->setText(HintText());
            if (session_) session_->SetPolicy(settings_.Policy()), session_->SetPrivacyMasks(settings_.Masks());
        });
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
                Log("microphone: " + QString::fromStdString(err));
                mic_->setChecked(false);
            } else if (!on) {
                session_->StopMic();  // also stops listening
            }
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
    }

    // panel region on screen (fractions), when its position is known (layer shell, bottom-right)
    std::vector<std::array<double, 4>> Masks() const {
        if (!LayerShell()) return {};
        const QRect s = QGuiApplication::primaryScreen()->geometry();
        const double x = s.width() - width() - 12, y = s.height() - height() - 12;
        return {{x / s.width(), y / s.height(), static_cast<double>(width()) / s.width(),
                 static_cast<double>(height()) / s.height()}};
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
        ov_->SetState(s);
        carry_->setEnabled(s == "paused");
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
                if (final) self->Log("you said: " + QString::fromStdString(t));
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
                    if (self->confirm_id_ == id) self->confirm_id_ = 0, self->confirm_box_->hide();
                    if (!why.empty()) self->Log("not done: " + QString::fromStdString(what) + " (" + QString::fromStdString(why) + ")");
                    return;
                }
                self->confirm_id_ = id;
                self->confirm_what_->setText("Allow the agent to " + QString::fromStdString(what) + "?");
                self->confirm_why_->setText("Asking because: " + QString::fromStdString(why));
                self->confirm_box_->show();
                self->raise();
            }, Qt::QueuedConnection);
        };
        std::string err;
        SetState("connecting");
        if (!session_->Start(&err)) {
            Log("could not connect: " + QString::fromStdString(err));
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
        if (o == text_ && e->type() == QEvent::MouseButtonPress) SetKeyboard(true);
        if (o == text_ && e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape)
            SetKeyboard(false);
        return QWidget::eventFilter(o, e);
    }
    void enterEvent(QEnterEvent* e) override {
        if (session_) session_->SetPointerOverUi(true);
        QWidget::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        SetKeyboard(false);
        if (session_) session_->SetPointerOverUi(false);
        QWidget::leaveEvent(e);
    }

    void PushMasks() {  // the client's own UI is blanked from every frame (FR-C-26)
        if (!session_) return;
#ifdef __APPLE__
        return;  // ScreenCaptureKit leaves this app's windows out of the frames: nothing to blank
#endif
        auto m = ov_->Masks();
        for (auto& r : Masks()) m.push_back(r);
        session_->SetMasks(m);
    }

    void Answer(bool approve) {
        ReleaseKeyboard();
        if (!session_ || !confirm_id_) return;
        session_->Confirm(confirm_id_, approve);
        Log(QString(approve ? "allowed: " : "denied: ") + confirm_what_->text());
        confirm_id_ = 0;
        confirm_box_->hide();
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
    Panel panel(ov.get());
    panel.Place();
    QTimer::singleShot(300, &panel, [&panel]() { panel.CheckSetupAtStart(); });
    panel.AutoStart(connect_now, first, audio_file);
    return app.exec();
}
