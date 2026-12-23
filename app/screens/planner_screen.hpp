/* SPDX-License-Identifier: MIT */
#pragma once
#include "screen.hpp"
#include "voice/voice_wake_avatar.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// The planner board: the portal planner's week board, seven day columns of
// nine two-hour bands (6:00-24:00). The station serves the week as a flat
// feed (`GET /planning?member=&week=`); this screen draws it with the web
// planner's own geometry, palette and merge rule — same activity both hours
// of a band is one full-width block with one centred icon, two different
// activities are two half-cells with the seam on the hour line (Option A).
class PlannerScreen : public Screen {
public:
    explicit PlannerScreen(std::function<void()> on_avatar_click = {})
        : on_avatar_click_(std::move(on_avatar_click)) {}

    /** Optional hook the Portal screen uses to mirror its chrome state. */
    void set_on_chrome(std::function<void(bool)> callback) { on_chrome_ = std::move(callback); }
    /** Opens the Portal section menu anchored on the bar's menu icon. */
    void set_on_menu(std::function<void(lv_obj_t *)> callback) { on_menu_ = std::move(callback); }
    /** Keeps the chrome alive while the Portal section menu is open. */
    void set_chrome_held(bool held);

    void build() override;
    void onEnter() override;
    void onExit() override;

private:
    struct Cell {
        int d = 0;  // 0=MON .. 6=SUN
        int h = 0;  // hour of day (6..23)
        int g = 0;  // run id: equal g on adjacent hours is one activity
        int s = 0;  // run start hour
        int e = 0;  // run end hour (exclusive)
        std::string type;
        std::string title;
        std::string slug;
        std::string url;
        std::string status;
    };
    struct Snapshot {
        bool ok = false;
        std::string error;
        std::string week;
        std::string monday;
        std::string today;
        int number = 0;
        int year = 0;
        int today_d = -1;
        int hour = -1;  // current Shanghai hour (0..23)
        std::vector<std::string> dates;
        std::vector<Cell> cells;
    };
    struct HitTarget {
        int x1 = 0;
        int y1 = 0;
        int x2 = 0;
        int y2 = 0;
        int cell = -1;
    };
    struct FetchContext {
        std::weak_ptr<PlannerScreen> weak;
        uint32_t generation = 0;
        std::string week;
        std::string member;
    };

    static void fetch_task(void *arg);
    void start_fetch();
    void apply_snapshot(std::shared_ptr<Snapshot> snapshot);
    void rebuild_board();
    void update_week_label();
    void update_day_labels();
    void toggle_dates();
    void change_week(int delta);
    void open_detail(const Cell &cell);
    void close_detail();
    bool hit_test(const lv_point_t &point, int *cell_out) const;
    void show_chrome();
    void hide_chrome();

    lv_obj_t *bar_ = nullptr;
    lv_obj_t *week_group_ = nullptr;
    lv_obj_t *week_label_ = nullptr;
    lv_obj_t *board_ = nullptr;
    lv_obj_t *gesture_ = nullptr;
    lv_obj_t *detail_ = nullptr;
    lv_obj_t *day_label_[7] = {};
    VoiceWakeAvatar wake_avatar_;
    std::shared_ptr<Snapshot> snapshot_;
    std::vector<HitTarget> hits_;
    std::string week_request_;
    std::function<void()> on_avatar_click_;
    std::function<void(bool)> on_chrome_;
    std::function<void(lv_obj_t *)> on_menu_;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
    bool show_dates_ = false;
    bool swiped_ = false;
    lv_point_t press_ = {};
    lv_timer_t *chrome_timer_ = nullptr;
    bool chrome_visible_ = false;
    bool chrome_held_ = false;
    uint32_t chrome_until_ms_ = 0;

    // Last good feed, kept across screen instances: re-entering the planner
    // paints the last week (and its WK number) immediately, then refreshes
    // that same week in the background.
    static std::mutex cache_mutex_;
    static std::shared_ptr<Snapshot> cache_snapshot_;
};
