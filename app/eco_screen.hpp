/* SPDX-License-Identifier: MIT */
#pragma once

#include "lvgl.hpp"

#include <cstdint>

// Display-only eco mode. Idle turns the backlight off directly after the
// configured timeout (default 30 min, no Dim), touch/long-press wakes with a
// short fade, and the waking touch is consumed. Video playback keeps the
// screen awake; audio-only story playback may enter ScreenOff.
namespace eco_screen {

void init(lv_display_t *display);
void attach(lv_display_t *display);
void detach(lv_display_t *display);
void tick();
void activity();
void playback_begin(bool video);
void playback_end();
void hold_awake(bool on);
void set_enabled(bool on);
void set_timeout_ms(uint32_t timeout_ms);
void set_night_only(bool on);
void set_no_clock_allow_off(bool allow);
bool force_screen_off();

bool is_ready();
bool is_enabled();
bool is_active();
bool is_screen_off();
bool is_fading();
bool is_clock_valid();
bool is_keep_awake();
bool is_night_only();
bool is_no_clock_allow_off();
uint8_t brightness();
uint8_t restore_brightness();
uint32_t timeout_ms();
uint32_t idle_ms();

}  // namespace eco_screen
