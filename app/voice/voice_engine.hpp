/* SPDX-License-Identifier: MIT */
#pragma once
#include <cstddef>
#include <cstdint>

// Voice engine task: consumes mono 16 kHz s16 audio pushed by the capture
// task, runs microWakeWord while idle, then opens a MultiNet7 command window
// after a wake-word detection and routes a matched action locally.
void voice_engine_start();
void voice_engine_set_streaming(bool streaming);
void voice_engine_push(const int16_t *mono, size_t count);

struct VoiceEngineStatus {
    bool mn_ready = false;
    bool wake_ready = false;
    char wake_word[16] = {};
    char state[16] = {};
    unsigned wake_count = 0;
    // Increments whenever a wake word opened a command window that closed
    // without a matched command (the UI shows a coloured avatar border).
    unsigned miss_count = 0;
    int last_command_id = 0;
    char last_action[24] = {};
    int chunk_size = 0;
    int sample_rate = 0;
    char model[32] = {};
};

VoiceEngineStatus voice_engine_status();
