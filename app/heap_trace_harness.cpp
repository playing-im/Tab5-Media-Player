/* SPDX-License-Identifier: MIT */
// Optional leak-hunting harness command, only built with standalone heap
// tracing (see docs/memory.md): enable CONFIG_HEAP_TRACING_STANDALONE,
// CONFIG_ESP_SYSTEM_USE_FRAME_POINTER and CONFIG_HEAP_TRACING_STACK_DEPTH.
//   heaptrace start
//   heaptrace stop [internal|psram|all]   -> dump live (leaked) allocations
#include "sdkconfig.h"
#include "harness.h"

#if defined(ESP_PLATFORM) && CONFIG_HEAP_TRACING_STANDALONE
#include "esp_heap_caps.h"
#include "esp_heap_trace.h"

#include <cstring>

namespace {
constexpr size_t kRecords = 6000;
heap_trace_record_t *s_records = nullptr;

bool cmd(int argc, const char *const *argv, void *) {
    if (argc < 2) {
        harness_reply("ERR heaptrace start|stop [internal|psram|all]");
        return true;
    }
    if (std::strcmp(argv[1], "start") == 0) {
        if (!s_records) {
            s_records = static_cast<heap_trace_record_t *>(
                heap_caps_malloc(kRecords * sizeof(heap_trace_record_t),
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
        if (!s_records) {
            harness_reply("ERR heaptrace buffer");
            return true;
        }
        esp_err_t e = heap_trace_init_standalone(s_records, kRecords);
        if (e == ESP_OK) e = heap_trace_start(HEAP_TRACE_LEAKS);
        harness_reply("OK heaptrace start %d", (int)e);
        return true;
    }
    if (std::strcmp(argv[1], "stop") == 0) {
        esp_err_t e = heap_trace_stop();
        heap_trace_summary_t sum = {};
        heap_trace_summary(&sum);
        harness_reply("OK heaptrace stop %d allocs=%u frees=%u count=%u overflow=%u",
                      (int)e, (unsigned)sum.total_allocations, (unsigned)sum.total_frees,
                      (unsigned)sum.count, (unsigned)sum.has_overflowed);
        if (argc >= 3 && std::strcmp(argv[2], "internal") == 0) {
            heap_trace_dump_caps(MALLOC_CAP_INTERNAL);
        } else if (argc >= 3 && std::strcmp(argv[2], "psram") == 0) {
            heap_trace_dump_caps(MALLOC_CAP_SPIRAM);
        } else {
            heap_trace_dump();
        }
        return true;
    }
    harness_reply("ERR heaptrace start|stop [internal|psram|all]");
    return true;
}
}  // namespace
#endif

extern "C" void heap_trace_register_harness() {
#if defined(ESP_PLATFORM) && CONFIG_HEAP_TRACING_STANDALONE
    harness_register("heaptrace", cmd, nullptr);
#endif
}
