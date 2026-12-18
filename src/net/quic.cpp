#include "net/quic.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/quic.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "protocol/protocol.h"

namespace hd::net {

namespace {

std::string Hex(const unsigned char* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) s += d[p[i] >> 4], s += d[p[i] & 15];
    return s;
}

std::string SslErrors() {
    std::string out;
    unsigned long e;
    while ((e = ERR_get_error()) != 0) {
        char buf[256];
        ERR_error_string_n(e, buf, sizeof(buf));
        if (!out.empty()) out += "; ";
        out += buf;
    }
    return out;
}

std::string Fingerprint(X509* x) {
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    X509_digest(x, EVP_sha256(), md, &n);
    return Hex(md, n);
}

int AlpnSelect(SSL*, const unsigned char** out, unsigned char* outlen, const unsigned char* in, unsigned int inlen,
               void*) {
    const size_t want = std::strlen(proto::kAlpn);
    for (unsigned int i = 0; i < inlen;) {
        const unsigned int n = in[i];
        if (n == want && std::memcmp(in + i + 1, proto::kAlpn, n) == 0) {
            *out = in + i + 1;
            *outlen = static_cast<unsigned char>(n);
            return SSL_TLSEXT_ERR_OK;
        }
        i += n + 1;
    }
    return SSL_TLSEXT_ERR_ALERT_FATAL;
}

int PinCheck(X509_STORE_CTX* ctx, void* arg) {
    X509* leaf = X509_STORE_CTX_get0_cert(ctx);
    const std::string& pin = *static_cast<const std::string*>(arg);
    return leaf && Fingerprint(leaf) == pin ? 1 : 0;
}

struct InStream {
    SSL* s = nullptr;
    std::vector<uint8_t> buf;
    int kind = 0;  // 0 unknown, 1 frame, 2 audio
};

struct OutStream {
    SSL* s = nullptr;
    std::vector<uint8_t> bytes;
    size_t sent = 0;
};

}  // namespace

bool LoadOrCreateIdentity(const std::string& dir, Identity* out, std::string* err) {
    std::filesystem::create_directories(dir);
    out->cert_path = dir + "/server-cert.pem";
    out->key_path = dir + "/server-key.pem";
    if (!std::filesystem::exists(out->cert_path) || !std::filesystem::exists(out->key_path)) {
        EVP_PKEY* pk = EVP_EC_gen("P-256");
        X509* x = X509_new();
        if (!pk || !x) {
            *err = "key generation failed: " + SslErrors();
            return false;
        }
        X509_set_version(x, 2);
        unsigned char serial[16];
        RAND_bytes(serial, sizeof(serial));
        serial[0] &= 0x7f;
        BIGNUM* bn = BN_bin2bn(serial, sizeof(serial), nullptr);
        BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(x));
        BN_free(bn);
        X509_gmtime_adj(X509_getm_notBefore(x), -3600);
        X509_gmtime_adj(X509_getm_notAfter(x), 10L * 365 * 24 * 3600);
        X509_set_pubkey(x, pk);
        X509_NAME* name = X509_get_subject_name(x);
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("lattice-hyperdriver"),
                                   -1, -1, 0);
        X509_set_issuer_name(x, name);
        X509_sign(x, pk, EVP_sha256());
        FILE* f = std::fopen(out->key_path.c_str(), "w");
        if (!f) {
            *err = "cannot write " + out->key_path;
            return false;
        }
        chmod(out->key_path.c_str(), 0600);
        PEM_write_PrivateKey(f, pk, nullptr, nullptr, 0, nullptr, nullptr);
        std::fclose(f);
        f = std::fopen(out->cert_path.c_str(), "w");
        PEM_write_X509(f, x);
        std::fclose(f);
        X509_free(x);
        EVP_PKEY_free(pk);
    }
    FILE* f = std::fopen(out->cert_path.c_str(), "r");
    X509* x = f ? PEM_read_X509(f, nullptr, nullptr, nullptr) : nullptr;
    if (f) std::fclose(f);
    if (!x) {
        *err = "cannot read " + out->cert_path;
        return false;
    }
    out->fingerprint = Fingerprint(x);
    X509_free(x);
    return true;
}

