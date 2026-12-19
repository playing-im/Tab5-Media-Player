/* SPDX-License-Identifier: MIT */

#include "live_stream_protocol.hpp"

#include <cstring>

namespace live_stream {

static uint16_t read_u16(const uint8_t *p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

static uint32_t read_u32(const uint8_t *p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

static uint64_t read_u64(const uint8_t *p) {
    return (static_cast<uint64_t>(read_u32(p)) << 32) | read_u32(p + 4);
}

bool parse_header(const uint8_t *bytes, PacketHeader *header) {
    static constexpr uint8_t kMagic[4] = { 'T', '5', 'M', '1' };
    if (!bytes || !header || std::memcmp(bytes, kMagic, sizeof(kMagic)) != 0) return false;
    header->kind = static_cast<PacketKind>(bytes[4]);
    header->flags = bytes[5];
    header->reserved = read_u16(bytes + 6);
    header->sequence = read_u32(bytes + 8);
    header->pts_us = read_u64(bytes + 12);
    header->payload_bytes = read_u32(bytes + 20);
    header->width = read_u32(bytes + 24);
    header->height = read_u32(bytes + 28);
    header->format = read_u32(bytes + 32);
    return true;
}

}  // namespace live_stream
