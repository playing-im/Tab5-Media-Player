/* SPDX-License-Identifier: MIT */
#pragma once
#ifdef ESP_PLATFORM

#include "screen.hpp"
#include "camera/csi_camera.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

// Preview screen for the onboard MIPI-CSI camera (SC2356 via SC202CS driver +
// ISP RGB565). Frames are captured on a dedicated task into two PSRAM buffers;
// the LVGL thread swaps them at a modest rate so the preview cannot stall the
// capture queue.
class CameraScreen : public Screen {
public:
    void build() override;
    void onEnter() override;
    void onExit() override;

private:
    struct TaskContext {
        std::weak_ptr<CameraScreen> weak;
    };

    static void capture_task(void *arg);
    void release_buffers();
    void present_frame();
    void set_message(const std::string &text);
    void request_snapshot();

    lv_obj_t *image_ = nullptr;
    lv_obj_t *message_ = nullptr;
    lv_obj_t *top_bar_ = nullptr;
    lv_image_dsc_t dsc_ = {};
    uint8_t *frame_buf_[2] = {};
    size_t frame_bytes_ = 0;
    int width_ = 1280;
    int height_ = 720;
    int preview_width_ = 640;
    int preview_height_ = 360;
    std::atomic<int> active_{ 0 };
    std::atomic<bool> stop_{ false };
    std::atomic<bool> update_pending_{ false };
    std::atomic<bool> snap_requested_{ false };
    std::atomic<bool> task_running_{ false };
};

#endif  // ESP_PLATFORM
