/* SPDX-License-Identifier: MIT */
#pragma once
#ifdef ESP_PLATFORM

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/micro_resource_variable.h"

// Fixed by the microWakeWord feature pipeline (microfrontend, 40 filterbank
// channels, 30 ms window / 10 ms step @ 16 kHz). Ported from the CoreP4X
// shared firmware wake_model.cpp.
static const uint8_t WAKE_FEATURE_SIZE = 40;

class WakeWordModel {
public:
    WakeWordModel(const uint8_t *model_start, float probability_cutoff,
                  size_t sliding_window_size, const char *wake_word,
                  size_t tensor_arena_size);
    ~WakeWordModel();

    bool load(tflite::MicroMutableOpResolver<20> &op_resolver);
    void feed(const int8_t features[WAKE_FEATURE_SIZE]);
    bool detected() const;
    void reset_probabilities();

    const char *wake_word() const { return wake_word_.c_str(); }
    size_t arena_used_bytes() const { return arena_used_bytes_; }
    uint8_t last_probability() const { return last_prob_; }

private:
    uint8_t current_stride_step_{0};
    uint8_t stride_{1};
    bool invoke_logged_{false};
    uint8_t last_prob_{0};
    float probability_cutoff_;
    size_t sliding_window_size_;
    size_t last_n_index_{0};
    size_t tensor_arena_size_;
    size_t arena_used_bytes_{0};
    std::vector<uint8_t> recent_streaming_probabilities_;

    const uint8_t *model_start_;
    std::string wake_word_;
    uint8_t *tensor_arena_raw_{nullptr};
    uint8_t *tensor_arena_{nullptr};
    bool arena_in_psram_{false};
    uint8_t *var_arena_{nullptr};
    std::unique_ptr<tflite::MicroInterpreter> interpreter_;
    tflite::MicroResourceVariables *mrv_{nullptr};
    tflite::MicroAllocator *ma_{nullptr};
};

#endif  // ESP_PLATFORM
