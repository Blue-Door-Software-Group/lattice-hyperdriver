// hyperdriver: the desktop client (PRD R2). A docked panel (connection, instructions, Carry on / Stop / Watch only,
// narration, activity log) and a click-through overlay (agent state, narration and questions). On wlroots compositors
// (labwc, sway) and KDE both are layer-shell surfaces at known positions, so they are blanked out of the frames the
// agent sees (FR-C-26); elsewhere they are ordinary windows.
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>

#ifdef HD_LAYER_SHELL
#include <LayerShellQt/Window>
#endif

#include <memory>

#include "session/client_session.h"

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
    }
    void Save() const {
        QDir().mkpath(QFileInfo(Path()).absolutePath());
        QFile f(Path());
        if (!f.open(QIODevice::WriteOnly)) return;
        f.write(QJsonDocument(QJsonObject{{"host", host}, {"port", port}, {"pin", pin}, {"token", token}, {"output", output}})
                    .toJson());
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);  // the token is a secret
    }
};

QColor StateColor(const QString& s) {
    if (s == "acting") return QColor(255, 170, 40);
    if (s == "paused") return QColor(120, 160, 255);
    if (s == "stopped" || s == "disconnected") return QColor(220, 70, 70);
    return QColor(90, 200, 120);  // watching
}

// ---- overlay: full screen, click-through ----
class Overlay : public QWidget {
public:
    Overlay() {
        setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowTransparentForInput | Qt::Tool);
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_ShowWithoutActivating);
        fade_.setSingleShot(true);
        connect(&fade_, &QTimer::timeout, this, [this]() {
            say_.clear();
            update();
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
    }
    void SetState(const QString& s) {
        state_ = s;
        update();
    }
    void SetSay(const QString& t, bool done) {
        say_ = t;
        if (done) fade_.start(8000);
        update();
    }
    // the regions this overlay draws on (fractions of the screen), for masking
    std::vector<std::array<double, 4>> Masks() const {
        std::vector<std::array<double, 4>> m;
        const double W = width(), H = height();
        if (W <= 0 || H <= 0) return m;
        for (const QRect& r : {PillRect(), say_.isEmpty() ? QRect() : BubbleRect()})
            if (!r.isEmpty()) m.push_back({r.x() / W, r.y() / H, r.width() / W, r.height() / H});
        return m;
    }

protected:
    QRect PillRect() const { return QRect(width() / 2 - 160, 6, 320, 30); }
    QRect BubbleRect() const { return QRect(width() / 2 - 380, 42, 760, 64); }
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
    }

private:
    QString state_ = "disconnected", say_;
    QTimer fade_;
};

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
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        f->addRow(bb);
        connect(bb, &QDialogButtonBox::accepted, this, [this]() {
            s_->host = host_->text().trimmed();
            s_->port = port_->value();
            s_->pin = pin_->text().trimmed();
            s_->token = token_->text().trimmed();
            s_->output = output_->text().trimmed();
            s_->Save();
            accept();
        });
        connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    }

private:
    Settings* s_;
    QLineEdit *host_, *pin_, *token_, *output_;
    QSpinBox* port_;
};

