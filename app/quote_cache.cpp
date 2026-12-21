/* SPDX-License-Identifier: MIT */
#include "quote_cache.hpp"

#include <cstdlib>
#include <cstring>
#include <mutex>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

namespace {
constexpr size_t kExpected = static_cast<size_t>(1280) * 720 * 2;

struct Entry {
    uint8_t *data = nullptr;
    QuoteCacheSlot slot;
    bool valid = false;
};

Entry g_entries[2];
std::mutex g_lock;

int theme_index(const std::string &theme) { return theme == "dark" ? 1 : 0; }

uint8_t *alloc_bytes(size_t size) {
#ifdef ESP_PLATFORM
    return static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
    return static_cast<uint8_t *>(std::malloc(size));
#endif
}
}  // namespace

bool quote_cache_has(int offset, const std::string &theme) {
    if (offset != 0) return false;
    std::lock_guard<std::mutex> guard(g_lock);
    const Entry &entry = g_entries[theme_index(theme)];
    return entry.valid && entry.data != nullptr;
}

bool quote_cache_load(int offset, const std::string &theme, uint8_t *dest, size_t size,
                      QuoteCacheSlot &slot) {
    if (offset != 0 || !dest || size != kExpected) return false;
    std::lock_guard<std::mutex> guard(g_lock);
    const Entry &entry = g_entries[theme_index(theme)];
    if (!entry.valid || !entry.data) return false;
    std::memcpy(dest, entry.data, kExpected);
    slot = entry.slot;
    return true;
}

void quote_cache_save(int offset, const std::string &theme, const uint8_t *data, size_t size,
                      const QuoteCacheSlot &slot) {
    if (offset != 0 || !data || size != kExpected) return;
    std::lock_guard<std::mutex> guard(g_lock);
    Entry &entry = g_entries[theme_index(theme)];
    if (!entry.data) entry.data = alloc_bytes(kExpected);
    if (!entry.data) return;
    std::memcpy(entry.data, data, kExpected);
    entry.slot = slot;
    entry.valid = true;
}
