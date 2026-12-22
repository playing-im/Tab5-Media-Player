/* SPDX-License-Identifier: MIT */
#include "camera_screen.hpp"
#ifdef ESP_PLATFORM

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.hpp"
#include "media_controls.hpp"
#include "screen_manager.hpp"
#include "widgets.hpp"

#include <cstring>

namespace {
constexpr const char *kTAG = "camera_screen";
constexpr uint32_t kCaptureStackBytes = 8192;
}  // namespace

void CameraScreen::build() {
    lv_obj_set_style_bg_color(root_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_scrollable(root_, false);

    image_ = lv_image_create(root_);
    lv_obj_set_size(image_, 640, 360);
    lv_obj_center(image_);
    lv_obj_set_clickable(image_, false);

    message_ = lv_label_create(root_);
    lv_label_set_text(message_, "Starting camera...");
    lv_obj_set_style_text_font(message_, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(message_, lv_color_white(), 0);
    lv_obj_center(message_);
    lv_obj_set_clickable(message_, false);

    top_bar_ = lv_container_create(root_, lv_color_hex(0x101010));
    lv_obj_set_size(top_bar_, LV_PCT(100), 72);
    lv_obj_align(top_bar_, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_opa(top_bar_, LV_OPA_60, 0);
    lv_obj_set_style_border_width(top_bar_, 0, 0);
    lv_obj_set_style_pad_all(top_bar_, 0, 0);
    lv_obj_set_style_border_side(top_bar_, LV_BORDER_SIDE_BOTTOM, 0);
    media_top_bar_build(top_bar_, "Camera", [] { screen_manager.pop(); }, nullptr);
    media_top_bar_text_button(top_bar_, "Snap", [weak = std::weak_ptr<CameraScreen>(
            std::static_pointer_cast<CameraScreen>(shared_from_this()))] {
        if (auto self = weak.lock()) self->request_snapshot();
    });
}

void CameraScreen::onEnter() {
    stop_.store(false);
    update_pending_.store(false);
    snap_requested_.store(false);
    active_.store(0);
    width_ = 1280;
    height_ = 720;
    preview_width_ = 640;
    preview_height_ = 360;
    frame_bytes_ = (size_t)preview_width_ * preview_height_ * 2;
    for (auto &buf : frame_buf_) {
        buf = static_cast<uint8_t *>(
            heap_caps_malloc(frame_bytes_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (buf) std::memset(buf, 0, frame_bytes_);
    }
    if (!frame_buf_[0] || !frame_buf_[1]) {
        release_buffers();
        set_message("Not enough memory for camera preview");
        return;
    }
    dsc_ = {};
    dsc_.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc_.header.cf = LV_COLOR_FORMAT_RGB565;
    dsc_.header.w = preview_width_;
    dsc_.header.h = preview_height_;
    dsc_.header.stride = preview_width_ * 2;
    dsc_.data = frame_buf_[0];
    dsc_.data_size = frame_bytes_;
    lv_image_set_src(image_, &dsc_);

    auto *ctx = new TaskContext{ std::weak_ptr<CameraScreen>(
        std::static_pointer_cast<CameraScreen>(shared_from_this())) };
    // Core 0: DW_GDMA is a shared interrupt group owned by the DSI display on
    // core 0; esp_intr_alloc refuses a new group member from another core.
    task_running_.store(true);
    const BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        capture_task, "cam_preview", kCaptureStackBytes, ctx, 4, nullptr, 0,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        task_running_.store(false);
        delete ctx;
        release_buffers();
        set_message("Could not start camera task");
        return;
    }
}

void CameraScreen::onExit() {
    // Do not wait here: onExit runs under the LVGL lock and the capture task
    // needs that lock for its async UI updates. The task owns the camera and
    // buffers and releases them once it sees stop_.
    stop_.store(true);
}

void CameraScreen::release_buffers() {
    dsc_.data = nullptr;
    for (auto &buf : frame_buf_) {
        if (buf) {
            heap_caps_free(buf);
            buf = nullptr;
        }
    }
}

void CameraScreen::set_message(const std::string &text) {
    if (!message_) return;
    lv_label_set_text(message_, text.c_str());
    lv_obj_set_hidden(message_, text.empty());
}

void CameraScreen::request_snapshot() {
    if (!task_running_.load() || snap_requested_.exchange(true)) return;
    set_message("Saving snapshot...");
}

void CameraScreen::present_frame() {
    const int next = active_.load() == 0 ? 1 : 0;
    if (!frame_buf_[next]) return;
    active_.store(next);
    dsc_.data = frame_buf_[next];
    lv_image_set_src(image_, &dsc_);
    lv_obj_invalidate(image_);
    lv_obj_set_hidden(message_, true);
    update_pending_.store(false);
}

void CameraScreen::capture_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *ctx = static_cast<TaskContext *>(arg);
        const std::weak_ptr<CameraScreen> weak = ctx->weak;
        delete ctx;
        auto self = weak.lock();
        if (!self) return;
        if (self->stop_.load()) {
            self->release_buffers();
            self->task_running_.store(false);
            return;
        }

        CsiCamera camera;
        std::string error;
        if (!camera.open(&error)) {
            if (!self->stop_.load()) {
                lv_lock();
                const std::string message = "Camera unavailable" + (error.empty() ? "" : ": " + error);
                lv_async_call([weak, message] {
                    if (auto screen = weak.lock(); screen && !screen->stop_.load())
                        screen->set_message(message);
                });
                lv_unlock();
            }
            self->release_buffers();
            self->task_running_.store(false);
            return;
        }

        uint32_t last_copy = 0;
        uint32_t pause_until = 0;
        while (!self->stop_.load()) {
            const uint32_t now = xTaskGetTickCount();
            if (self->snap_requested_.exchange(false)) {
                std::string snap_err;
                uint8_t *jpeg = nullptr;
                size_t jpeg_len = 0;
                const bool ok = camera.snapshot(&jpeg, &jpeg_len, &snap_err);
                if (jpeg) heap_caps_free(jpeg);
                const std::string msg = ok
                    ? ("Snapshot OK (" + std::to_string((unsigned)jpeg_len) + " B)")
                    : ("Snapshot failed: " + snap_err);
                if (!self->stop_.load()) {
                    lv_lock();
                    lv_async_call([weak, msg] {
                        if (auto screen = weak.lock(); screen && !screen->stop_.load())
                            screen->set_message(msg);
                    });
                    lv_unlock();
                }
                // Hold the preview briefly so the result message stays visible.
                pause_until = xTaskGetTickCount() + pdMS_TO_TICKS(2000);
            }
            if (self->stop_.load()) break;
            CsiCamera::Frame frame;
            if (!camera.dequeue(&frame, 300)) {
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            if (self->stop_.load()) {
                camera.release(frame);
                break;
            }
            const bool paused = pause_until && (int32_t)(now - pause_until) < 0;
            // Throttle the CPU copy/LVGL refresh to ~4 fps; the V4L2 queue keeps
            // draining every frame we dequeue so the CSI pipeline stays live.
            if (!paused && (now - last_copy) >= pdMS_TO_TICKS(250) &&
                !self->update_pending_.exchange(true)) {
                const int write = self->active_.load() == 0 ? 1 : 0;
                uint8_t *dst = self->frame_buf_[write];
                const size_t stride = frame.bytesperline ? frame.bytesperline : (size_t)self->width_ * 2;
                if (dst && frame.data && frame.length >= stride * (size_t)self->height_) {
                    const auto *src = frame.data;
                    for (int y = 0; y < self->preview_height_; y++) {
                        const uint16_t *srow = reinterpret_cast<const uint16_t *>(
                            src + (size_t)(y * 2) * stride);
                        uint16_t *drow = reinterpret_cast<uint16_t *>(
                            dst + (size_t)y * self->preview_width_ * 2);
                        for (int x = 0; x < self->preview_width_; x++) {
                            drow[x] = srow[x * 2];
                        }
                    }
                    lv_lock();
                    lv_async_call([weak] {
                        if (auto screen = weak.lock(); screen && !screen->stop_.load())
                            screen->present_frame();
                    });
                    lv_unlock();
                    last_copy = now;
                } else {
                    self->update_pending_.store(false);
                }
            }
            camera.release(frame);
        }
        camera.close();
        self->release_buffers();
        self->task_running_.store(false);
    };
    run(arg);
    vTaskDelete(nullptr);
}

#endif  // ESP_PLATFORM
