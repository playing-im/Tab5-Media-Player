/* SPDX-License-Identifier: MIT */
#pragma once
#include "portal_tab_view.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// T-A — the project backlog grooming queue on the Tab5, read-only.
//
// One project at a time (leading.im, bearlabs.net, …): ranked pinned rows
// (P1, P2, …) first, unpinned open docs below, each showing status and its
// scheduled day (or Dateless / overdue). Arrows and horizontal swipes change
// project; a tap opens the detail sheet; vertical drag scrolls a long queue;
// downward swipe returns to the shelf. Data is the station's /backlog feed
// (bearlabs.net /api/project-doc/fleet), cached 60 s at the station.
class BacklogScreen : public PortalTabView {
public:
    void build() override { build_view("Backlog", nullptr); }

protected:
    void build_content() override;
    void enter_content() override;
    void exit_content() override;
    bool on_tap(const lv_point_t &point) override;
    void on_swipe(int direction) override { on_center_step(direction); }
    void on_center_step(int delta) override;
    bool begin_vertical_drag(const lv_point_t &press, const lv_point_t &point) override;
    void on_vertical_drag(const lv_point_t &point) override;

private:
    struct Project {
        std::string name;
        int count = 0;
        int overdue = 0;
        int unscheduled = 0;
        int scheduled = 0;
        int parked = 0;
    };
    struct Row {
        int rank = 0;
        std::string title, slug, status, date;
        int overdue = 0;
        int questions = 0;
        int priority = 0;
        int done = 0;
        int total = 0;
        int failed = 0;
    };
    struct Snapshot {
        bool ok = false;
        std::string error, today, project;
        std::vector<Project> projects;
        std::vector<Row> rows;
    };
    struct FetchContext {
        std::weak_ptr<BacklogScreen> weak;
        uint32_t generation = 0;
        std::string project;
    };

    static void fetch_task(void *arg);
    void start_fetch(const std::string &project);
    void apply_snapshot(std::shared_ptr<Snapshot> snapshot);
    void rebuild();
    void update_header();
    void update_scrollbar();
    void apply_scroll(int offset);
    void reset_scroll();

    lv_obj_t *header_ = nullptr;
    lv_obj_t *header_title_ = nullptr;
    lv_obj_t *header_meta_ = nullptr;
    lv_obj_t *rows_clip_ = nullptr;
    lv_obj_t *rows_container_ = nullptr;
    lv_obj_t *scroll_thumb_ = nullptr;
    lv_obj_t *empty_label_ = nullptr;
    lv_obj_t *footer_ = nullptr;
    std::vector<lv_obj_t *> row_objects_;
    std::shared_ptr<Snapshot> snapshot_;
    std::string project_request_;
    int scroll_offset_ = 0;
    int scroll_min_ = 0;
    int content_height_ = 0;
    int drag_last_y_ = 0;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
};
