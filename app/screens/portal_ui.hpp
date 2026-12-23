/* SPDX-License-Identifier: MIT */
#pragma once

#include "lvgl.hpp"

#include <cstdint>
#include <functional>
#include <string>

// Small LVGL helpers shared by the Portal tab views (same shapes the
// planner screen uses: styleless containers and non-clickable labels).
lv_obj_t *portal_plain(lv_obj_t *parent);
lv_obj_t *portal_label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color);
const lv_font_t *portal_body_font();
const lv_font_t *portal_small_font();
const lv_font_t *portal_title_font();
const char *portal_icon_for_type(const std::string &type);

// Portal top bar: the back chevron and the section menu are two separate
// 72 px targets (the tab title text is gone; the menu icon is the current
// tab's glyph). Non-Portal screens keep the merged "< Title" back button
// from media_top_bar_build().
struct PortalBar {
    lv_obj_t *back_button = nullptr;
    lv_obj_t *menu_button = nullptr;
    lv_obj_t *menu_icon = nullptr;
};
PortalBar portal_bar_build(lv_obj_t *bar, const char *menu_icon, lv_color_t icon_color,
                           std::function<void()> on_back,
                           std::function<void(lv_obj_t *)> on_menu);