std::string LoadOrCreateToken(const std::string& dir) {
    std::filesystem::create_directories(dir);
    const std::string p = dir + "/token";
    std::ifstream in(p);
    std::string t;
    if (in >> t && t.size() >= 16) return t;
    unsigned char b[16];
    RAND_bytes(b, sizeof(b));
    t = Hex(b, sizeof(b));
    std::ofstream(p) << t << "\n";
    chmod(p.c_str(), 0600);
    return t;
}

struct Endpoint::Impl {
    Endpoint* self = nullptr;
    bool server = false;
    int fd = -1, efd = -1, wfd = -1;  // efd/wfd: a self-pipe that wakes the loop (eventfd is Linux-only)
    SSL_CTX* ctx = nullptr;
    SSL* listener = nullptr;
    SSL* conn = nullptr;
    SSL* control = nullptr;
    std::string pin;
    // client: where to (re)dial; with redial on, a lost connection is dialled again every 2 s by the loop thread
    std::string host;
    uint16_t port = 0;
    std::atomic<bool> redial{false};
    std::chrono::steady_clock::time_point next_dial{};
    std::thread th;
    bool Dial(std::string* err);
    void CloseSocket() {
        if (fd >= 0) close(fd);
        fd = -1;
    }
    void Redial() {  // client loop: the connection is gone; try again when due
        if (std::chrono::steady_clock::now() < next_dial) return;
        std::string e;
        if (Dial(&e)) {
            std::lock_guard<std::mutex> g(mu);
            out_lines.clear();  // anything queued while disconnected belongs to the old session
            out_frames.clear();
            audio_out.clear();
            audio_open = audio_end_req = false;
            cv.notify_all();
        } else {
            next_dial = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        }
    }
    std::atomic<bool> stop{false}, close_req{false};

    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::string> out_lines, in_lines;
    std::deque<std::vector<uint8_t>> out_frames;
    std::vector<uint8_t> newest_frame;
    bool have_frame = false;
    std::vector<int16_t> audio_in;  // server: received samples not yet taken
    bool audio_ended = false;
    std::vector<uint8_t> audio_out;  // client: bytes queued for the audio stream
    bool audio_open = false, audio_end_req = false;
    OutStream audio_stream;
    std::string last_error;
    // server: when the current connection last delivered anything; a new connection replaces one that has been
    // silent this long (a client that died without closing), and is turned away otherwise
    std::chrono::steady_clock::time_point last_rx = std::chrono::steady_clock::now();
    static constexpr auto kSilentTakeover = std::chrono::seconds(3);

    std::string ctl_in;
    std::vector<uint8_t> ctl_out;
    size_t ctl_out_sent = 0;
    std::vector<InStream> ins;
    std::vector<OutStream> outs;

    bool OpenWake() {
        int p[2];
        if (pipe(p) != 0) return false;
        for (int x : p) fcntl(x, F_SETFL, fcntl(x, F_GETFL) | O_NONBLOCK);
        efd = p[0], wfd = p[1];
        return true;
    }
    void Wake() {
        const char one = 1;
        (void)!write(wfd, &one, 1);
    }
    void Error(std::string e) {
        std::lock_guard<std::mutex> g(mu);
        last_error = std::move(e);
    }

    void DropConn() {
        for (auto& s : ins) SSL_free(s.s);
        for (auto& s : outs) SSL_free(s.s);
        if (audio_stream.s) SSL_free(audio_stream.s);
        audio_stream = OutStream{};
        ins.clear();
        outs.clear();
        if (control) SSL_free(control);
        control = nullptr;
        if (conn) {
            SSL_shutdown(conn);
            SSL_free(conn);
        }
        conn = nullptr;
        ctl_in.clear();
        ctl_out.clear();
        ctl_out_sent = 0;
        self->connected_ = false;
    }

