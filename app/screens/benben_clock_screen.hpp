/* SPDX-License-Identifier: MIT */
#pragma once
#include "screen.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

class BenbenClockScreen : public Screen {
public:
    void build() override;
    void onEnter() override;
    void onExit() override;

private:
    struct Snapshot {
        int64_t epoch = 0;
        int percent[3] = { 0, 0, 0 };
        bool has[3] = { false, false, false };
        bool ok = false;
    };
    struct FetchContext {
        std::weak_ptr<BenbenClockScreen> weak;
        uint32_t generation = 0;
    };
    struct VoiceContext {
        std::weak_ptr<BenbenClockScreen> weak;
        uint32_t generation = 0;
    };

    static void fetch_task(void *arg);
    static void voice_task(void *arg);
    void start_fetch();
    void apply_snapshot(std::shared_ptr<Snapshot> snapshot);
    void update_time();
    void update_bars();
    // Places the four digits, the blinking dot and the token row.
    void layout_clock();
    void speak_usage();
    void stop_voice();
    void update_voice_indicator();

    lv_obj_t *digit_label_[4] = {};
    lv_obj_t *dot_[2] = {};
    lv_obj_t *bar_ = nullptr;
    lv_obj_t *gesture_ = nullptr;
    lv_obj_t *voice_icon_ = nullptr;
    lv_obj_t *usage_ = nullptr;
    lv_obj_t *bar_name_[3] = {};
    lv_obj_t *bar_track_[3] = {};
    lv_obj_t *bar_fill_[3] = {};
    lv_timer_t *clock_timer_ = nullptr;
    lv_timer_t *refresh_timer_ = nullptr;
    std::shared_ptr<Snapshot> snapshot_;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
    std::atomic<uint32_t> voice_generation_{ 0 };
    std::atomic<bool> voice_stop_{ false };
    bool voice_active_ = false;
    bool swiped_ = false;
    lv_point_t press_ = {};
    uint32_t last_ok_ms_ = 0;
    int bar_width_ = 0;
    char digits_[5] = "----";
};
