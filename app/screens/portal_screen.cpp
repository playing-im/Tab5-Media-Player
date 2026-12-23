/* SPDX-License-Identifier: MIT */
#include "portal_screen.hpp"

#include "portal_palette.hpp"
#include "portal_ui.hpp"
#include "resources.h"
#include "settings.hpp"

namespace {
constexpr const char *kTabNames[5] = { "Planner", "Schedule", "Events", "Diary", "Video" };
const char *const kTabIcons[5] = {
    TABLER_LAYOUT_GRID, TABLER_CLOCK, TABLER_LIST, TABLER_BOOK, TABLER_VIDEO,
};
}  // namespace

PortalScreen *PortalScreen::instance_ = nullptr;

std::shared_ptr<Screen> PortalScreen::ensure_view(PortalTab tab) {
    std::shared_ptr<Screen> view;
    switch (tab) {
        case PortalTab::Planner:
            if (!planner_) {
                planner_ = std::make_shared<PlannerScreen>(on_avatar_click_);
                planner_->set_on_chrome([this](bool shown) { on_view_chrome(shown); });
                planner_->set_on_menu([this](lv_obj_t *anchor) { open_tab_menu(anchor); });
            }
            view = planner_;
            break;
        case PortalTab::Schedule:
            if (!schedule_) {
                schedule_ = std::make_shared<PortalScheduleView>();
                schedule_->set_on_chrome([this](bool shown) { on_view_chrome(shown); });
                schedule_->set_on_menu([this](lv_obj_t *anchor) { open_tab_menu(anchor); });
                schedule_->set_on_avatar_click(on_avatar_click_);
            }
            view = schedule_;
            break;
        case PortalTab::Events:
            if (!events_) {
                events_ = std::make_shared<PortalEventsView>();
                events_->set_on_chrome([this](bool shown) { on_view_chrome(shown); });
                events_->set_on_menu([this](lv_obj_t *anchor) { open_tab_menu(anchor); });
                events_->set_on_avatar_click(on_avatar_click_);
            }
            view = events_;
            break;
        case PortalTab::Diary:
            if (!diary_) {
                diary_ = std::make_shared<PortalDiaryView>();
                diary_->set_on_chrome([this](bool shown) { on_view_chrome(shown); });
                diary_->set_on_menu([this](lv_obj_t *anchor) { open_tab_menu(anchor); });
                diary_->set_on_avatar_click(on_avatar_click_);
            }
            view = diary_;
            break;
        case PortalTab::Video:
            if (!video_) {
                video_ = std::make_shared<PortalVideoView>();
                video_->set_on_chrome([this](bool shown) { on_view_chrome(shown); });
                video_->set_on_menu([this](lv_obj_t *anchor) { open_tab_menu(anchor); });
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
        // The LVGL default theme gives every lv_obj a card style (radius +
        // grey border + padding); the full-screen Portal views remove it so
        // their content reaches the panel edge (the Diary image had a rounded
        // white frame drawn over it by that theme border).
        lv_obj_remove_style_all(view->root_);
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

    active_ = ensure_view(tab_);
    lv_obj_set_hidden(active_->root_, false);
    build_menu();
    instance_ = this;
}

void PortalScreen::build_menu() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    menu_scrim_ = portal_plain(root_);
    lv_obj_set_size(menu_scrim_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(menu_scrim_, 0, 0);
    lv_obj_set_clickable(menu_scrim_, true);
    lv_obj_add_event_fn(menu_scrim_, LV_EVENT_CLICKED, [this](lv_event_t *event) {
        if (lv_event_get_target(event) == menu_scrim_) close_tab_menu();
    });

    menu_panel_ = portal_plain(menu_scrim_);
    lv_obj_set_size(menu_panel_, 320, LV_SIZE_CONTENT);
    lv_obj_set_pos(menu_panel_, 24, 84);
    lv_obj_set_style_bg_color(menu_panel_, lv_color_hex(p.solid), 0);
    lv_obj_set_style_bg_opa(menu_panel_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(menu_panel_, lv_color_hex(p.rule), 0);
    lv_obj_set_style_border_width(menu_panel_, 1, 0);
    lv_obj_set_style_radius(menu_panel_, 16, 0);
    lv_obj_set_style_pad_all(menu_panel_, 8, 0);
    lv_obj_set_style_pad_row(menu_panel_, 4, 0);
    lv_obj_set_style_shadow_width(menu_panel_, 24, 0);
    lv_obj_set_style_shadow_color(menu_panel_, lv_color_black(), 0);
    lv_obj_set_style_shadow_opa(menu_panel_, LV_OPA_20, 0);
    lv_obj_set_clickable(menu_panel_, true);
    lv_obj_set_flex_flow(menu_panel_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(menu_panel_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    for (int i = 0; i < 5; i++) {
        lv_obj_t *row = portal_plain(menu_panel_);
        lv_obj_set_size(row, LV_PCT(100), 56);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_pad_hor(row, 12, 0);
        lv_obj_set_style_pad_column(row, 12, 0);
        lv_obj_set_clickable(row, true);
        lv_obj_set_style_bg_color(row, lv_color_hex(p.rule), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_40, LV_STATE_PRESSED);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_add_event_fn(row, LV_EVENT_CLICKED, [this, i](lv_event_t *) {
            close_tab_menu();
            show_tab(static_cast<PortalTab>(i));
        });
        menu_rows_[i] = row;

        menu_icons_[i] = portal_label(row, kTabIcons[i], &icon_36, p.text);
        lv_obj_set_width(menu_icons_[i], 36);
        lv_obj_set_style_text_align(menu_icons_[i], LV_TEXT_ALIGN_CENTER, 0);
        menu_labels_[i] = portal_label(row, kTabNames[i], portal_body_font(), p.text);
        lv_obj_set_flex_grow(menu_labels_[i], 1);
        menu_checks_[i] = portal_label(row, TABLER_CIRCLE_CHECK, &icon_36, p.accent);
    }
    lv_obj_set_hidden(menu_scrim_, true);
    refresh_menu();
}

void PortalScreen::refresh_menu() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    for (int i = 0; i < 5; i++) {
        const bool active = static_cast<int>(tab_) == i;
        if (menu_rows_[i]) {
            lv_obj_set_style_bg_color(menu_rows_[i], lv_color_hex(p.today_bg), 0);
            lv_obj_set_style_bg_opa(menu_rows_[i], active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        if (menu_icons_[i]) {
            lv_obj_set_style_text_color(menu_icons_[i],
                                        lv_color_hex(active ? p.accent : p.text), 0);
        }
        if (menu_labels_[i]) {
            lv_obj_set_style_text_color(menu_labels_[i],
                                        lv_color_hex(active ? p.accent : p.text), 0);
        }
        if (menu_checks_[i]) lv_obj_set_hidden(menu_checks_[i], !active);
    }
}

void PortalScreen::open_tab_menu(lv_obj_t *anchor) {
    (void)anchor;
    if (menu_open_ || !menu_scrim_) return;
    menu_open_ = true;
    refresh_menu();
    lv_obj_set_hidden(menu_scrim_, false);
    lv_obj_move_foreground(menu_scrim_);
    set_active_chrome_held(true);
}

void PortalScreen::close_tab_menu() {
    if (!menu_open_) return;
    menu_open_ = false;
    if (menu_scrim_) lv_obj_set_hidden(menu_scrim_, true);
    set_active_chrome_held(false);
}

void PortalScreen::set_active_chrome_held(bool held) {
    switch (tab_) {
        case PortalTab::Planner:
            if (planner_) planner_->set_chrome_held(held);
            break;
        case PortalTab::Schedule:
            if (schedule_) schedule_->set_chrome_held(held);
            break;
        case PortalTab::Events:
            if (events_) events_->set_chrome_held(held);
            break;
        case PortalTab::Diary:
            if (diary_) diary_->set_chrome_held(held);
            break;
        case PortalTab::Video:
            if (video_) video_->set_chrome_held(held);
            break;
    }
}

void PortalScreen::onEnter() {
    close_tab_menu();
    if (active_) active_->onEnter();
}

void PortalScreen::onExit() {
    close_tab_menu();
    if (active_) active_->onExit();
    if (instance_ == this) instance_ = nullptr;
}

void PortalScreen::onAppear() {
    if (active_) active_->onAppear();
    if (menu_open_ && menu_scrim_) lv_obj_move_foreground(menu_scrim_);
}

void PortalScreen::onDisappear() {
    if (active_) active_->onDisappear();
}

void PortalScreen::show_tab(PortalTab tab) {
    if (tab == tab_ && active_) {
        close_tab_menu();
        return;
    }
    close_tab_menu();
    if (active_) {
        active_->onExit();
        lv_obj_set_hidden(active_->root_, true);
    }
    tab_ = tab;
    active_ = ensure_view(tab_);
    lv_obj_set_hidden(active_->root_, false);
    if (menu_scrim_) lv_obj_set_hidden(menu_scrim_, true);
    active_->onEnter();
}

void PortalScreen::on_view_chrome(bool shown) {
    if (!shown) close_tab_menu();
}
