#pragma once

// Hyperdriver client <-> backend protocol, version 1 (header-only; shared by the Lattice server and the client).
// The specification is README.md beside this file.

#include <cstdint>
#include <cstring>

namespace hd::proto {

constexpr int kVersion = 1;
constexpr char kAlpn[] = "hyperdriver/1";
constexpr uint16_t kDefaultPort = 47800;

enum class FrameFormat : uint8_t { kJpeg = 1, kRgb = 2 };

// Each frame travels on its own unidirectional stream: a 48-byte header, then payload_bytes of payload.
struct FrameHeader {
    static constexpr uint32_t kMagic = 0x52464448;  // "HDFR"
    static constexpr size_t kSize = 48;
    uint16_t version = kVersion;
    uint16_t flags = 0;            // bit 0: same pixels as the previous frame (no payload follows)
    uint64_t frame_id = 0;         // increasing per session
    int64_t t_capture_us = 0;      // capture time, microseconds since the client's session start
    int32_t cursor_x = -1, cursor_y = -1;  // pointer position in frame pixels (-1: unknown / outside)
    uint16_t width = 0, height = 0;        // the frame as sent (the negotiated size)
    FrameFormat format = FrameFormat::kJpeg;
    uint32_t payload_bytes = 0;
};

namespace detail {
template <typename T>
inline void Put(uint8_t*& p, T v) {
    std::memcpy(p, &v, sizeof(T));  // little-endian hosts only (x86-64, ARM64)
    p += sizeof(T);
}
template <typename T>
inline T Get(const uint8_t*& p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    p += sizeof(T);
    return v;
}
}  // namespace detail

inline void Pack(const FrameHeader& h, uint8_t out[FrameHeader::kSize]) {
    uint8_t* p = out;
    detail::Put<uint32_t>(p, FrameHeader::kMagic);
    detail::Put<uint16_t>(p, h.version);
    detail::Put<uint16_t>(p, h.flags);
    detail::Put<uint64_t>(p, h.frame_id);
    detail::Put<int64_t>(p, h.t_capture_us);
    detail::Put<int32_t>(p, h.cursor_x);
    detail::Put<int32_t>(p, h.cursor_y);
    detail::Put<uint16_t>(p, h.width);
    detail::Put<uint16_t>(p, h.height);
    detail::Put<uint8_t>(p, static_cast<uint8_t>(h.format));
    detail::Put<uint8_t>(p, 0);
    detail::Put<uint16_t>(p, 0);
    detail::Put<uint32_t>(p, h.payload_bytes);
    detail::Put<uint32_t>(p, 0);  // reserved
}

inline bool Unpack(const uint8_t* in, size_t n, FrameHeader* h) {
    if (n < FrameHeader::kSize) return false;
    const uint8_t* p = in;
    if (detail::Get<uint32_t>(p) != FrameHeader::kMagic) return false;
    h->version = detail::Get<uint16_t>(p);
    h->flags = detail::Get<uint16_t>(p);
    h->frame_id = detail::Get<uint64_t>(p);
    h->t_capture_us = detail::Get<int64_t>(p);
    h->cursor_x = detail::Get<int32_t>(p);
    h->cursor_y = detail::Get<int32_t>(p);
    h->width = detail::Get<uint16_t>(p);
    h->height = detail::Get<uint16_t>(p);
    h->format = static_cast<FrameFormat>(detail::Get<uint8_t>(p));
    (void)detail::Get<uint8_t>(p);
    (void)detail::Get<uint16_t>(p);
    h->payload_bytes = detail::Get<uint32_t>(p);
    return h->version == kVersion;
}

// Audio: one client-initiated unidirectional stream per capture session (mic on .. mic off): a 16-byte header, then
// raw PCM until the stream ends.
struct AudioHeader {
    static constexpr uint32_t kMagic = 0x55414448;  // "HDAU"
    static constexpr size_t kSize = 16;
    static constexpr uint16_t kS16Mono = 1;
    uint16_t version = kVersion;
    uint16_t format = kS16Mono;
    uint32_t sample_rate = 16000;
};

inline void Pack(const AudioHeader& h, uint8_t out[AudioHeader::kSize]) {
    uint8_t* p = out;
    detail::Put<uint32_t>(p, AudioHeader::kMagic);
    detail::Put<uint16_t>(p, h.version);
    detail::Put<uint16_t>(p, h.format);
    detail::Put<uint32_t>(p, h.sample_rate);
    detail::Put<uint32_t>(p, 0);
}

inline bool Unpack(const uint8_t* in, size_t n, AudioHeader* h) {
    if (n < AudioHeader::kSize) return false;
    const uint8_t* p = in;
    if (detail::Get<uint32_t>(p) != AudioHeader::kMagic) return false;
    h->version = detail::Get<uint16_t>(p);
    h->format = detail::Get<uint16_t>(p);
    h->sample_rate = detail::Get<uint32_t>(p);
    return h->version == kVersion && h->format == AudioHeader::kS16Mono;
}

}  // namespace hd::proto
