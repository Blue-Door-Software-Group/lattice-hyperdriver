#pragma once

// Diagnostics recording on the controlled computer (PRD FR-C-70, NFR-S-03): every frame exactly as sent (JPEG, with
// privacy masks already applied) and one JSON line per event (actions and their results, confirmations, user
// overrides, transcripts, geometry, timings). Local only; on by default, switchable per session; old sessions are
// removed after the retention period.
//
//   <root>/<YYYYmmdd-HHMMSS>/events.jsonl
//   <root>/<YYYYmmdd-HHMMSS>/frames/<frame id>.jpg

#include <cstdint>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace hd {

class Recorder {
public:
    static std::string DefaultRoot();  // ~/.local/share/lattice-hyperdriver/recordings
    // Removes session folders older than retention_days (<= 0: keep all). Returns how many were removed.
    // Then removes the oldest sessions until the rest take at most max_bytes (0: no limit).
    static int Prune(const std::string& root, double retention_days, uint64_t max_bytes = 0);
    // A session keeps frames up to max_bytes, and while the disk has min_free_bytes free (events go on).
    void SetFrameLimits(uint64_t max_bytes, uint64_t min_free_bytes) { max_bytes_ = max_bytes, min_free_ = min_free_bytes; }

    bool Open(const std::string& root, std::string* err);  // a new session folder under root
    [[nodiscard]] bool IsOpen() const { return events_.is_open(); }
    [[nodiscard]] const std::string& Dir() const { return dir_; }
    void Frame(uint64_t id, int64_t t_us, const std::vector<uint8_t>& jpeg);
    void Event(int64_t t_us, const std::string& kind, nlohmann::ordered_json data);
    void Close();

private:
    std::mutex mu_;
    std::string dir_;
    std::ofstream events_;
    uint64_t max_bytes_ = 0, min_free_ = 0, bytes_ = 0;
    int frames_ = 0;
    bool frames_off_ = false;
};

}  // namespace hd
