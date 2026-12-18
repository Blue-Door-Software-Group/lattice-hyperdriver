#include "session/recorder.h"

#include <chrono>
#include <ctime>
#include <filesystem>

namespace hd {

namespace fs = std::filesystem;

std::string Recorder::DefaultRoot() {
    const char* d = std::getenv("XDG_DATA_HOME");
    const char* h = std::getenv("HOME");
#ifdef __APPLE__
    (void)d;
    const std::string base = std::string(h ? h : ".") + "/Library/Application Support";
#else
    const std::string base = d && *d ? std::string(d) : std::string(h ? h : ".") + "/.local/share";
#endif
    return base + "/lattice-hyperdriver/recordings";
}

int Recorder::Prune(const std::string& root, double retention_days) {
    if (retention_days <= 0) return 0;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return 0;
    const auto limit = fs::file_time_type::clock::now() -
                       std::chrono::duration_cast<fs::file_time_type::duration>(
                           std::chrono::duration<double>(retention_days * 86400.0));
    int n = 0;
    for (const auto& e : fs::directory_iterator(root, ec)) {
        if (!e.is_directory(ec)) continue;
        const auto ev = e.path() / "events.jsonl";
        const auto t = fs::exists(ev, ec) ? fs::last_write_time(ev, ec) : e.last_write_time(ec);
        if (!ec && t < limit) {
            fs::remove_all(e.path(), ec);
            n += !ec;
        }
    }
    return n;
}

bool Recorder::Open(const std::string& root, std::string* err) {
    std::lock_guard<std::mutex> g(mu_);
    const std::time_t now = std::time(nullptr);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    dir_ = root + "/" + stamp;
    std::error_code ec;
    fs::create_directories(dir_ + "/frames", ec);
    if (ec) {
        *err = "cannot create " + dir_ + ": " + ec.message();
        return false;
    }
    fs::permissions(root, fs::perms::owner_all, fs::perm_options::replace, ec);  // screens are private
    events_.open(dir_ + "/events.jsonl");
    if (!events_) {
        *err = "cannot write " + dir_ + "/events.jsonl";
        return false;
    }
    return true;
}

void Recorder::Frame(uint64_t id, int64_t t_us, const std::vector<uint8_t>& jpeg) {
    std::lock_guard<std::mutex> g(mu_);
    if (!events_.is_open()) return;
    std::ofstream(dir_ + "/frames/" + std::to_string(id) + ".jpg", std::ios::binary)
        .write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
    events_ << nlohmann::ordered_json{{"t_us", t_us}, {"kind", "frame"}, {"id", id}, {"bytes", jpeg.size()}}.dump()
            << "\n";
}

void Recorder::Event(int64_t t_us, const std::string& kind, nlohmann::ordered_json data) {
    std::lock_guard<std::mutex> g(mu_);
    if (!events_.is_open()) return;
    nlohmann::ordered_json j{{"t_us", t_us}, {"kind", kind}};
    for (auto& [k, v] : data.items()) j[k] = v;
    events_ << j.dump() << "\n";
    events_.flush();
}

void Recorder::Close() {
    std::lock_guard<std::mutex> g(mu_);
    if (events_.is_open()) events_.close();
}

}  // namespace hd