    bool ConnDead() {
        if (!conn) return true;
        const int sd = SSL_get_shutdown(conn);
        if (sd & SSL_RECEIVED_SHUTDOWN) return true;
        SSL_CONN_CLOSE_INFO info;
        return SSL_get_conn_close_info(conn, &info, sizeof(info)) == 1;
    }

    // returns true if anything moved
    bool PumpConn() {
        bool moved = false;
        SSL_handle_events(conn);
        // incoming streams
        for (;;) {
            SSL* s = SSL_accept_stream(conn, SSL_ACCEPT_STREAM_NO_BLOCK);
            if (!s) break;
            moved = true;
            if (SSL_get_stream_type(s) == SSL_STREAM_TYPE_BIDI && !control) control = s;
            else ins.push_back({s, {}});
        }
        // control: read lines
        if (control) {
            char buf[16384];
            size_t got = 0;
            while (SSL_read_ex(control, buf, sizeof(buf), &got) == 1 && got > 0) {
                moved = true;
                ctl_in.append(buf, got);
                last_rx = std::chrono::steady_clock::now();
            }
            size_t nl;
            while ((nl = ctl_in.find('\n')) != std::string::npos) {
                std::string line = ctl_in.substr(0, nl);
                ctl_in.erase(0, nl + 1);
                std::lock_guard<std::mutex> g(mu);
                in_lines.push_back(std::move(line));
                cv.notify_all();
            }
        }
        // frame streams: read to the end; keep the newest complete one
        for (size_t i = 0; i < ins.size();) {
            InStream& is = ins[i];
            uint8_t buf[65536];
            size_t got = 0;
            bool fin = false;
            for (;;) {
                if (SSL_read_ex(is.s, buf, sizeof(buf), &got) == 1) {
                    is.buf.insert(is.buf.end(), buf, buf + got);
                    moved = true;
                    last_rx = std::chrono::steady_clock::now();
                    continue;
                }
                const int e = SSL_get_error(is.s, 0);
                fin = e == SSL_ERROR_ZERO_RETURN || (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_NONE);
                break;
            }
            if (is.kind == 0 && is.buf.size() >= 4) {
                uint32_t magic;
                std::memcpy(&magic, is.buf.data(), 4);
                is.kind = magic == proto::AudioHeader::kMagic ? 2 : 1;
                if (is.kind == 2) {
                    proto::AudioHeader ah;
                    if (is.buf.size() < proto::AudioHeader::kSize) is.kind = 0;  // wait for the whole header
                    else if (!proto::Unpack(is.buf.data(), is.buf.size(), &ah)) is.kind = 3;  // unsupported: drop
                    else is.buf.erase(is.buf.begin(), is.buf.begin() + proto::AudioHeader::kSize);
                }
            }
            if (is.kind == 2 && is.buf.size() >= 2) {  // audio: hand over whole samples as they arrive
                const size_t n = is.buf.size() / 2;
                {
                    std::lock_guard<std::mutex> g(mu);
                    const size_t at = audio_in.size();
                    audio_in.resize(at + n);
                    std::memcpy(audio_in.data() + at, is.buf.data(), n * 2);
                    cv.notify_all();
                }
                is.buf.erase(is.buf.begin(), is.buf.begin() + static_cast<long>(n * 2));
            }
            if (is.kind >= 2 && fin) {
                std::lock_guard<std::mutex> g(mu);
                if (is.kind == 2) audio_ended = true;
                cv.notify_all();
            }
            if (fin && is.kind >= 2) {
                SSL_free(is.s);
                ins.erase(ins.begin() + static_cast<long>(i));
                moved = true;
                continue;
            }
            if (fin) {
                if (SSL_get_error(is.s, 0) == SSL_ERROR_ZERO_RETURN || !is.buf.empty()) {
                    std::lock_guard<std::mutex> g(mu);
                    newest_frame = std::move(is.buf);
                    have_frame = true;
                    cv.notify_all();
                }
                SSL_free(is.s);
                ins.erase(ins.begin() + static_cast<long>(i));
                moved = true;
            } else {
                ++i;
            }
        }
        // outgoing control
        {
            std::lock_guard<std::mutex> g(mu);
            while (!out_lines.empty()) {
                ctl_out.insert(ctl_out.end(), out_lines.front().begin(), out_lines.front().end());
                ctl_out.push_back('\n');
                out_lines.pop_front();
            }
            while (!out_frames.empty()) {
                SSL* s = SSL_new_stream(conn, SSL_STREAM_FLAG_UNI);
                if (!s) break;
                outs.push_back({s, std::move(out_frames.front()), 0});
                out_frames.pop_front();
            }
        }
        if (control && ctl_out_sent < ctl_out.size()) {
            size_t w = 0;
            if (SSL_write_ex(control, ctl_out.data() + ctl_out_sent, ctl_out.size() - ctl_out_sent, &w) == 1 && w > 0) {
                ctl_out_sent += w;
                moved = true;
            }
            if (ctl_out_sent == ctl_out.size()) {
                ctl_out.clear();
                ctl_out_sent = 0;
            }
        }
        {  // the microphone's stream
            std::vector<uint8_t> more;
            bool end = false;
            {
                std::lock_guard<std::mutex> g(mu);
                more.swap(audio_out);
                end = audio_end_req;
                audio_end_req = false;
            }
            if (!more.empty() && !audio_stream.s) {
                audio_stream.s = SSL_new_stream(conn, SSL_STREAM_FLAG_UNI);
                proto::AudioHeader ah;
                audio_stream.bytes.resize(proto::AudioHeader::kSize);
                proto::Pack(ah, audio_stream.bytes.data());
                audio_stream.sent = 0;
            }
            if (audio_stream.s) {
                audio_stream.bytes.insert(audio_stream.bytes.end(), more.begin(), more.end());
                size_t w = 0;
                if (audio_stream.sent < audio_stream.bytes.size() &&
                    SSL_write_ex(audio_stream.s, audio_stream.bytes.data() + audio_stream.sent,
                                 audio_stream.bytes.size() - audio_stream.sent, &w) == 1) {
                    audio_stream.sent += w;
                    moved = true;
                }
                if (audio_stream.sent == audio_stream.bytes.size()) {
                    audio_stream.bytes.clear();
                    audio_stream.sent = 0;
                    if (end) {
                        SSL_stream_conclude(audio_stream.s, 0);
                        SSL_free(audio_stream.s);
                        audio_stream.s = nullptr;
                    }
                } else if (end) {
                    std::lock_guard<std::mutex> g(mu);
                    audio_end_req = true;  // finish sending first
                }
            }
        }
        for (size_t i = 0; i < outs.size();) {
            OutStream& os = outs[i];
            size_t w = 0;
            if (SSL_write_ex2(os.s, os.bytes.data() + os.sent, os.bytes.size() - os.sent, SSL_WRITE_FLAG_CONCLUDE, &w) == 1)
                os.sent += w, moved = true;
            if (os.sent == os.bytes.size()) {
                SSL_free(os.s);
                outs.erase(outs.begin() + static_cast<long>(i));
            } else {
                ++i;
            }
        }
        return moved;
    }

