/* SPDX-License-Identifier: MIT */
#pragma once

#include "lvgl.hpp"

#include <cstdint>
#include <string>

// The Portal screens share the planner board's palette: dark is the web
// planner's own, light is the app's stone light theme. Same values as
// planner_screen.cpp's palette_for(), kept in one place for the new tabs.
struct PortalPalette {
    uint32_t bg = 0x1B1815;
    uint32_t solid = 0x3B3C45;
    uint32_t rule = 0x54585D;
    uint32_t text = 0xF4EDE2;
    uint32_t muted = 0xC4B4A4;
    uint32_t accent = 0x38BDF8;
    uint32_t underline = 0xFCD34D;
    uint32_t today_bg = 0x292524;
    lv_opa_t empty_opa = LV_OPA_20;
};

PortalPalette portal_palette_for(bool benben, bool dark);
uint32_t portal_status_color(const std::string &status);
