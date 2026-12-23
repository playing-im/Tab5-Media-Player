/* SPDX-License-Identifier: MIT */
#pragma once
#include "portal_tab_view.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

// E-A — the visitor home's Events tab as a week board: a goal strip, seven
// day columns of three half-day bands (morning / noon / afternoon), an
// all-day event spanning its column, the today column tinted. Data is the
// station's /events feed (portal planning.json events + the month's goal).
// Read only: a tap on a cell opens the detail sheet.
class PortalEventsView : public PortalTabView {
public:
    void build() override { build_view("Events"); }

protected:
    void build_content() override;
    void enter_content() override { start_fetch(); }
    void exit_content() override;
    bool on_tap(const lv_point_t &point) override;
    void on_swipe(int direction) override { change_week(direction); }
    void on_center_step(int delta) override { change_week(delta); }

private:
    struct Cell {
        int d = 0, b = 0, ad = 0;
        std::string type, title, summary, time, channel, segment, status, url;
    };
    struct Snapshot {
        bool ok = false;
        std::string error, week, monday, today, goal_title, goal_summary;
        int number = 0, year = 0, today_d = -1;
        std::vector<std::string> dates;
        std::vector<Cell> cells;
    };
    struct FetchContext {
        std::weak_ptr<PortalEventsView> weak;
        uint32_t generation = 0;
        std::string week, member;
    };

    static void fetch_task(void *arg);
    void start_fetch();
    void apply_snapshot(std::shared_ptr<Snapshot> snapshot);
    void rebuild_board();
    void change_week(int delta);
    void update_week_label();
    void draw_cell(lv_obj_t *parent, const Cell *cell, int band, int height);

    lv_obj_t *goal_strip_ = nullptr;
    lv_obj_t *goal_title_ = nullptr;
    lv_obj_t *goal_summary_ = nullptr;
    lv_obj_t *header_row_ = nullptr;
    lv_obj_t *board_ = nullptr;
    lv_obj_t *empty_label_ = nullptr;
    lv_obj_t *day_headers_[7] = {};
    std::vector<Cell> cell_values_;
    std::vector<lv_obj_t *> cell_objects_;
    std::shared_ptr<Snapshot> snapshot_;
    std::string week_request_;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
};