    void Loop() {
        while (!stop) {
            if (server) {
                SSL_handle_events(listener);
                SSL* c = SSL_accept_connection(listener, SSL_ACCEPT_CONNECTION_NO_BLOCK);
                if (c && conn) {
                    if (std::chrono::steady_clock::now() - last_rx > kSilentTakeover) {
                        DropConn();  // the old client is gone without closing: the new one takes over
                    } else {
                        SSL_shutdown(c);  // one session at a time, and the current one is alive
                        SSL_free(c);
                        c = nullptr;
                    }
                }
                if (c) {
                    last_rx = std::chrono::steady_clock::now();
                    conn = c;
                    SSL_set_blocking_mode(conn, 0);
                    SSL_set_incoming_stream_policy(conn, SSL_INCOMING_STREAM_POLICY_ACCEPT, 0);
                    {
                        std::lock_guard<std::mutex> g(mu);
                        out_lines.clear();
                        in_lines.clear();
                        have_frame = false;
                    }
                    ++self->generation_;
                    self->connected_ = true;
                }
            }
            bool moved = false;
            if (conn && close_req.exchange(false)) {
                PumpConn();  // flush what is queued
                DropConn();
                std::lock_guard<std::mutex> g(mu);
                in_lines.clear();
                have_frame = false;
                cv.notify_all();
                if (!server) break;  // the client asked to close: no redial
                continue;
            }
            if (conn) {
                moved = PumpConn();
                if (ConnDead()) {
                    DropConn();
                    std::lock_guard<std::mutex> g(mu);
                    cv.notify_all();
                    if (!server && !redial) break;
                    if (!server) CloseSocket(), next_dial = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                    continue;
                }
            }
            if (!server && !conn) {  // client with redial on, between connections
                Redial();
                if (!conn) {
                    std::unique_lock<std::mutex> lk(mu);
                    cv.wait_for(lk, std::chrono::milliseconds(50));
                }
                continue;
            }
            if (moved) continue;
            // sleep until the socket, a local send, or the QUIC timer
            timeval tv{0, 2000};
            int inf = 1;
            SSL* timer = conn ? conn : listener;
            if (timer && SSL_get_event_timeout(timer, &tv, &inf) == 1 && !inf) {
            } else {
                tv = {0, 2000};
            }
            int ms = static_cast<int>(tv.tv_sec * 1000 + tv.tv_usec / 1000);
            ms = std::min(ms, 5);
            pollfd p[2] = {{fd, POLLIN, 0}, {efd, POLLIN, 0}};
            if (poll(p, 2, ms) > 0 && (p[1].revents & POLLIN)) {
                char v[64];
                while (read(efd, v, sizeof(v)) > 0) {
                }
            }
        }
    }
};

