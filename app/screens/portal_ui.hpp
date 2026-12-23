/* SPDX-License-Identifier: MIT */
#pragma once

#include "lvgl.hpp"

#include <cstdint>
#include <string>

// Small LVGL helpers shared by the Portal tab views (same shapes the
// planner screen uses: styleless containers and non-clickable labels).
lv_obj_t *portal_plain(lv_obj_t *parent);
lv_obj_t *portal_label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color);
const lv_font_t *portal_body_font();
const lv_font_t *portal_small_font();
const char *portal_icon_for_type(const std::string &type);
