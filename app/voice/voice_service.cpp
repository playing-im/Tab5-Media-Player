/* SPDX-License-Identifier: MIT */
#include "voice_service.hpp"
#include "voice_engine.hpp"

#include "audio/audio_output.hpp"
#include "bsp.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "harness.h"
#include "settings.hpp"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace {
constexpr const char *kTAG = "voice";
constexpr uint32_t kSampleRate = 16000;
constexpr uint8_t kChannels = 2;
constexpr size_t kReadFrames = 240;  // matches the I2S DMA descriptor (~15 ms @ 16 kHz)
constexpr size_t kReadBytes = kReadFrames * kChannels * sizeof(int16_t);

std::mutex g_mic_lock;
bool g_mic_open = false;
std::atomic<bool> g_output_active{false};
std::atomic<bool> g_task_running{false};
std::atomic<float> g_last_rms{0.0f};
std::atomic<uint32_t> g_blocks{0};
std::atomic<uint32_t> g_peak{0};
std::atomic<int> g_last_err{0};
std::atomic<uint32_t> g_last_bytes{0};

bool mic_allowed() {
    // Light mode = microphone on; dark mode = microphone off.
    return !settings_shelf_dark();
}

bool mic_open_locked() {
    esp_err_t err = bsp_audio_mic_open(kSampleRate, 16, kChannels);
    if (err != ESP_OK) {
        ESP_LOGW(kTAG, "mic open failed: %s", esp_err_to_name(err));
        return false;
    }
    g_mic_open = true;
    return true;
}

void mic_close_locked() {
    if (!g_mic_open) return;
    bsp_audio_mic_close();
    g_mic_open = false;
}

void process_block(const int16_t *stereo, size_t frames, int16_t *mono) {
    double sum = 0.0;
    uint32_t peak = 0;
    for (size_t i = 0; i < frames; i++) {
        const int32_t mix = (static_cast<int32_t>(stereo[i * 2]) +
                             static_cast<int32_t>(stereo[i * 2 + 1])) / 2;
        mono[i] = static_cast<int16_t>(mix);
        sum += static_cast<double>(mix) * mix;
        const uint32_t mag = static_cast<uint32_t>(mix < 0 ? -mix : mix);
        if (mag > peak) peak = mag;
    }
    if (frames == 0) return;
    const float rms = static_cast<float>(std::sqrt(sum / frames) / 32768.0);
    g_last_rms.store(rms);
    g_peak.store(peak);
    g_blocks.fetch_add(1);
    voice_engine_push(mono, frames);
}

void voice_task(void *arg) {
    (void)arg;
    int16_t *buffer = static_cast<int16_t *>(
#ifdef ESP_PLATFORM
        heap_caps_malloc(kReadBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#else
        malloc(kReadBytes)
#endif
    );
    if (!buffer) {
        ESP_LOGE(kTAG, "no buffer for mic capture");
        g_task_running.store(false);
        vTaskDelete(nullptr);
        return;
    }
    int16_t mono[kReadFrames];
    while (true) {
        const bool want = mic_allowed() && !g_output_active.load();
        bool streaming = false;
        {
            std::lock_guard<std::mutex> guard(g_mic_lock);
            if (want && !g_mic_open) {
                mic_open_locked();
            } else if (!want && g_mic_open) {
                mic_close_locked();
                g_last_rms.store(0.0f);
            }
            streaming = want && g_mic_open;
            if (streaming) {
                size_t bytes_read = 0;
                const esp_err_t err = bsp_audio_mic_read(buffer, kReadBytes, &bytes_read, 40);
                g_last_err.store(static_cast<int>(err));
                g_last_bytes.store(static_cast<uint32_t>(bytes_read));
                if (bytes_read >= 4) {
                    process_block(buffer, bytes_read / (kChannels * sizeof(int16_t)), mono);
                } else if (err != ESP_ERR_TIMEOUT) {
                    static uint32_t last_log = 0;
                    const uint32_t now = xTaskGetTickCount();
                    if (now - last_log > pdMS_TO_TICKS(5000)) {
                        last_log = now;
                        ESP_LOGW(kTAG, "mic read err=%s bytes=%u", esp_err_to_name(err),
                                 (unsigned)bytes_read);
                    }
                }
            }
        }
        voice_engine_set_streaming(streaming);
        // CONFIG_FREERTOS_HZ is 100: pdMS_TO_TICKS(1) is 0 ticks and would
        // starve the main task while capture is active. Delay at least one tick.
        vTaskDelay(want ? 1 : pdMS_TO_TICKS(50));
    }
}

bool voice_cmd(int argc, const char *const *argv, void *) {
    if (argc > 1 && std::strcmp(argv[1], "reset") == 0) {
        g_blocks.store(0);
        g_peak.store(0);
        harness_reply("OK voice reset");
        return true;
    }
    const bool open = voice_service_mic_active();
    const float rms = voice_service_last_rms();
    const unsigned blocks = g_blocks.load();
    const unsigned peak = g_peak.load();
    const VoiceEngineStatus engine = voice_engine_status();
    const char *state = engine.state[0] ? engine.state : "idle";
    const char *word = engine.wake_word[0] ? engine.wake_word : "-";
    const char *action = engine.last_action[0] ? engine.last_action : "-";
    ESP_LOGI(kTAG,
             "mic=%d rms=%.4f peak=%u blocks=%u dark=%d out=%d mn=%d wake=%d state=%s "
             "word=%s wakes=%u miss=%u last=%d:%s model=%s chunk=%d rate=%d",
             open ? 1 : 0, rms, peak, blocks, settings_shelf_dark() ? 1 : 0,
             g_output_active.load() ? 1 : 0, engine.mn_ready ? 1 : 0,
             engine.wake_ready ? 1 : 0, state, word, engine.wake_count,
             engine.miss_count, engine.last_command_id, action,
             engine.model[0] ? engine.model : "-",
             engine.chunk_size, engine.sample_rate);
    harness_reply(
        "OK voice mic=%d rms=%.4f peak=%u blocks=%u err=%d bytes=%u mn=%d wake=%d state=%s "
        "word=%s wakes=%u miss=%u last=%d:%s model=%s chunk=%d rate=%d",
        open ? 1 : 0, rms, peak, blocks, g_last_err.load(),
        (unsigned)g_last_bytes.load(), engine.mn_ready ? 1 : 0,
        engine.wake_ready ? 1 : 0, state, word, engine.wake_count,
        engine.miss_count, engine.last_command_id, action,
        engine.model[0] ? engine.model : "-",
        engine.chunk_size, engine.sample_rate);
    return true;
}
}  // namespace

void voice_service_start() {
    if (g_task_running.exchange(true)) return;
    harness_register("voice", voice_cmd, nullptr);
    voice_engine_start();
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        voice_task, "voice", 8192, nullptr, 3, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created = xTaskCreate(voice_task, "voice", 8192, nullptr, 2, nullptr);
#endif
    if (created != pdPASS) g_task_running.store(false);
}

void voice_service_set_output_active(bool active) {
    g_output_active.store(active);
    if (active) {
        // Close the capture path before audio_output reconfigures I2S0.
        std::lock_guard<std::mutex> guard(g_mic_lock);
        mic_close_locked();
    }
}

float voice_service_last_rms() { return g_last_rms.load(); }

bool voice_service_mic_active() {
    std::lock_guard<std::mutex> guard(g_mic_lock);
    return g_mic_open;
}
