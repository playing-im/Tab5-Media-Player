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

    static void fetch_task(void *arg);
    void start_fetch();
    void apply_snapshot(std::shared_ptr<Snapshot> snapshot);
    void update_time();
    void update_bars();

    lv_obj_t *time_label_ = nullptr;
    lv_obj_t *status_label_ = nullptr;
    lv_obj_t *bar_track_[3] = {};
    lv_obj_t *bar_fill_[3] = {};
    lv_timer_t *clock_timer_ = nullptr;
    lv_timer_t *refresh_timer_ = nullptr;
    std::shared_ptr<Snapshot> snapshot_;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
    uint32_t last_ok_ms_ = 0;
};
