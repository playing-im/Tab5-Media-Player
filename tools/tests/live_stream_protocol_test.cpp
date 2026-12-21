/* SPDX-License-Identifier: MIT */

#include "live/live_stream_protocol.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <limits>

using live_stream::Clock;
using live_stream::PacketHeader;
using live_stream::PacketKind;

static void put32(uint8_t *p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value >> 24);
    p[1] = static_cast<uint8_t>(value >> 16);
    p[2] = static_cast<uint8_t>(value >> 8);
    p[3] = static_cast<uint8_t>(value);
}

static void test_header() {
    uint8_t bytes[live_stream::kHeaderBytes] = { 'T', '5', 'M', '1', 2, 0xa5, 0x12, 0x34 };
    put32(bytes + 8, 0x01020304);
    put32(bytes + 12, 0x01020304);
    put32(bytes + 16, 0x05060708);
    put32(bytes + 20, 4096);
    put32(bytes + 24, 1280);
    put32(bytes + 28, 720);
    put32(bytes + 32, 30);

    PacketHeader header;
    assert(live_stream::parse_header(bytes, &header));
    assert(header.kind == PacketKind::VideoMjpeg);
    assert(header.flags == 0xa5);
    assert(header.reserved == 0x1234);
    assert(header.sequence == 0x01020304);
    assert(header.pts_us == 0x0102030405060708ULL);
    assert(header.payload_bytes == 4096);
    assert(header.width == 1280);
    assert(header.height == 720);
    assert(header.format == 30);

    bytes[2] = 'X';
    assert(!live_stream::parse_header(bytes, &header));

    PacketHeader out = {};
    out.kind = PacketKind::StreamPause;
    out.sequence = 7;
    uint8_t encoded[live_stream::kHeaderBytes] = {};
    assert(live_stream::encode_header(out, encoded));
    PacketHeader roundtrip;
    assert(live_stream::parse_header(encoded, &roundtrip));
    assert(roundtrip.kind == PacketKind::StreamPause);
    assert(roundtrip.sequence == 7);
}

static void test_clock() {
    // The clock anchors on the first packet it sees: the due time of every
    // later packet is that anchor plus the initial delay plus the distance
    // from the first packet's PTS. The delay itself is a tuning knob, so the
    // expectations follow it instead of hard-coding a number that goes stale
    // the moment somebody changes it.
    const int64_t delay = live_stream::kInitialDelayUs;
    Clock clock;
    assert(clock.due_us(5000000, 1000000) == 1000000 + delay);
    assert(clock.due_us(5033333, 1010000) == 1000000 + delay + 33333);
    assert(clock.due_us(4990000, 1020000) == 1000000 + delay - 10000);

    clock.reset();
    assert(clock.due_us(9000000, 2000000) == 2000000 + delay);
    // The anchor sticks: a late packet does not move the schedule.
    assert(clock.due_us(9000000, 3000000) == 2000000 + delay);

    clock.reset();
    const int64_t due = clock.due_us(0, 100);
    const int64_t saturated = clock.due_us(std::numeric_limits<uint64_t>::max(), 100);
    assert(saturated == std::numeric_limits<int64_t>::max());
    assert(due == 100 + delay);
}

int main() {
    static_assert(live_stream::kHeaderBytes == 36);
    static_assert(live_stream::kMaxPayloadBytes == 4 * 1024 * 1024);
    static_assert(static_cast<uint8_t>(PacketKind::SessionStart) == 1);
    static_assert(static_cast<uint8_t>(PacketKind::VideoMjpeg) == 2);
    static_assert(static_cast<uint8_t>(PacketKind::AudioPcmS16le) == 3);
    static_assert(static_cast<uint8_t>(PacketKind::SessionEnd) == 4);
    static_assert(static_cast<uint8_t>(PacketKind::SessionError) == 5);
    static_assert(static_cast<uint8_t>(PacketKind::StreamPause) == 6);
    static_assert(static_cast<uint8_t>(PacketKind::StreamResume) == 7);
    static_assert(live_stream::kPcmSampleRate == 48000);
    static_assert(live_stream::kPcmChannels == 2);
    static_assert(live_stream::kPcmBits == 16);

    test_header();
    test_clock();
    std::puts("live stream protocol tests passed");
    return 0;
}
