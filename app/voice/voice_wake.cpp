/* SPDX-License-Identifier: MIT */
#include "voice_wake.hpp"
#ifdef ESP_PLATFORM

#include "wake_model.hpp"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "frontend.h"
#include "frontend_util.h"

#include <cstring>
#include <memory>

// Embedded microWakeWord models (CMake target_add_binary_data).
extern const uint8_t hygge_tflite_start[] asm("_binary_hygge_tflite_start");
extern const uint8_t benben_tflite_start[] asm("_binary_benben_tflite_start");

namespace {
constexpr const char *kTAG = "voice_wake";
constexpr uint32_t kSampleRate = 16000;
constexpr uint32_t kFeatureDurationMs = 30;
constexpr uint32_t kFeatureStepMs = 10;
constexpr size_t kStepSamples = kFeatureStepMs * (kSampleRate / 1000);  // 160

struct ModelDef {
    const char *name;
    const uint8_t *data;
    float cutoff;
    size_t window;
    size_t arena;
};

constexpr ModelDef kHygge = {"hygge", nullptr, 0.25f, 10, 30000};
constexpr ModelDef kBenben = {"benben", nullptr, 0.60f, 10, 30000};

FrontendState g_frontend{};
bool g_frontend_ready = false;
tflite::MicroMutableOpResolver<20> g_resolver;
bool g_ops_registered = false;
std::unique_ptr<WakeWordModel> g_model;
bool g_model_ready = false;
bool g_model_benben = false;
char g_word[16] = "";
int16_t g_pending[kStepSamples] = {};
size_t g_pending_len = 0;

bool register_streaming_ops() {
    if (g_ops_registered) return true;
    const bool ok =
        g_resolver.AddCallOnce() == kTfLiteOk &&
        g_resolver.AddVarHandle() == kTfLiteOk &&
        g_resolver.AddReshape() == kTfLiteOk &&
        g_resolver.AddReadVariable() == kTfLiteOk &&
        g_resolver.AddStridedSlice() == kTfLiteOk &&
        g_resolver.AddConcatenation() == kTfLiteOk &&
        g_resolver.AddAssignVariable() == kTfLiteOk &&
        g_resolver.AddConv2D() == kTfLiteOk &&
        g_resolver.AddMul() == kTfLiteOk &&
        g_resolver.AddAdd() == kTfLiteOk &&
        g_resolver.AddMean() == kTfLiteOk &&
        g_resolver.AddFullyConnected() == kTfLiteOk &&
        g_resolver.AddLogistic() == kTfLiteOk &&
        g_resolver.AddQuantize() == kTfLiteOk &&
        g_resolver.AddDepthwiseConv2D() == kTfLiteOk &&
        g_resolver.AddAveragePool2D() == kTfLiteOk &&
        g_resolver.AddMaxPool2D() == kTfLiteOk &&
        g_resolver.AddPad() == kTfLiteOk &&
        g_resolver.AddPack() == kTfLiteOk &&
        g_resolver.AddSplitV() == kTfLiteOk;
    if (ok) g_ops_registered = true;
    return ok;
}

void quantize_features(const FrontendOutput &output, int8_t *features) {
    // Match micro_wake_word's int8 feature quantization:
    // input = (feature * 256) / (25.6 * 26.0) - 128 in integer math.
    constexpr int32_t value_scale = 256;
    constexpr int32_t value_div = 666;  // 25.6 * 26.0 rounded
    for (size_t i = 0; i < output.size; ++i) {
        int32_t value = ((output.values[i] * value_scale) + (value_div / 2)) / value_div;
        value -= 128;
        if (value < -128) value = -128;
        if (value > 127) value = 127;
        features[i] = static_cast<int8_t>(value);
    }
}

void free_frontend() {
    if (g_frontend_ready) {
        FrontendFreeStateContents(&g_frontend);
        g_frontend_ready = false;
    }
}

void free_model() {
    g_model.reset();
    g_model_ready = false;
    g_word[0] = '\0';
}

void process_step(const int16_t *samples, bool deaf, bool *detected) {
    if (!g_model_ready) return;
    size_t num_read = 0;
    FrontendOutput output = FrontendProcessSamples(
        &g_frontend, samples, kStepSamples, &num_read);
    if (output.size < WAKE_FEATURE_SIZE) return;

    int8_t features[WAKE_FEATURE_SIZE] = {};
    quantize_features(output, features);
    g_model->feed(features);
    if (!deaf && g_model->detected()) {
        g_model->reset_probabilities();
        if (detected) *detected = true;
    }
}
}  // namespace

