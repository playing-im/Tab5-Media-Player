/* SPDX-License-Identifier: MIT */
#pragma once

#include "lvgl.hpp"

#include <cstdint>

// The Watching.im session-gate loader: the five-bladed aperture indexing,
// the brand line and a soft indeterminate bar. Used while the shelf fetches
// its manifest and while the station prepares a video.
struct WatchingLoader {
    lv_obj_t *root = nullptr;
    lv_obj_t *mark = nullptr;
    lv_obj_t *brand = nullptr;
    lv_obj_t *caption = nullptr;
    lv_obj_t *track = nullptr;
    lv_obj_t *fill = nullptr;
    lv_timer_t *progress_timer = nullptr;
    bool active = false;
    bool completing = false;
};

WatchingLoader watching_loader_create(lv_obj_t *parent, uint32_t bg, uint32_t fg,
                                      uint32_t muted, bool opaque = true);
void watching_loader_set_caption(const WatchingLoader &loader, const char *caption);
void watching_loader_set_active(WatchingLoader &loader, bool active);
void watching_loader_complete(WatchingLoader &loader);
void watching_loader_set_accent(const WatchingLoader &loader, uint32_t accent);
void watching_loader_apply_theme(const WatchingLoader &loader, uint32_t bg, uint32_t fg,
                                 uint32_t muted);
void watching_loader_destroy(WatchingLoader &loader);
