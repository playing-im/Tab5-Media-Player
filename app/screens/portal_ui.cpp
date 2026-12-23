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

const lv_font_t *portal_title_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_TITLE);
    return font ? font : portal_body_font();
}

PortalBar portal_bar_build(lv_obj_t *bar, const char *menu_icon, lv_color_t icon_color,
                           std::function<void()> on_back,
                           std::function<void(lv_obj_t *)> on_menu) {
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(bar, 8, 0);
    lv_obj_set_style_pad_column(bar, 8, 0);

    auto make_button = [&](const char *glyph) {
        lv_obj_t *button = lv_button_create(bar, LV_BUTTON_STYLE_PLAIN);
        lv_obj_set_size(button, 72, 72);
        lv_obj_set_style_pad_all(button, 0, 0);
        lv_obj_set_style_radius(button, 16, 0);
        lv_obj_set_style_bg_color(button, lv_color_white(), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(button, LV_OPA_20, LV_STATE_PRESSED);
        lv_obj_set_style_text_color(button, icon_color, 0);
        lv_obj_t *label = lv_label_create(button);
        lv_obj_set_clickable(label, false);
        lv_obj_set_style_text_font(label, &icon_36, 0);
        lv_obj_set_style_text_color(label, icon_color, 0);
        lv_label_set_text(label, glyph);
        lv_obj_center(label);
        return button;
    };

    PortalBar result;
    result.back_button = make_button(TABLER_CHEVRON_LEFT);
    lv_obj_set_ext_click_area(result.back_button, 4);
    lv_obj_add_event_fn(result.back_button, LV_EVENT_CLICKED,
                        [on_back](lv_event_t *) {
                            if (on_back) on_back();
                        });

    result.menu_button = make_button(menu_icon ? menu_icon : TABLER_LAYOUT_GRID);
    result.menu_icon = lv_obj_get_child(result.menu_button, 0);
    lv_obj_set_ext_click_area(result.menu_button, 4);
    lv_obj_add_event_fn(result.menu_button, LV_EVENT_CLICKED,
                        [on_menu, button = result.menu_button](lv_event_t *) {
                            if (on_menu) on_menu(button);
                        });
    return result;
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
