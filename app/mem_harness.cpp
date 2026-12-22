/* SPDX-License-Identifier: MIT */
// Harness `mem` command: report heap watermarks for leak/soak checks
// (tools/memleak_check.py drives the screen cycles and asserts the slope).
#include "sdkconfig.h"
#include "harness.h"

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"

namespace {
bool mem_cmd(int argc, const char *const *argv, void *) {
    (void)argc;
    (void)argv;
    harness_reply("OK mem int_free=%u int_largest=%u int_min=%u psram_free=%u psram_largest=%u",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    return true;
}
}  // namespace
#endif

extern "C" void mem_register_harness() {
#if defined(ESP_PLATFORM)
    harness_register("mem", mem_cmd, nullptr);
#endif
}