Endpoint::Endpoint() : impl_(std::make_unique<Impl>()) { impl_->self = this; }

Endpoint::~Endpoint() {
    impl_->stop = true;
    impl_->Wake();
    if (impl_->th.joinable()) impl_->th.join();
    impl_->DropConn();
    if (impl_->listener) SSL_free(impl_->listener);
    if (impl_->ctx) SSL_CTX_free(impl_->ctx);
    if (impl_->fd >= 0) close(impl_->fd);
    if (impl_->efd >= 0) close(impl_->efd);
    if (impl_->wfd >= 0) close(impl_->wfd);
}

std::unique_ptr<Endpoint> Endpoint::Server(uint16_t port, const Identity& id, std::string* err) {
    std::unique_ptr<Endpoint> e(new Endpoint());
    Impl& I = *e->impl_;
    I.server = true;
    if (!I.OpenWake()) {
        *err = "pipe failed";
        return nullptr;
    }
    I.fd = socket(AF_INET6, SOCK_DGRAM, 0);
    int no = 0;
    setsockopt(I.fd, IPPROTO_IPV6, IPV6_V6ONLY, &no, sizeof(no));
    sockaddr_in6 a{};
    a.sin6_family = AF_INET6;
    a.sin6_port = htons(port);
    a.sin6_addr = in6addr_any;
    if (bind(I.fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        *err = "bind UDP port " + std::to_string(port) + ": " + std::strerror(errno);
        return nullptr;
    }
    fcntl(I.fd, F_SETFL, O_NONBLOCK);
    I.ctx = SSL_CTX_new(OSSL_QUIC_server_method());
    if (!I.ctx || SSL_CTX_use_certificate_chain_file(I.ctx, id.cert_path.c_str()) != 1 ||
        SSL_CTX_use_PrivateKey_file(I.ctx, id.key_path.c_str(), SSL_FILETYPE_PEM) != 1) {
        *err = "server TLS context: " + SslErrors();
        return nullptr;
    }
    SSL_CTX_set_alpn_select_cb(I.ctx, AlpnSelect, nullptr);
    I.listener = SSL_new_listener(I.ctx, 0);
    if (!I.listener || SSL_set_fd(I.listener, I.fd) != 1) {
        *err = "QUIC listener: " + SslErrors();
        return nullptr;
    }
    SSL_set_blocking_mode(I.listener, 0);
    if (SSL_listen(I.listener) != 1) {
        *err = "QUIC listen: " + SslErrors();
        return nullptr;
    }
    I.th = std::thread([&I]() { I.Loop(); });
    return e;
}

bool Endpoint::Impl::Dial(std::string* err) {
    Impl& I = *this;
    addrinfo hints{}, *res = nullptr;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
        *err = "cannot resolve " + host;
        return false;
    }
    I.fd = socket(res->ai_family, SOCK_DGRAM, 0);
    if (connect(I.fd, res->ai_addr, res->ai_addrlen) != 0) {
        freeaddrinfo(res);
        *err = std::string("connect: ") + std::strerror(errno);
        CloseSocket();
        return false;
    }
    BIO_ADDR* peer = BIO_ADDR_new();
    if (res->ai_family == AF_INET) {
        auto* s4 = reinterpret_cast<sockaddr_in*>(res->ai_addr);
        BIO_ADDR_rawmake(peer, AF_INET, &s4->sin_addr, sizeof(s4->sin_addr), s4->sin_port);
    } else {
        auto* s6 = reinterpret_cast<sockaddr_in6*>(res->ai_addr);
        BIO_ADDR_rawmake(peer, AF_INET6, &s6->sin6_addr, sizeof(s6->sin6_addr), s6->sin6_port);
    }
    freeaddrinfo(res);
    fcntl(I.fd, F_SETFL, O_NONBLOCK);
    if (!I.ctx) {
        I.ctx = SSL_CTX_new(OSSL_QUIC_client_method());
        SSL_CTX_set_verify(I.ctx, SSL_VERIFY_PEER, nullptr);
        SSL_CTX_set_cert_verify_callback(I.ctx, PinCheck, &I.pin);
    }
    I.conn = SSL_new(I.ctx);
    unsigned char alpn[64];
    alpn[0] = static_cast<unsigned char>(std::strlen(proto::kAlpn));
    std::memcpy(alpn + 1, proto::kAlpn, alpn[0]);
    SSL_set_alpn_protos(I.conn, alpn, alpn[0] + 1);
    SSL_set_tlsext_host_name(I.conn, host.c_str());
    SSL_set_fd(I.conn, I.fd);
    SSL_set1_initial_peer_addr(I.conn, peer);
    BIO_ADDR_free(peer);
    SSL_set_blocking_mode(I.conn, 0);
    // handshake (up to 5 s)
    for (int i = 0; i < 2500; ++i) {
        const int r = SSL_connect(I.conn);
        if (r == 1) break;
        const int ec = SSL_get_error(I.conn, r);
        if (ec != SSL_ERROR_WANT_READ && ec != SSL_ERROR_WANT_WRITE) {
            *err = "QUIC handshake: " + SslErrors();
            DropConn();
            CloseSocket();
            return false;
        }
        pollfd p{I.fd, POLLIN, 0};
        poll(&p, 1, 2);
        SSL_handle_events(I.conn);
        if (i == 2499 || stop) {
            *err = stop ? "stopped" : "QUIC handshake timed out";
            DropConn();
            CloseSocket();
            return false;
        }
    }
    SSL_set_default_stream_mode(I.conn, SSL_DEFAULT_STREAM_MODE_NONE);
    I.control = SSL_new_stream(I.conn, 0);
    if (!I.control) {
        *err = "control stream: " + SslErrors();
        DropConn();
        CloseSocket();
        return false;
    }
    ++self->generation_;
    self->connected_ = true;
    return true;
}

