/* SPDX-License-Identifier: MIT */
#pragma once
#include <cstddef>
#include <cstdint>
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
}
