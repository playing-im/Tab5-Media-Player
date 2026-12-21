/* SPDX-License-Identifier: MIT */
#include "wake_model.hpp"
#ifdef ESP_PLATFORM

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "tensorflow/lite/micro/micro_common.h"

#include <cstring>

namespace {
constexpr const char *kTAG = "wake_model";
constexpr uint32_t kVariableArenaSize = 1024;
}  // namespace

WakeWordModel::WakeWordModel(const uint8_t *model_start, float probability_cutoff,
                             size_t sliding_window_size, const char *wake_word,
                             size_t tensor_arena_size)
    : probability_cutoff_(probability_cutoff),
      sliding_window_size_(sliding_window_size),
      tensor_arena_size_(tensor_arena_size),
      model_start_(model_start),
      wake_word_(wake_word) {
    recent_streaming_probabilities_.resize(sliding_window_size, 0);
}

WakeWordModel::~WakeWordModel() {
    interpreter_.reset();
    if (tensor_arena_raw_) heap_caps_free(tensor_arena_raw_);
    if (var_arena_) heap_caps_free(var_arena_);
}

bool WakeWordModel::load(tflite::MicroMutableOpResolver<20> &op_resolver) {
    // PSRAM first: Tab5 has 32 MB PSRAM while internal RAM is shared with
    // I2S DMA, WiFi and the LCD path. Fall back to internal RAM if needed.
    tensor_arena_raw_ = static_cast<uint8_t *>(heap_caps_malloc(
        tensor_arena_size_ + 16, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    arena_in_psram_ = (tensor_arena_raw_ != nullptr);
    if (!tensor_arena_raw_) {
        tensor_arena_raw_ = static_cast<uint8_t *>(heap_caps_malloc(
            tensor_arena_size_ + 16, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (!tensor_arena_raw_) {
        ESP_LOGE(kTAG, "could not allocate tensor arena (%u bytes)",
                 (unsigned)tensor_arena_size_);
        return false;
    }
    tensor_arena_ = reinterpret_cast<uint8_t *>(
        (reinterpret_cast<uintptr_t>(tensor_arena_raw_) + 15) & ~uintptr_t(15));

    var_arena_ = static_cast<uint8_t *>(
        heap_caps_malloc(kVariableArenaSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!var_arena_) {
        var_arena_ = static_cast<uint8_t *>(
            heap_caps_malloc(kVariableArenaSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (!var_arena_) {
        ESP_LOGE(kTAG, "could not allocate variable arena");
        return false;
    }
    ma_ = tflite::MicroAllocator::Create(var_arena_, kVariableArenaSize);
    mrv_ = tflite::MicroResourceVariables::Create(ma_, 20);
    if (!ma_ || !mrv_) {
        ESP_LOGE(kTAG, "could not create variable arena resources");
        return false;
    }

    const tflite::Model *model = tflite::GetModel(model_start_);
    if (model->version() != TFLITE_SCHEMA_VERSION) {
        ESP_LOGE(kTAG, "model schema version not supported");
        return false;
    }

    interpreter_ = std::make_unique<tflite::MicroInterpreter>(
        model, op_resolver, tensor_arena_, tensor_arena_size_, mrv_);
    if (interpreter_->AllocateTensors() != kTfLiteOk) {
        ESP_LOGE(kTAG, "failed to allocate tensors");
        return false;
    }

    TfLiteTensor *input = interpreter_->input(0);
    if (input->dims->size != 3 || input->dims->data[0] != 1 ||
        input->dims->data[2] != WAKE_FEATURE_SIZE || input->type != kTfLiteInt8) {
        ESP_LOGE(kTAG, "unexpected input tensor shape/type");
        return false;
    }
    TfLiteTensor *output = interpreter_->output(0);
    if (output->dims->size != 2 || output->dims->data[0] != 1 ||
        output->dims->data[1] != 1 || output->type != kTfLiteUInt8) {
        ESP_LOGE(kTAG, "unexpected output tensor shape/type");
        return false;
    }

    arena_used_bytes_ = interpreter_->arena_used_bytes();
    stride_ = input->dims->data[1];
    ESP_LOGI(kTAG, "model '%s' loaded: stride=%d arena=%u/%u bytes %s",
             wake_word_.c_str(), stride_, (unsigned)arena_used_bytes_,
             (unsigned)tensor_arena_size_,
             arena_in_psram_ ? "(PSRAM)" : "(internal)");
    return true;
}

void WakeWordModel::feed(const int8_t features[WAKE_FEATURE_SIZE]) {
    if (!interpreter_) return;

    TfLiteTensor *input = interpreter_->input(0);
    std::memmove(
        static_cast<int8_t *>(tflite::GetTensorData<int8_t>(input)) +
            WAKE_FEATURE_SIZE * current_stride_step_,
        features, WAKE_FEATURE_SIZE);
    ++current_stride_step_;

    const uint8_t stride = input->dims->data[1];
    if (current_stride_step_ < stride) return;
    current_stride_step_ = 0;

    const uint32_t t0 = (uint32_t)esp_timer_get_time();
    if (interpreter_->Invoke() != kTfLiteOk) {
        ESP_LOGW(kTAG, "invoke failed");
        return;
    }
    if (!invoke_logged_) {
        invoke_logged_ = true;
        ESP_LOGI(kTAG, "'%s' first invoke: %u us", wake_word_.c_str(),
                 (unsigned)((uint32_t)esp_timer_get_time() - t0));
    }

    TfLiteTensor *output = interpreter_->output(0);
    ++last_n_index_;
    if (last_n_index_ == sliding_window_size_) last_n_index_ = 0;
    recent_streaming_probabilities_[last_n_index_] = output->data.uint8[0];
    last_prob_ = output->data.uint8[0];
}

bool WakeWordModel::detected() const {
    uint32_t sum = 0;
    for (auto prob : recent_streaming_probabilities_) sum += prob;
    const float sliding_window_average =
        static_cast<float>(sum) / (255.0f * sliding_window_size_);
    return sliding_window_average > probability_cutoff_;
}

void WakeWordModel::reset_probabilities() {
    for (auto &prob : recent_streaming_probabilities_) prob = 0;
}

#endif  // ESP_PLATFORM
