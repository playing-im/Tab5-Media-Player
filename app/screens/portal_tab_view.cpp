/* SPDX-License-Identifier: MIT */
#include "portal_tab_view.hpp"

#include "eco_screen.hpp"
#include "media_controls.hpp"
#include "portal_palette.hpp"
#include "portal_ui.hpp"
#include "resources.h"
#include "screen_manager.hpp"
#include "settings.hpp"
#include "widgets.hpp"

#include <cstdlib>

namespace {
constexpr int kTopBarHeight = 80;
constexpr uint32_t kChromeHoldMs = 7000;
}  // namespace

void PortalTabView::build_view(const char *title, const char *menu_icon) {
    title_ = title;
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    const lv_color_t arrow_color =
        settings_shelf_dark() ? lv_color_white() : lv_color_hex(p.text);
    lv_obj_set_size(root_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(root_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(p.text), 0);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_scrollable(root_, false);

    gesture_ = lv_obj_create(root_);
    lv_obj_set_size(gesture_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(gesture_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(gesture_, 0, 0);
    lv_obj_set_style_pad_all(gesture_, 0, 0);
    lv_obj_set_clickable(gesture_, true);
    lv_obj_set_scrollable(gesture_, false);
    lv_obj_add_event_fn(gesture_, LV_EVENT_PRESSED, [this](lv_event_t *event) {
        swiped_ = false;
        vertical_drag_ = false;
        lv_indev_t *indev = lv_event_get_indev(event);
        if (indev) lv_indev_get_point(indev, &press_);
    });
    lv_obj_add_event_fn(gesture_, LV_EVENT_PRESSING, [this](lv_event_t *event) {
        if (swiped_) return;
        lv_indev_t *indev = lv_event_get_indev(event);
        if (!indev) return;
        lv_point_t point = {};
        lv_indev_get_point(indev, &point);
        if (vertical_drag_) {
            on_vertical_drag(point);
            return;
        }
        const int32_t dx = point.x - press_.x;
        const int32_t dy = point.y - press_.y;
        if (std::abs(dy) >= 12 && std::abs(dy) > std::abs(dx) &&
            begin_vertical_drag(press_, point)) {
            vertical_drag_ = true;
            on_vertical_drag(point);
            return;
        }
        if (std::abs(dy) >= 100 && std::abs(dy) > std::abs(dx)) {
            swiped_ = true;
            if (dy > 0) {
                close_detail();
                screen_manager.pop();
            }
            return;
        }
        if (std::abs(dx) < 100 || std::abs(dx) <= std::abs(dy)) return;
        swiped_ = true;
        close_detail();
        on_swipe(dx > 0 ? 1 : -1);
    });
    lv_obj_add_event_fn(gesture_, LV_EVENT_CLICKED, [this](lv_event_t *event) {
        if (swiped_ || vertical_drag_) return;
        lv_point_t point = press_;
        lv_indev_t *indev = lv_event_get_indev(event);
        if (indev) lv_indev_get_point(indev, &point);
        if (on_tap(point)) return;
        if (chrome_visible_) {
            hide_chrome();
        } else {
            show_chrome();
        }
    });

    bar_ = lv_container_create(root_);
    lv_obj_set_size(bar_, LV_PCT(100), kTopBarHeight);
    lv_obj_set_pos(bar_, 0, 0);
    lv_obj_set_style_bg_color(bar_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(bar_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(bar_, lv_color_hex(p.rule), 0);
    lv_obj_set_style_border_width(bar_, 1, 0);
    lv_obj_set_style_border_side(bar_, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_pad_all(bar_, 0, 0);
    lv_obj_set_clickable(bar_, true);
    lv_obj_add_event_fn(bar_, LV_EVENT_CLICKED, [this](lv_event_t *) { show_chrome(); });
    if (menu_icon) {
        portal_bar_build(bar_, menu_icon, arrow_color, [] { screen_manager.pop(); },
                         [this](lv_obj_t *anchor) {
                             if (on_menu_) on_menu_(anchor);
                         });
    } else {
        media_top_bar_build(bar_, title_.c_str(), [] { screen_manager.pop(); }, nullptr);
    }

    center_group_ = portal_plain(root_);
    lv_obj_set_size(center_group_, LV_SIZE_CONTENT, 72);
    lv_obj_align(center_group_, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_flex_flow(center_group_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(center_group_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(center_group_, 14, 0);
    lv_obj_set_clickable(center_group_, true);
    lv_obj_add_event_fn(center_group_, LV_EVENT_CLICKED, [this](lv_event_t *) { show_chrome(); });

    lv_obj_t *prev = media_icon_button(center_group_, 72, &icon_48, TABLER_CIRCLE_ARROW_LEFT,
                                       arrow_color);
    lv_obj_add_event_fn(prev, LV_EVENT_CLICKED, [this](lv_event_t *) { on_center_step(-1); });
    center_label_ = portal_label(center_group_, " ", portal_body_font(), p.text);
    lv_obj_set_width(center_label_, 128);
    lv_obj_set_style_text_align(center_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *next = media_icon_button(center_group_, 72, &icon_48, TABLER_CIRCLE_ARROW_RIGHT,
                                       arrow_color);
    lv_obj_add_event_fn(next, LV_EVENT_CLICKED, [this](lv_event_t *) { on_center_step(1); });

    if (on_avatar_click_) wake_avatar_.set_on_click(on_avatar_click_);
    wake_avatar_.create(root_);
    wake_avatar_.set_margins(18, (kTopBarHeight - 64) / 2);
    wake_avatar_.refresh_theme(settings_shelf_dark(), settings_shelf_benben());

    build_content();
    hide_chrome();
}

void PortalTabView::onEnter() {
    eco_screen::hold_awake(true);
    chrome_held_ = false;
    wake_avatar_.refresh_theme(settings_shelf_dark(), settings_shelf_benben());
    // Every tab enters with its chrome hidden: switching back to a tab whose
    // chrome was revealed before leaving must not leave a stale bar without
    // the Portal tab strip.
    hide_chrome();
    if (!chrome_timer_) {
        chrome_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<PortalTabView *>(lv_timer_get_user_data(timer));
            if (self->chrome_visible_ && !self->chrome_held_ &&
                lv_tick_get() >= self->chrome_until_ms_) {
                self->hide_chrome();
            }
        }, 200, this);
    }
    enter_content();
}

void PortalTabView::onExit() {
    eco_screen::hold_awake(false);
    chrome_held_ = false;
    if (chrome_timer_) {
        lv_timer_delete(chrome_timer_);
        chrome_timer_ = nullptr;
    }
    close_detail();
    wake_avatar_.destroy();
    exit_content();
}

void PortalTabView::onAppear() {
    wake_avatar_.refresh_theme(settings_shelf_dark(), settings_shelf_benben());
}

void PortalTabView::set_center_text(const std::string &text) {
    if (center_label_) lv_label_set_text(center_label_, text.c_str());
}

void PortalTabView::show_chrome() {
    if (!bar_ || !center_group_) return;
    lv_obj_set_hidden(bar_, false);
    lv_obj_set_hidden(center_group_, false);
    // Content (e.g. a full-page diary image) is created after the bar: raise
    // the chrome above it, or a revealed bar would hide behind the page.
    lv_obj_move_foreground(bar_);
    lv_obj_move_foreground(center_group_);
    wake_avatar_.raise();
    chrome_visible_ = true;
    chrome_until_ms_ = lv_tick_get() + kChromeHoldMs;
    wake_avatar_.flash(kChromeHoldMs);
    if (on_chrome_) on_chrome_(true);
}

void PortalTabView::hide_chrome() {
    if (bar_) lv_obj_set_hidden(bar_, true);
    if (center_group_) lv_obj_set_hidden(center_group_, true);
    chrome_visible_ = false;
    wake_avatar_.clear_flash();
    if (on_chrome_) on_chrome_(false);
}

void PortalTabView::set_chrome_held(bool held) {
    chrome_held_ = held;
    if (!held && chrome_visible_) chrome_until_ms_ = lv_tick_get() + kChromeHoldMs;
}

void PortalTabView::open_detail(const std::string &type, const std::string &title,
                                const std::vector<DetailLine> &lines, const std::string &status) {
    close_detail();
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    detail_ = lv_obj_create(root_);
    lv_obj_remove_style_all(detail_);
    lv_obj_set_size(detail_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(detail_, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(detail_, LV_OPA_60, 0);
    lv_obj_set_clickable(detail_, true);
    lv_obj_set_scrollable(detail_, false);
    lv_obj_add_event_fn(detail_, LV_EVENT_CLICKED, [this](lv_event_t *) { close_detail(); });

    lv_obj_t *card = portal_plain(detail_);
    lv_obj_set_size(card, 760, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_hex(p.solid), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_set_style_pad_all(card, 28, 0);
    lv_obj_set_style_pad_row(card, 14, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_center(card);

    lv_obj_t *type_row = portal_plain(card);
    lv_obj_set_size(type_row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(type_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(type_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(type_row, 12, 0);
    if (const char *icon = portal_icon_for_type(type)) {
        portal_label(type_row, icon, &icon_24, p.text);
    }
    portal_label(type_row, type.empty() ? "activity" : type.c_str(), portal_body_font(), p.muted);
    if (!status.empty()) {
        lv_obj_t *dot = portal_plain(type_row);
        lv_obj_set_size(dot, 10, 10);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(portal_status_color(status)), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        portal_label(type_row, status.c_str(), portal_body_font(), p.muted);
    }

    if (!title.empty()) {
        lv_obj_t *label = portal_label(card, title.c_str(), portal_body_font(), p.text);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
    }
    for (const DetailLine &line : lines) {
        lv_obj_t *label = portal_label(card, line.text.c_str(), portal_body_font(),
                                       line.muted ? p.muted : p.text);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
    }
}

void PortalTabView::close_detail() {
    if (detail_) {
        lv_obj_delete(detail_);
        detail_ = nullptr;
    }
}
