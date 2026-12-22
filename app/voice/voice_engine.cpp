/* SPDX-License-Identifier: MIT */
#include "voice_engine.hpp"

#ifdef ESP_PLATFORM

#include "voice_actions.hpp"
#include "voice_command_service.hpp"
#include "voice_wake.hpp"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "harness.h"
#include "settings.hpp"

#include <atomic>
#include <cstring>
#include <mutex>

namespace {
constexpr const char *kTAG = "voice_engine";
constexpr size_t kStepSamples = 160;  // 10 ms @ 16 kHz (microWakeWord step)
constexpr size_t kStepBytes = kStepSamples * sizeof(int16_t);
constexpr size_t kAudioBufferBytes = 8192;
constexpr uint32_t kCommandWindowUs = 6000000;
constexpr uint32_t kPostCommandRefractoryUs = 1200000;
constexpr uint32_t kPostTimeoutRefractoryUs = 800000;

StreamBufferHandle_t s_audio = nullptr;
TaskHandle_t s_task = nullptr;
std::atomic<bool> s_started{false};
std::atomic<bool> s_streaming{false};

std::mutex s_status_lock;
VoiceEngineStatus s_status;
bool s_command_active = false;

// Harness-only PCM injection (no sound output): base64 chunks are collected
// in a PSRAM buffer and replayed through the same wake -> command cascade.
constexpr size_t kTestCapBytes = 16000 * 2 * 6;  // 6 s @ 16 kHz mono s16
uint8_t *g_test_buf = nullptr;
size_t g_test_len = 0;
int16_t *g_test_pcm = nullptr;
size_t g_test_samples = 0;
bool g_test_force_listen = false;
std::atomic<bool> g_test_pending{false};
std::atomic<bool> g_test_active{false};

int b64_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

size_t decode_base64(const char *in, uint8_t *out, size_t cap) {
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    for (const char *p = in; p && *p && n < cap; p++) {
        if (*p == '=') break;
        const int v = b64_value(*p);
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[n++] = (uint8_t)((acc >> bits) & 0xff);
        }
    }
    return n;
}

