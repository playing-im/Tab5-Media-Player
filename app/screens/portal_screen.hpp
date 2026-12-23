/* SPDX-License-Identifier: MIT */
#pragma once
#include "planner_screen.hpp"
#include "portal_diary_view.hpp"
#include "portal_events_view.hpp"
#include "portal_schedule_view.hpp"
#include "portal_video_view.hpp"
#include "screen.hpp"

#include <cstdint>
#include <functional>
#include <memory>

// T1 — one Portal screen with the five portal-home tabs. The Planner tab is
// the existing PlannerScreen; the other four are PortalTabView subclasses
// with the same chrome. There is no tab strip: each view's revealed top bar
// carries a section-menu icon (the current tab's glyph) left of nothing but
// the back chevron, and tapping it opens the five-tab menu over this screen.
// The bar + centre control hide after 7 s; each tab keeps its own centre
// control (week arrows for Planner/Schedule/Events/Diary, day arrows for
// Video).
enum class PortalTab {
    Planner = 0,
    Schedule = 1,
    Events = 2,
    Diary = 3,
    Video = 4,
};

class PortalScreen : public Screen {
public:
    explicit PortalScreen(PortalTab initial = PortalTab::Planner,
                          std::function<void()> on_avatar_click = {})
        : tab_(initial), on_avatar_click_(std::move(on_avatar_click)) {}

    void build() override;
    void onEnter() override;
    void onExit() override;
    void onAppear() override;
    void onDisappear() override;
    void show_tab(PortalTab tab);

    /** The live Portal screen, if one is built (voice tab-switch entry). */
    static PortalScreen *current() { return instance_; }

private:
    std::shared_ptr<Screen> ensure_view(PortalTab tab);
    void on_view_chrome(bool shown);
    void build_menu();
    void open_tab_menu(lv_obj_t *anchor);
    void close_tab_menu();
    void refresh_menu();
    void set_active_chrome_held(bool held);

    PortalTab tab_;
    std::function<void()> on_avatar_click_;
    std::shared_ptr<Screen> active_;
    std::shared_ptr<PlannerScreen> planner_;
    std::shared_ptr<PortalScheduleView> schedule_;
    std::shared_ptr<PortalEventsView> events_;
    std::shared_ptr<PortalDiaryView> diary_;
    std::shared_ptr<PortalVideoView> video_;
    lv_obj_t *menu_scrim_ = nullptr;
    lv_obj_t *menu_panel_ = nullptr;
    lv_obj_t *menu_rows_[5] = {};
    lv_obj_t *menu_icons_[5] = {};
    lv_obj_t *menu_labels_[5] = {};
    lv_obj_t *menu_checks_[5] = {};
    bool menu_open_ = false;
    static PortalScreen *instance_;
};