std::unique_ptr<Endpoint> Endpoint::Client(const std::string& host, uint16_t port, const std::string& pin,
                                           std::string* err) {
    std::unique_ptr<Endpoint> e(new Endpoint());
    Impl& I = *e->impl_;
    I.pin = pin;
    I.host = host;
    I.port = port;
    if (!I.OpenWake()) {
        *err = "pipe failed";
        return nullptr;
    }
    if (!I.Dial(err)) return nullptr;
    I.th = std::thread([&I]() { I.Loop(); });
    return e;
}

void Endpoint::SetRedial(bool on) { impl_->redial = on; }

void Endpoint::Send(std::string line) {
    {
        std::lock_guard<std::mutex> g(impl_->mu);
        impl_->out_lines.push_back(std::move(line));
    }
    impl_->Wake();
}

void Endpoint::SendFrame(std::vector<uint8_t> bytes) {
    {
        std::lock_guard<std::mutex> g(impl_->mu);
        // a frame not yet on the wire is stale once a newer one exists
        impl_->out_frames.clear();
        impl_->out_frames.push_back(std::move(bytes));
    }
    impl_->Wake();
}

bool Endpoint::PopLine(std::string* line) {
    std::lock_guard<std::mutex> g(impl_->mu);
    if (impl_->in_lines.empty()) return false;
    *line = std::move(impl_->in_lines.front());
    impl_->in_lines.pop_front();
    return true;
}

