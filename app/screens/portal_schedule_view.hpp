/* SPDX-License-Identifier: MIT */
#pragma once
#include "portal_tab_view.hpp"
#include "resources.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

// S-B — the signed-in home's Schedule tab as a day agenda: a Planner-style
// day header row (MON..SUN, today tinted, selected day underlined), an
// icon-only column header (time / task / status) and the selected day's rows
// (time / task icon / task / status). The running rows are highlighted, the
// completed rows dimmed; multiple running rows are grouped together at the
// top. When the day has more rows than fit, vertical drags scroll the list
// (a downward swipe at the top still returns to the shelf). Data is the
// station's /schedule feed (the portal planning.json schedules). Read only: a
// tap on a row opens the detail sheet instead of the web's checkbox/editor.
class PortalScheduleView : public PortalTabView {
public:
    void build() override { build_view("Schedule", TABLER_CLOCK); }

protected:
    void build_content() override;
    void enter_content() override;
    void exit_content() override;
    bool on_tap(const lv_point_t &point) override;
    void on_swipe(int direction) override { change_day(direction); }
    void on_center_step(int delta) override { change_week(delta); }
    bool begin_vertical_drag(const lv_point_t &press, const lv_point_t &point) override;
    void on_vertical_drag(const lv_point_t &point) override;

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
    void update_week_label();
    void update_day_header();
    void reset_scroll();
    void apply_scroll(int offset);
    void update_scrollbar();
    bool is_current(const Row &row) const;
    static int minutes_of(const std::string &hhmm);

    lv_obj_t *day_header_ = nullptr;
    lv_obj_t *day_cells_[7] = {};
    lv_obj_t *day_labels_[7] = {};
    lv_obj_t *day_underlines_[7] = {};
    lv_obj_t *header_ = nullptr;
    lv_obj_t *rows_clip_ = nullptr;
    lv_obj_t *rows_container_ = nullptr;
    lv_obj_t *scroll_thumb_ = nullptr;
    lv_obj_t *empty_label_ = nullptr;
    std::vector<Row> visible_rows_;
    std::vector<lv_obj_t *> row_objects_;
    std::shared_ptr<Snapshot> snapshot_;
    std::string week_request_;
    int day_index_ = -1;
    int scroll_offset_ = 0;
    int scroll_min_ = 0;
    int content_height_ = 0;
    int drag_last_y_ = 0;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
};
