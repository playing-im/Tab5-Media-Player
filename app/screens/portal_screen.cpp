/* SPDX-License-Identifier: MIT */
#include "portal_screen.hpp"

#include "portal_palette.hpp"
#include "portal_ui.hpp"
#include "resources.h"
#include "settings.hpp"
#include "widgets.hpp"

namespace {
constexpr uint32_t kStripHoldMs = 7000;
constexpr const char *kTabNames[5] = { "Planner", "Schedule", "Events", "Diary", "Video" };
}  // namespace

PortalScreen *PortalScreen::instance_ = nullptr;

std::shared_ptr<Screen> PortalScreen::ensure_view(PortalTab tab) {
    std::shared_ptr<Screen> view;
    switch (tab) {
        case PortalTab::Planner:
            if (!planner_) {
                planner_ = std::make_shared<PlannerScreen>(on_avatar_click_);
                planner_->set_on_chrome([this](bool shown) { on_view_chrome(shown); });
            }
            view = planner_;
            break;
        case PortalTab::Schedule:
            if (!schedule_) {
                schedule_ = std::make_shared<PortalScheduleView>();
                schedule_->set_on_chrome([this](bool shown) { on_view_chrome(shown); });
                schedule_->set_on_avatar_click(on_avatar_click_);
            }
            view = schedule_;
            break;
        case PortalTab::Events:
            if (!events_) {
                events_ = std::make_shared<PortalEventsView>();
                events_->set_on_chrome([this](bool shown) { on_view_chrome(shown); });
                events_->set_on_avatar_click(on_avatar_click_);
            }
            view = events_;
            break;
        case PortalTab::Diary:
            if (!diary_) {
                diary_ = std::make_shared<PortalDiaryView>();
                diary_->set_on_chrome([this](bool shown) { on_view_chrome(shown); });
                diary_->set_on_avatar_click(on_avatar_click_);
            }
            view = diary_;
            break;
        case PortalTab::Video:
            if (!video_) {
                video_ = std::make_shared<PortalVideoView>();
                video_->set_on_chrome([this](bool shown) { on_view_chrome(shown); });
                video_->set_on_avatar_click(on_avatar_click_);
            }
            view = video_;
            break;
    }
    if (!view->root_) {
        // Child views live under the Portal screen's own root, so leaving the
        // Portal screen destroys them with it. They are built once and then
        // hidden/shown across tab switches.
        view->root_ = lv_obj_create(root_);
        lv_obj_set_size(view->root_, LV_PCT(100), LV_PCT(100));
        view->build();
        lv_obj_set_hidden(view->root_, true);
    }
    return view;
}

void PortalScreen::build() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    lv_obj_set_size(root_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(root_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_scrollable(root_, false);

    strip_ = lv_container_create(root_);
    lv_obj_set_size(strip_, LV_PCT(100), 48);
    lv_obj_set_pos(strip_, 0, 80);
    lv_obj_set_style_bg_color(strip_, lv_color_hex(p.solid), 0);
    lv_obj_set_style_bg_opa(strip_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(strip_, lv_color_hex(p.rule), 0);
    lv_obj_set_style_border_width(strip_, 1, 0);
    lv_obj_set_style_border_side(strip_, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_pad_column(strip_, 4, 0);
    lv_obj_set_flex_flow(strip_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(strip_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    for (int i = 0; i < 5; i++) {
        lv_obj_t *chip = portal_plain(strip_);
        lv_obj_set_size(chip, LV_SIZE_CONTENT, 36);
        lv_obj_set_style_pad_hor(chip, 18, 0);
        lv_obj_set_style_radius(chip, 8, 0);
        lv_obj_set_clickable(chip, true);
        lv_obj_add_event_fn(chip, LV_EVENT_CLICKED, [this, i](lv_event_t *) {
            show_tab(static_cast<PortalTab>(i));
        });
        chips_[i] = chip;
        chip_labels_[i] = portal_label(chip, kTabNames[i], portal_body_font(), p.muted);
    }
    lv_obj_set_hidden(strip_, true);

    active_ = ensure_view(tab_);
    lv_obj_set_hidden(active_->root_, false);
    refresh_chips();
    instance_ = this;
}

void PortalScreen::onEnter() {
    if (active_) active_->onEnter();
    if (!strip_timer_) {
        strip_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<PortalScreen *>(lv_timer_get_user_data(timer));
            if (self->strip_visible_ && self->strip_until_ms_ &&
                lv_tick_get() >= self->strip_until_ms_) {
                self->set_strip_visible(false);
            }
        }, 200, this);
    }
}

void PortalScreen::onExit() {
    if (active_) active_->onExit();
    if (strip_timer_) {
        lv_timer_delete(strip_timer_);
        strip_timer_ = nullptr;
    }
    set_strip_visible(false);
    if (instance_ == this) instance_ = nullptr;
}

void PortalScreen::onAppear() {
    if (active_) active_->onAppear();
    if (strip_visible_) lv_obj_move_foreground(strip_);
}

void PortalScreen::onDisappear() {
    if (active_) active_->onDisappear();
}

void PortalScreen::show_tab(PortalTab tab) {
    if (tab == tab_ && active_) {
        set_strip_visible(false);
        return;
    }
    if (active_) {
        active_->onExit();
        lv_obj_set_hidden(active_->root_, true);
    }
    tab_ = tab;
    active_ = ensure_view(tab_);
    lv_obj_set_hidden(active_->root_, false);
    refresh_chips();
    active_->onEnter();
    if (strip_visible_) {
        lv_obj_move_foreground(strip_);
        strip_until_ms_ = lv_tick_get() + kStripHoldMs;
    }
}

void PortalScreen::on_view_chrome(bool shown) {
    set_strip_visible(shown);
    if (shown) strip_until_ms_ = lv_tick_get() + kStripHoldMs;
}

void PortalScreen::set_strip_visible(bool visible) {
    if (!strip_) return;
    if (strip_visible_ == visible) return;
    strip_visible_ = visible;
    lv_obj_set_hidden(strip_, !visible);
    if (visible) {
        refresh_chips();
        lv_obj_move_foreground(strip_);
        strip_until_ms_ = lv_tick_get() + kStripHoldMs;
    } else {
        strip_until_ms_ = 0;
    }
}

void PortalScreen::refresh_chips() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    for (int i = 0; i < 5; i++) {
        const bool active = static_cast<int>(tab_) == i;
        if (chips_[i]) {
            lv_obj_set_style_bg_color(chips_[i], lv_color_hex(active ? p.accent : p.solid), 0);
            lv_obj_set_style_bg_opa(chips_[i], active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        if (chip_labels_[i]) {
            lv_obj_set_style_text_color(chip_labels_[i],
                                        lv_color_hex(active ? p.bg : p.muted), 0);
        }
    }
}