bool voice_wake_ensure(bool benben) {
    if (g_model_ready && g_model_benben == benben) return true;

    free_model();
    free_frontend();
    g_pending_len = 0;

    FrontendConfig config;
    FrontendFillConfigWithDefaults(&config);
    config.window.size_ms = kFeatureDurationMs;
    config.window.step_size_ms = kFeatureStepMs;
    config.filterbank.num_channels = WAKE_FEATURE_SIZE;
    config.filterbank.lower_band_limit = 125.0;
    config.filterbank.upper_band_limit = 7500.0;
    config.noise_reduction.smoothing_bits = 10;
    config.noise_reduction.even_smoothing = 0.025;
    config.noise_reduction.odd_smoothing = 0.06;
    config.noise_reduction.min_signal_remaining = 0.05;
    config.pcan_gain_control.enable_pcan = 1;
    config.pcan_gain_control.strength = 0.95;
    config.pcan_gain_control.offset = 80.0;
    config.pcan_gain_control.gain_bits = 21;
    config.log_scale.enable_log = 1;
    config.log_scale.scale_shift = 6;

    if (!FrontendPopulateState(&config, &g_frontend, kSampleRate)) {
        ESP_LOGE(kTAG, "FrontendPopulateState failed");
        return false;
    }
    g_frontend_ready = true;

    if (!register_streaming_ops()) {
        ESP_LOGE(kTAG, "op resolver registration failed");
        free_frontend();
        return false;
    }

    const ModelDef &def = benben ? kBenben : kHygge;
    const uint8_t *data = benben ? benben_tflite_start : hygge_tflite_start;
    g_model = std::make_unique<WakeWordModel>(data, def.cutoff, def.window,
                                              def.name, def.arena);
    if (!g_model->load(g_resolver)) {
        ESP_LOGE(kTAG, "failed to load wake model %s", def.name);
        free_model();
        free_frontend();
        return false;
    }
    g_model_ready = true;
    g_model_benben = benben;
    std::strncpy(g_word, def.name, sizeof(g_word) - 1);
    g_word[sizeof(g_word) - 1] = '\0';
    ESP_LOGI(kTAG, "wake engine ready: %s", g_word);
    return true;
}

bool voice_wake_ready() { return g_model_ready; }

const char *voice_wake_word() { return g_word[0] ? g_word : "-"; }

void voice_wake_feed(const int16_t *samples, size_t count, bool deaf, bool *detected) {
    if (detected) *detected = false;
    if (!g_model_ready || !samples || count == 0) return;

    size_t offset = 0;
    while (offset < count) {
        const size_t take = (count - offset < kStepSamples - g_pending_len)
                                ? (count - offset)
                                : (kStepSamples - g_pending_len);
        std::memcpy(g_pending + g_pending_len, samples + offset, take * sizeof(int16_t));
        g_pending_len += take;
        offset += take;
        if (g_pending_len == kStepSamples) {
            process_step(g_pending, deaf, detected);
            g_pending_len = 0;
        }
    }
}

void voice_wake_reset() {
    g_pending_len = 0;
    if (g_model) g_model->reset_probabilities();
}

void voice_wake_deinit() {
    free_model();
    free_frontend();
    g_pending_len = 0;
}

#else  // !ESP_PLATFORM

bool voice_wake_ensure(bool) { return false; }
bool voice_wake_ready() { return false; }
const char *voice_wake_word() { return "-"; }
void voice_wake_feed(const int16_t *, size_t, bool, bool *) {}
void voice_wake_reset() {}
void voice_wake_deinit() {}

#endif  // ESP_PLATFORM
