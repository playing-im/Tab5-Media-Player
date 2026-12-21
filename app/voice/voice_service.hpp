/* SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

// Tab5 microphone / voice-command service.
//
// Capture follows the theme (light = microphone on, dark = microphone off)
// and pauses while speaker playback is active (no echo/false triggers). The
// capture loop opens ES7210 through the BSP at 16 kHz stereo s16, mixes the
// two microphones to mono and computes an RMS level; the ESP-SR command
// detector and wake-word engine attach to the same mono stream.
void voice_service_start();
// Called by audio_output around playback open/close; the caller expects the
// capture path to be closed before the I2S port is reconfigured.
void voice_service_set_output_active(bool active);
// Last measured mono RMS (0..1 scale of int16 full-scale), capture state.
float voice_service_last_rms();
bool voice_service_mic_active();
