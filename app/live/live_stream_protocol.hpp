/* SPDX-License-Identifier: MIT */

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace live_stream {

inline constexpr uint16_t kPort = 5088;
inline constexpr std::size_t kHeaderBytes = 36;
inline constexpr std::size_t kMaxPayloadBytes = 4 * 1024 * 1024;
inline constexpr int64_t kInitialDelayUs = 400000;

/* Reserved for the PCM phase; video-only receivers discard these packets. */
inline constexpr uint32_t kPcmSampleRate = 48000;
inline constexpr uint8_t kPcmChannels = 2;
inline constexpr uint8_t kPcmBits = 16;

/* Session-start flag: video packets carry H.264 access units (Annex-B) on
 * the same packet kind, instead of MJPEG frames. */
inline constexpr uint8_t kSessionFlagH264 = 1;

enum class PacketKind : uint8_t {
    SessionStart = 1,
    VideoMjpeg = 2,
    AudioPcmS16le = 3,
    SessionEnd = 4,
    SessionError = 5,
    StreamPause = 6,
    StreamResume = 7,
};

struct PacketHeader {
    PacketKind kind = static_cast<PacketKind>(0);
    uint8_t flags = 0;
    uint16_t reserved = 0;
    uint32_t sequence = 0;
    uint64_t pts_us = 0;
    uint32_t payload_bytes = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t format = 0;
};

bool parse_header(const uint8_t *bytes, PacketHeader *header);
bool encode_header(const PacketHeader &header, uint8_t *bytes);

inline int64_t saturating_add(int64_t a, int64_t b) {
    if (b > 0 && a > std::numeric_limits<int64_t>::max() - b) {
        return std::numeric_limits<int64_t>::max();
    }
    if (b < 0 && a < std::numeric_limits<int64_t>::min() - b) {
        return std::numeric_limits<int64_t>::min();
    }
    return a + b;
}

class Clock {
public:
    void reset() { anchored_ = false; }

    int64_t due_us(uint64_t pts_us, int64_t now_us) {
        if (!anchored_) {
            anchored_ = true;
            anchor_us_ = now_us;
            first_pts_us_ = pts_us;
        }
        const bool after = pts_us >= first_pts_us_;
        const uint64_t magnitude = after ? pts_us - first_pts_us_ : first_pts_us_ - pts_us;
        constexpr uint64_t kMaxMagnitude =
            static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1;
        int64_t delta;
        if (after) {
            delta = magnitude > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                        ? std::numeric_limits<int64_t>::max()
                        : static_cast<int64_t>(magnitude);
        } else if (magnitude >= kMaxMagnitude) {
            delta = std::numeric_limits<int64_t>::min();
        } else {
            delta = -static_cast<int64_t>(magnitude);
        }
        return saturating_add(anchor_us_, saturating_add(kInitialDelayUs, delta));
    }

private:
    bool anchored_ = false;
    int64_t anchor_us_ = 0;
    uint64_t first_pts_us_ = 0;
};

}  // namespace live_stream
