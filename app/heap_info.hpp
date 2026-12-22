/* SPDX-License-Identifier: MIT */
#pragma once
// Heap watermarks for log lines. The simulator has no esp_heap_caps, so the
// numbers are zero there; the device build reports the real ones.
#include <cstdint>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"

inline uint32_t heap_internal_free() {
    return static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}
inline uint32_t heap_internal_largest() {
    return static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}
inline uint32_t heap_psram_free() {
    return static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
#else
inline uint32_t heap_internal_free() { return 0; }
inline uint32_t heap_internal_largest() { return 0; }
inline uint32_t heap_psram_free() { return 0; }
#endif
