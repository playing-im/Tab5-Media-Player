/* SPDX-License-Identifier: MIT */
#include "portal_ui.hpp"

#include "resources.h"
#include "widgets.hpp"

lv_obj_t *portal_plain(lv_obj_t *parent) {
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_clickable(obj, false);
    lv_obj_set_scrollable(obj, false);
    return obj;
}

lv_obj_t *portal_label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color) {
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_clickable(label, false);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, text);
    return label;
}

const lv_font_t *portal_body_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_BODY);
    return font ? font : &lv_font_montserrat_24;
}

const lv_font_t *portal_small_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_CAPTION);
    return font ? font : portal_body_font();
}

const char *portal_icon_for_type(const std::string &type) {
    struct Entry {
        const char *name;
        const char *icon;
    };
    static const Entry kIcons[] = {
        { "breakfast", PLAN_BREAKFAST }, { "coding", PLAN_CODING },
        { "coffee", PLAN_COFFEE },       { "collab", PLAN_COLLAB },
        { "demo", PLAN_DEMO },           { "drawing", PLAN_DRAWING },
        { "filming", PLAN_FILMING },     { "keeping", PLAN_KEEPING },
        { "listening", PLAN_LISTENING }, { "live", PLAN_LIVE },
        { "lunch", PLAN_LUNCH },         { "pitch", PLAN_PITCH },
        { "planning", PLAN_PLANNING },   { "playing", PLAN_PLAYING },
        { "promote", PLAN_PROMOTE },     { "reading", PLAN_READING },
        { "recruit", PLAN_RECRUIT },     { "release", PLAN_RELEASE },
        { "review", PLAN_REVIEW },       { "sharing", PLAN_SHARING },
        { "speaking", PLAN_SPEAKING },   { "swimming", PLAN_SWIMMING },
        { "thinking", PLAN_THINKING },   { "trying", PLAN_TRYING },
        { "walking", PLAN_WALKING },     { "watching", PLAN_WATCHING },
        { "winning", PLAN_WINNING },     { "writing", PLAN_WRITING },
        { "yoga", PLAN_YOGA },
    };
    for (const auto &entry : kIcons) {
        if (type == entry.name) return entry.icon;
    }
    return nullptr;
}
