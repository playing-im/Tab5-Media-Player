/* SPDX-License-Identifier: MIT */
#pragma once
#include <cstddef>
#include <cstdint>

// microWakeWord engine: microfrontend features + streaming TFLite model.
// Only one model is loaded at a time (hygge or benben, per the selected shelf
// member). All functions are no-ops on the simulator.
bool voice_wake_ensure(bool benben);
bool voice_wake_ready();
const char *voice_wake_word();
void voice_wake_feed(const int16_t *samples, size_t count, bool deaf, bool *detected);
void voice_wake_reset();
void voice_wake_deinit();
