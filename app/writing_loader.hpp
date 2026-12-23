/* SPDX-License-Identifier: MIT */
#pragma once

#include "lvgl.hpp"

#include <cstdint>

// One complete fill → pulse/ripple → drain entrance. A fast poster may not
// cut this short; a slow poster simply arrives after it.
inline constexpr uint32_t WRITING_LOADER_CYCLE_MS = 4400;

// writing.im V4, Ink Fill: the favicon's nib fills from its tip in five
// staggered colour bands, the breather hole pulses, then three fine ripples
// fade out. One reusable 120×120 RGB565A8 image is rasterised in PSRAM; no
// PNG sequence is added to the nearly-full resources partition.
struct WritingLoader {
    lv_obj_t *root = nullptr;
    lv_obj_t *mark = nullptr;
    lv_obj_t *caption = nullptr;
    lv_timer_t *timer = nullptr;
    lv_image_dsc_t mark_dsc = {};
    uint8_t *mark_data = nullptr;
    uint32_t start_ms = 0;
    bool active = false;
};

WritingLoader writing_loader_create(lv_obj_t *parent, uint32_t bg, uint32_t fg, bool opaque = true);
void writing_loader_set_caption(WritingLoader &loader, const char *caption);
void writing_loader_set_active(WritingLoader &loader, bool active);
void writing_loader_destroy(WritingLoader &loader);
