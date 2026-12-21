/* SPDX-License-Identifier: MIT */
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

struct QuoteCacheSlot {
    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 22;
    int32_t h = 24;
    bool valid = false;
};

// Cache of today's (offset 0) quote poster, one entry per theme, kept in
// PSRAM on the device so the quote still shows when the station is down.
bool quote_cache_has(int offset, const std::string &theme);
bool quote_cache_load(int offset, const std::string &theme, uint8_t *dest, size_t size,
                      QuoteCacheSlot &slot);
void quote_cache_save(int offset, const std::string &theme, const uint8_t *data, size_t size,
                      const QuoteCacheSlot &slot);
