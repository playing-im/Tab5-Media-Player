/* SPDX-License-Identifier: MIT */
#pragma once
#include "portal_tab_view.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

// S-B — the signed-in home's Schedule tab as a day agenda: a week strip of
// seven day chips, then the selected day's rows (time / task / status), the
// running row accented and completed rows dimmed. Data is the station's
// /schedule feed (the portal planning.json schedules). Read only: a tap on a
// row opens the detail sheet instead of the web's checkbox/editor.
class PortalScheduleView : public PortalTabView {
public:
    void build() override { build_view("Schedule"); }

protected:
    void build_content() override;
    void enter_content() override;
    void exit_content() override;
    bool on_tap(const lv_point_t &point) override;
    void on_swipe(int direction) override { change_day(direction); }
    void on_center_step(int delta) override { change_day(delta); }

private:
    struct Row {
        int d = 0;
        std::string date, start, end, type, title, slug, url, status;
        int completed = 0;
    };
    struct Snapshot {
        bool ok = false;
        std::string error, week, monday, today;
        int number = 0, year = 0, today_d = -1, minute = -1;
        std::vector<std::string> dates;
        std::vector<Row> rows;
    };
    struct FetchContext {
        std::weak_ptr<PortalScheduleView> weak;
        uint32_t generation = 0;
        std::string week, member;
    };

    static void fetch_task(void *arg);
    void start_fetch();
    void apply_snapshot(std::shared_ptr<Snapshot> snapshot);
    void rebuild();
    void change_day(int delta);
    void change_week(int delta);
    void select_day(int index);
    void update_center();
    bool is_current(const Row &row) const;
    static int minutes_of(const std::string &hhmm);

    lv_obj_t *week_strip_ = nullptr;
    lv_obj_t *header_ = nullptr;
    lv_obj_t *rows_container_ = nullptr;
    lv_obj_t *empty_label_ = nullptr;
    lv_obj_t *day_chips_[7] = {};
    lv_obj_t *day_chip_weekday_[7] = {};
    lv_obj_t *day_chip_date_[7] = {};
    std::vector<Row> visible_rows_;
    std::vector<lv_obj_t *> row_objects_;
    std::shared_ptr<Snapshot> snapshot_;
    std::string week_request_;
    int day_index_ = -1;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
};
