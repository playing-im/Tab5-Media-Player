/* SPDX-License-Identifier: MIT */
#pragma once
#include "portal_tab_view.hpp"
#include "resources.h"

#include <atomic>
#include <memory>
#include <string>

// V-A — the visitor home's Video tab: the day's broadcast. The view probes
// /day-video for the selected day (today first, day arrows or a swipe to
// change it), shows a full-bleed play target, and launches the existing
// LiveStreamScreen through POST /play with id "dayvideo:<member>:<date>".
// A day with no broadcast keeps its door and shows a quiet empty state.
class PortalVideoView : public PortalTabView {
public:
    void build() override { build_view("Video", TABLER_VIDEO); }

protected:
    void build_content() override;
    void enter_content() override { start_probe(); }
    void exit_content() override;
    bool on_tap(const lv_point_t &point) override;
    void on_swipe(int direction) override { change_day(direction); }
    void on_center_step(int delta) override { change_day(delta); }

private:
    struct Probe {
        bool ok = false;
        bool available = false;
        std::string error, date, url;
    };
    struct FetchContext {
        std::weak_ptr<PortalVideoView> weak;
        uint32_t generation = 0;
        std::string member, date;
        bool play = false;
    };

    static void fetch_task(void *arg);
    void start_probe();
    void play();
    void apply_probe(std::shared_ptr<Probe> probe);
    void update_title();
    void change_day(int delta);
    void show_status(const std::string &text, const std::string &hint = {});

    lv_obj_t *play_button_ = nullptr;
    lv_obj_t *status_box_ = nullptr;
    lv_obj_t *status_badge_ = nullptr;
    lv_obj_t *status_icon_ = nullptr;
    lv_obj_t *status_label_ = nullptr;
    lv_obj_t *status_hint_ = nullptr;
    lv_obj_t *hint_label_ = nullptr;
    std::string date_;
    std::string today_;
    bool available_ = false;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
};
