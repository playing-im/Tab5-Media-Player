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
// with the same chrome. A slim five-tab strip lives in the revealed chrome
// (48 px under the top bar, hidden with it), so switching tabs never costs
// the board its full 720 px. The strip reveals with the active view's top
// bar and hides again after 7 s; each tab keeps its own centre control
// (week arrows for Planner/Events/Diary, day arrows for Schedule/Video).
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
    void set_strip_visible(bool visible);
    void refresh_chips();

    PortalTab tab_;
    std::function<void()> on_avatar_click_;
    std::shared_ptr<Screen> active_;
    std::shared_ptr<PlannerScreen> planner_;
    std::shared_ptr<PortalScheduleView> schedule_;
    std::shared_ptr<PortalEventsView> events_;
    std::shared_ptr<PortalDiaryView> diary_;
    std::shared_ptr<PortalVideoView> video_;
    lv_obj_t *strip_ = nullptr;
    lv_obj_t *chips_[5] = {};
    lv_obj_t *chip_labels_[5] = {};
    bool strip_visible_ = false;
    uint32_t strip_until_ms_ = 0;
    lv_timer_t *strip_timer_ = nullptr;
    static PortalScreen *instance_;
};
