/* SPDX-License-Identifier: MIT */
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace station {
inline constexpr const char *kHost = "192.168.31.242";
inline constexpr uint16_t kPort = 5090;

bool http_call(const char *method, const char *path, const char *body,
               std::string *response);

// GET a binary body directly into a caller-owned buffer (e.g. PSRAM), avoiding
// a large temporary allocation on the internal heap.
bool http_get_binary(const char *path, uint8_t *dest, size_t capacity,
                     size_t *written);

// Stream a GET body chunk by chunk to on_chunk. The callback returns false
// to abort early. timeout_seconds covers the header wait (TTS synthesis can
// take several seconds) and each read.
bool http_stream_binary(const char *path,
                        const std::function<bool(uint8_t *, size_t)> &on_chunk,
                        int timeout_seconds = 10);
}
