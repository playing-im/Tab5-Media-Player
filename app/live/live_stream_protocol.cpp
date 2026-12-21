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

static void write_u16(uint8_t *p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value >> 8);
    p[1] = static_cast<uint8_t>(value);
}

static void write_u32(uint8_t *p, uint32_t value) {
    p[0] = static_cast<uint8_t>(value >> 24);
    p[1] = static_cast<uint8_t>(value >> 16);
    p[2] = static_cast<uint8_t>(value >> 8);
    p[3] = static_cast<uint8_t>(value);
}

static void write_u64(uint8_t *p, uint64_t value) {
    write_u32(p, static_cast<uint32_t>(value >> 32));
    write_u32(p + 4, static_cast<uint32_t>(value));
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

bool encode_header(const PacketHeader &header, uint8_t *bytes) {
    static constexpr uint8_t kMagic[4] = { 'T', '5', 'M', '1' };
    if (!bytes) return false;
    std::memcpy(bytes, kMagic, sizeof(kMagic));
    bytes[4] = static_cast<uint8_t>(header.kind);
    bytes[5] = header.flags;
    write_u16(bytes + 6, header.reserved);
    write_u32(bytes + 8, header.sequence);
    write_u64(bytes + 12, header.pts_us);
    write_u32(bytes + 20, header.payload_bytes);
    write_u32(bytes + 24, header.width);
    write_u32(bytes + 28, header.height);
    write_u32(bytes + 32, header.format);
    return true;
}

}  // namespace live_stream