bool voicepcm_cmd(int argc, const char *const *argv, void *) {
    if (argc < 2) {
        harness_reply("ERR voicepcm begin|add <b64>|run [listen]");
        return true;
    }
    if (std::strcmp(argv[1], "begin") == 0) {
        if (g_test_buf) heap_caps_free(g_test_buf);
        g_test_buf = static_cast<uint8_t *>(
            heap_caps_malloc(kTestCapBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        g_test_len = 0;
        if (!g_test_buf) {
            harness_reply("ERR voicepcm no memory");
        } else {
            harness_reply("OK voicepcm begin cap=%u", (unsigned)kTestCapBytes);
        }
        return true;
    }
    if (std::strcmp(argv[1], "add") == 0) {
        if (!g_test_buf || argc < 3) {
            harness_reply("ERR voicepcm add <b64>");
            return true;
        }
        const size_t got = decode_base64(argv[2], g_test_buf + g_test_len,
                                         kTestCapBytes - g_test_len);
        g_test_len += got;
        harness_reply("OK voicepcm len=%u", (unsigned)g_test_len);
        return true;
    }
    if (std::strcmp(argv[1], "run") == 0) {
        if (!g_test_buf || g_test_len < 320) {
            harness_reply("ERR voicepcm empty");
            return true;
        }
        g_test_pcm = reinterpret_cast<int16_t *>(g_test_buf);
        g_test_samples = g_test_len / sizeof(int16_t);
        g_test_force_listen = argc > 2 && std::strcmp(argv[2], "listen") == 0;
        g_test_buf = nullptr;
        g_test_len = 0;
        g_test_pending.store(true);
        harness_reply("OK voicepcm run samples=%u%s", (unsigned)g_test_samples,
                      g_test_force_listen ? " listen" : "");
        return true;
    }
    harness_reply("ERR voicepcm begin|add <b64>|run [listen]");
    return true;
}

void update_status_ready(bool mn_ready, bool wake_ready) {
    std::lock_guard<std::mutex> guard(s_status_lock);
    s_status.mn_ready = mn_ready;
    s_status.wake_ready = wake_ready;
    std::strncpy(s_status.model, voice_command_model_name(), sizeof(s_status.model) - 1);
    s_status.chunk_size = voice_command_chunk_size();
    s_status.sample_rate = voice_command_rate();
}

void set_state(const char *state) {
    std::lock_guard<std::mutex> guard(s_status_lock);
    std::strncpy(s_status.state, state, sizeof(s_status.state) - 1);
}

void note_wake(const char *word) {
    std::lock_guard<std::mutex> guard(s_status_lock);
    s_status.wake_count++;
    std::strncpy(s_status.wake_word, word ? word : "-", sizeof(s_status.wake_word) - 1);
}

void note_miss() {
    std::lock_guard<std::mutex> guard(s_status_lock);
    s_status.miss_count++;
}

void note_command(int id, const char *action) {
    std::lock_guard<std::mutex> guard(s_status_lock);
    s_status.last_command_id = id;
    std::strncpy(s_status.last_action, action ? action : "-",
                 sizeof(s_status.last_action) - 1);
}

void handle_step(const int16_t *samples, uint64_t now_us,
                 bool &wake_tried, bool &mn_ready_attempted,
                 uint64_t &command_deadline_us, uint64_t &refractory_until_us) {
    (void)wake_tried;
    (void)mn_ready_attempted;
    if (s_command_active && now_us >= command_deadline_us) {
        voice_command_end();
        s_command_active = false;
        voice_wake_reset();
        refractory_until_us = now_us + kPostTimeoutRefractoryUs;
        set_state("idle");
        note_miss();
        ESP_LOGI(kTAG, "command window timeout (no command matched)");
    }

    const bool in_command = s_command_active;
    const bool deaf = in_command || now_us < refractory_until_us;
    bool wake_detected = false;
    voice_wake_feed(samples, kStepSamples, deaf, &wake_detected);

    if (!in_command) {
        if (wake_detected && now_us >= refractory_until_us) {
            note_wake(voice_wake_word());
            if (voice_command_ready()) {
                s_command_active = true;
                command_deadline_us = now_us + kCommandWindowUs;
                voice_command_begin();
                voice_wake_reset();
                set_state("listen");
                ESP_LOGI(kTAG, "wake '%s' -> listening", voice_wake_word());
            } else {
                voice_wake_reset();
                ESP_LOGW(kTAG, "wake '%s' ignored: command model not ready",
                         voice_wake_word());
            }
        }
        return;
    }

    const char *action = nullptr;
    int command_id = 0;
    if (voice_command_feed(samples, kStepSamples, &action, &command_id)) {
        note_command(command_id, action);
        ESP_LOGI(kTAG, "command id=%d action=%s -> dispatch", command_id, action);
        voice_actions_invoke(action);
        voice_command_end();
        s_command_active = false;
        voice_wake_reset();
        refractory_until_us = now_us + kPostCommandRefractoryUs;
        set_state("idle");
    }
}

void engine_task(void *) {
    uint8_t pending[kStepBytes];
    size_t pending_len = 0;
    bool mn_attempted = false;
    bool wake_attempted = false;
    bool was_streaming = false;
    uint64_t command_deadline_us = 0;
    uint64_t refractory_until_us = 0;
    uint64_t last_member_check_us = 0;

    while (true) {
        if (g_test_pending.exchange(false)) {
            int16_t *pcm = g_test_pcm;
            const size_t samples = g_test_samples;
            const bool force_listen = g_test_force_listen;
            g_test_pcm = nullptr;
            g_test_samples = 0;
            g_test_force_listen = false;
            g_test_active.store(true);
            if (!mn_attempted) {
                mn_attempted = true;
                voice_command_init();
            }
            voice_wake_ensure(settings_shelf_benben());
            update_status_ready(voice_command_ready(), voice_wake_ready());
            if (s_command_active) {
                voice_command_end();
                s_command_active = false;
            }
            voice_wake_reset();
            if (s_audio) xStreamBufferReset(s_audio);
            pending_len = 0;
            was_streaming = false;
            if (force_listen && voice_command_ready()) {
                s_command_active = true;
                command_deadline_us = (uint64_t)esp_timer_get_time() + kCommandWindowUs;
                voice_command_begin();
                set_state("listen");
            }
            unsigned wakes_before = 0;
            {
                std::lock_guard<std::mutex> guard(s_status_lock);
                wakes_before = s_status.wake_count;
            }
            if (pcm && voice_wake_ready()) {
                ESP_LOGI(kTAG, "test replay: %u samples%s", (unsigned)samples,
                         force_listen ? " (listen)" : "");
                for (size_t off = 0; off + kStepSamples <= samples; off += kStepSamples) {
                    handle_step(pcm + off, (uint64_t)esp_timer_get_time(),
                                wake_attempted, mn_attempted,
                                command_deadline_us, refractory_until_us);
                }
            }
            if (s_command_active) {
                // A wake word that produced no command is the "miss" the UI
                // reports; a forced listen window without a wake is not.
                unsigned wakes_after = 0;
                {
                    std::lock_guard<std::mutex> guard(s_status_lock);
                    wakes_after = s_status.wake_count;
                }
                if (wakes_after != wakes_before) note_miss();
                voice_command_end();
                s_command_active = false;
                set_state("idle");
            }
            voice_wake_reset();
            if (s_audio) xStreamBufferReset(s_audio);
            if (pcm) heap_caps_free(pcm);
            g_test_active.store(false);
            continue;
        }
        const bool streaming = s_streaming.load();
        if (!streaming) {
            if (was_streaming) {
                if (s_command_active) {
                    voice_command_end();
                    s_command_active = false;
                }
                voice_wake_reset();
                set_state("idle");
                if (s_audio) xStreamBufferReset(s_audio);
                pending_len = 0;
                was_streaming = false;
            }
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }
        was_streaming = true;

        if (!mn_attempted) {
            mn_attempted = true;
            const bool ok = voice_command_init();
            if (!ok) ESP_LOGE(kTAG, "command service init failed");
        }
        const bool benben = settings_shelf_benben();
        const uint64_t now_us = (uint64_t)esp_timer_get_time();
        if (!s_command_active && (!wake_attempted ||
                                  (now_us - last_member_check_us) > 500000)) {
            last_member_check_us = now_us;
            if (voice_wake_ensure(benben)) {
                wake_attempted = true;
                update_status_ready(voice_command_ready(), voice_wake_ready());
                // Drop boot/backlog audio after the heavy model init.
                if (s_audio) xStreamBufferReset(s_audio);
                pending_len = 0;
            } else {
                wake_attempted = false;
            }
        } else if (now_us - last_member_check_us > 500000) {
            last_member_check_us = now_us;
        }

        if (!voice_wake_ready()) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        // Accumulate one 10 ms step before running the engines.
        while (pending_len < kStepBytes) {
            const size_t got = xStreamBufferReceive(
                s_audio, pending + pending_len, kStepBytes - pending_len,
                pdMS_TO_TICKS(20));
            if (got == 0) break;
            pending_len += got;
        }
        if (pending_len < kStepBytes) {
            if (s_command_active && now_us >= command_deadline_us) {
                handle_step(nullptr, (uint64_t)esp_timer_get_time(),
                            wake_attempted, mn_attempted,
                            command_deadline_us, refractory_until_us);
            }
            continue;
        }
        handle_step(reinterpret_cast<const int16_t *>(pending),
                    (uint64_t)esp_timer_get_time(),
                    wake_attempted, mn_attempted,
                    command_deadline_us, refractory_until_us);
        pending_len = 0;
    }
}
}  // namespace

void voice_engine_start() {
    if (s_started.exchange(true)) return;
    s_audio = xStreamBufferCreateWithCaps(
        kAudioBufferBytes, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_audio) {
        ESP_LOGE(kTAG, "audio stream buffer alloc failed");
        s_started.store(false);
        return;
    }
    {
        std::lock_guard<std::mutex> guard(s_status_lock);
        s_status.state[0] = '\0';
        std::strncpy(s_status.state, "idle", sizeof(s_status.state) - 1);
    }
    harness_register("voicepcm", voicepcm_cmd, nullptr);
    // Internal RAM stack: esp_srmodel_init() mmaps the model flash partition
    // while the cache is disabled, and IDF asserts the current task stack is
    // sane without the cache (PSRAM stacks fail that check).
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        engine_task, "voice_engine", 16384, nullptr, 2, &s_task, tskNO_AFFINITY,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (created != pdPASS) {
        ESP_LOGE(kTAG, "engine task create failed");
        vStreamBufferDelete(s_audio);
        s_audio = nullptr;
        s_started.store(false);
    }
}

void voice_engine_set_streaming(bool streaming) {
    s_streaming.store(streaming);
}

void voice_engine_push(const int16_t *mono, size_t count) {
    if (g_test_active.load()) return;
    if (!s_audio || !s_started.load() || !s_streaming.load() || !mono || count == 0) return;
    xStreamBufferSend(s_audio, mono, count * sizeof(int16_t), 0);
}

VoiceEngineStatus voice_engine_status() {
    std::lock_guard<std::mutex> guard(s_status_lock);
    VoiceEngineStatus out = s_status;
    std::strncpy(out.wake_word, voice_wake_word(), sizeof(out.wake_word) - 1);
    std::strncpy(out.model, voice_command_model_name(), sizeof(out.model) - 1);
    out.mn_ready = voice_command_ready();
    out.wake_ready = voice_wake_ready();
    out.chunk_size = voice_command_chunk_size();
    out.sample_rate = voice_command_rate();
    return out;
}

#else  // !ESP_PLATFORM

void voice_engine_start() {}
void voice_engine_set_streaming(bool) {}
void voice_engine_push(const int16_t *, size_t) {}
VoiceEngineStatus voice_engine_status() { return {}; }

#endif  // ESP_PLATFORM
