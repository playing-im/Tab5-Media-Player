/* SPDX-License-Identifier: MIT */
#pragma once

#include "lvgl.hpp"

#include <cstdint>

// The Roon loading state, ported from Stack-chan's idle_loading_service:
// a left half-disc (Roon's mark from listening.im's RoonMark SVG) plus
// four waveform pills whose lengths breathe on listening.im's wave timings
// (the first four bars). Used when opening Roon; the Listening loader stays
// for listening.im.
struct RoonLoader {
    lv_obj_t *root = nullptr;
    lv_obj_t *mark = nullptr;
    lv_obj_t *disc_clip = nullptr;
    lv_obj_t *disc = nullptr;
    lv_obj_t *pills[4] = {};
    lv_obj_t *brand = nullptr;
    lv_obj_t *track = nullptr;
    lv_obj_t *fill = nullptr;
    lv_obj_t *caption = nullptr;
    lv_timer_t *timer = nullptr;
    int32_t pill_x[4] = {};
    int32_t pill_y[4] = {};
    int32_t pill_w[4] = {};
    int32_t pill_full_h[4] = {};
    uint32_t start_ms = 0;
    bool active = false;
};

RoonLoader roon_loader_create(lv_obj_t *parent, uint32_t bg, uint32_t fg,
                              uint32_t muted, uint32_t accent, bool opaque = true);
void roon_loader_set_active(RoonLoader &loader, bool active);
void roon_loader_apply_theme(RoonLoader &loader, uint32_t bg, uint32_t fg,
                             uint32_t muted);
void roon_loader_destroy(RoonLoader &loader);
