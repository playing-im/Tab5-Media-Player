/* SPDX-License-Identifier: MIT */
#pragma once

#include "lvgl.hpp"

#include <cstdint>

// The Listening.im loading state, ported to LVGL: the favicon's five-bar
// level meter waving (each bar breathes on its own period and phase), with
// the Watching.im loader layout — mark, brand line, indeterminate bar and
// caption. Used while Roon loads a track and while the local listening
// player buffers the first audio.
struct ListeningLoader {
    lv_obj_t *root = nullptr;
    lv_obj_t *mark = nullptr;
    lv_obj_t *bars[5] = {};
    lv_obj_t *brand = nullptr;
    lv_obj_t *track = nullptr;
    lv_obj_t *fill = nullptr;
    lv_obj_t *caption = nullptr;
    lv_timer_t *timer = nullptr;
    int32_t bar_x[5] = {};
    int32_t bar_w[5] = {};
    int32_t bar_cy[5] = {};
    int32_t bar_full_h[5] = {};
    uint32_t start_ms = 0;
    bool active = false;
};

ListeningLoader listening_loader_create(lv_obj_t *parent, uint32_t bg, uint32_t fg,
                                        uint32_t muted, uint32_t accent, bool opaque = true);
// The listening.im wave's scaleY at `elapsed_ms` for bar `index`; the Roon
// loader reuses the first four timings for its four waveform pills.
float listening_loader_wave_scale_y(int index, uint32_t elapsed_ms);
void listening_loader_set_active(ListeningLoader &loader, bool active);
void listening_loader_apply_theme(ListeningLoader &loader, uint32_t bg, uint32_t fg,
                                  uint32_t muted);
void listening_loader_destroy(ListeningLoader &loader);