// ---- the panel ----
class Panel : public QWidget {
public:
    Panel(Overlay* ov) : ov_(ov) {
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
        mic_->setToolTip("Speak to the agent (speech is transcribed by the backend)");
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
        say_ = new QLabel();
        say_->setWordWrap(true);
        say_->setMinimumHeight(40);
        say_->setStyleSheet("QLabel { font-size: 13px; padding: 4px; }");
        v->addWidget(say_);
        log_ = new QPlainTextEdit();
        log_->setReadOnly(true);
        log_->setMaximumBlockCount(500);
        v->addWidget(log_, 1);
        hint_ = new QLabel("Moving the mouse or typing takes control back. Escape twice stops the agent.");
        hint_->setWordWrap(true);
        hint_->setStyleSheet("QLabel { color: gray; font-size: 11px; }");
        v->addWidget(hint_);

        connect(gear, &QPushButton::clicked, this, [this]() { SettingsDialog(&settings_, this).exec(); });
        connect(connect_, &QPushButton::clicked, this, [this]() { session_ ? Disconnect() : Connect(); });
        connect(send, &QPushButton::clicked, this, [this]() { Send(); });
        connect(text_, &QLineEdit::returnPressed, this, [this]() { Send(); });
        connect(carry_, &QPushButton::clicked, this, [this]() {
            if (session_) session_->Resume();
        });
        connect(stop, &QPushButton::clicked, this, [this]() {
            Log("stopped from the panel");
            Disconnect();
        });
        connect(mic_, &QPushButton::toggled, this, [this](bool on) {
            if (!session_) {
                mic_->setChecked(false);
                return;
            }
            std::string err;
            if (on && !session_->StartMic("", &err)) {
                Log("microphone: " + QString::fromStdString(err));
                mic_->setChecked(false);
            } else if (!on) {
                session_->StopMic();
            }
        });
        connect(watch_, &QCheckBox::toggled, this, [this](bool on) {
            if (session_) session_->SetWatchOnly(on);
            Log(on ? "watch only: the agent will not act" : "the agent may act");
        });
        poll_.setInterval(200);
        connect(&poll_, &QTimer::timeout, this, [this]() { Poll(); });
        poll_.start();
    }

    // --connect: connect at start; --text: then send this instruction
    void AutoStart(bool connect_now, const QString& first) {
        if (!connect_now && first.isEmpty()) return;
        QTimer::singleShot(500, this, [this, first]() {
            Connect();
            if (session_ && !first.isEmpty()) {
                text_->setText(first);
                Send();
            }
        });
    }

    void Place() {
        winId();
        const QSize sz(440, 380);
        if (LayerShell()) {
#ifdef HD_LAYER_SHELL
            auto* lw = LayerShellQt::Window::get(windowHandle());
            lw->setLayer(LayerShellQt::Window::LayerTop);
            lw->setAnchors(LayerShellQt::Window::Anchors(LayerShellQt::Window::AnchorBottom | LayerShellQt::Window::AnchorRight));
            lw->setMargins(QMargins(0, 0, 12, 12));
            lw->setExclusiveZone(0);
            lw->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityOnDemand);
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
    void Log(const QString& m) { log_->appendPlainText(m); }
    void SetState(const QString& s) {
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
        o.auto_resume_s = 0;  // the user hands control back with "Carry on"
        o.client_name = "hyperdriver-app";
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
        std::string err;
        SetState("connecting");
        if (!session_->Start(&err)) {
            Log("could not connect: " + QString::fromStdString(err));
            session_.reset();
            SetState("disconnected");
            return;
        }
        session_->SetWatchOnly(watch_->isChecked());
        connect_->setText("Disconnect");
        SetState("watching");
    }

    void Disconnect() {
        if (!session_) return;
        session_->Stop();
        session_.reset();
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
        session_->SendText(t.toStdString());
        Log("you: " + t);
        text_->clear();
    }

    void Poll() {
        if (session_ && !session_->Running()) {
            Log("session ended");
            Disconnect();
        }
        if (session_) {
            auto m = ov_->Masks();
            for (auto& r : Masks()) m.push_back(r);
            session_->SetMasks(m);
        }
    }

    Overlay* ov_;
    Settings settings_;
    std::unique_ptr<hd::ClientSession> session_;
    QLabel *state_, *say_, *hint_, *heard_;
    QPushButton *connect_, *carry_, *mic_;
    QCheckBox* watch_;
    QLineEdit* text_;
    QPlainTextEdit* log_;
    QTimer poll_;
};

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setApplicationName("hyperdriver");
    Overlay ov;
    ov.Place();
    Panel panel(&ov);
    panel.Place();
    bool connect_now = false;
    QString first;
    const QStringList args = app.arguments();
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == "--connect") connect_now = true;
        else if (args[i] == "--text" && i + 1 < args.size()) first = args[++i];
    }
    panel.AutoStart(connect_now, first);
    return app.exec();
}