bool Endpoint::TakeFrame(std::vector<uint8_t>* bytes) {
    std::lock_guard<std::mutex> g(impl_->mu);
    if (!impl_->have_frame) return false;
    *bytes = std::move(impl_->newest_frame);
    impl_->have_frame = false;
    return true;
}

void Endpoint::Wait(int timeout_ms) {
    std::unique_lock<std::mutex> g(impl_->mu);
    impl_->cv.wait_for(g, std::chrono::milliseconds(timeout_ms), [&]() {
        return !impl_->in_lines.empty() || impl_->have_frame || !impl_->audio_in.empty() || impl_->audio_ended ||
               !connected_.load();
    });
}

void Endpoint::SendAudio(const int16_t* samples, size_t n) {
    if (!connected_) return;  // no backlog of speech from while the connection was down
    {
        std::lock_guard<std::mutex> g(impl_->mu);
        const auto* b = reinterpret_cast<const uint8_t*>(samples);
        impl_->audio_out.insert(impl_->audio_out.end(), b, b + n * 2);
    }
    impl_->Wake();
}

void Endpoint::EndAudio() {
    {
        std::lock_guard<std::mutex> g(impl_->mu);
        impl_->audio_end_req = true;
    }
    impl_->Wake();
}

bool Endpoint::TakeAudio(std::vector<int16_t>* samples, bool* ended) {
    std::lock_guard<std::mutex> g(impl_->mu);
    *ended = impl_->audio_ended;
    impl_->audio_ended = false;
    if (impl_->audio_in.empty() && !*ended) return false;
    samples->swap(impl_->audio_in);
    impl_->audio_in.clear();
    return true;
}

void Endpoint::CloseConnection() {
    impl_->close_req = true;
    impl_->Wake();
}

std::string Endpoint::LastError() const {
    std::lock_guard<std::mutex> g(impl_->mu);
    return impl_->last_error;
}

}  // namespace hd::net
