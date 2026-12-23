/* SPDX-License-Identifier: MIT */
#pragma once
#include "screen.hpp"
#include "writing_loader.hpp"
#include "voice/voice_wake_avatar.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

class HyggeQuoteScreen : public Screen {
public:
    ~HyggeQuoteScreen() override;
    void build() override;
    void onEnter() override;
    void onExit() override;

private:
    static constexpr int kWidth = 1280;
    static constexpr int kHeight = 720;
    struct QuoteImage {
        uint8_t *data = nullptr;
        ~QuoteImage();
    };
    struct FetchContext {
        std::weak_ptr<HyggeQuoteScreen> weak;
        uint32_t generation = 0;
        int offset = 0;
        std::string theme;
    };

    struct VoiceContext {
        std::weak_ptr<HyggeQuoteScreen> weak;
        uint32_t generation = 0;
        int offset = 0;
    };

    struct SlotLayout {
        int32_t x = 0;
        int32_t y = 0;
        int32_t w = 22;
        int32_t h = 24;
        bool valid = false;
    };

    static void fetch_task(void *arg);
    static void voice_task(void *arg);
    void fetch(int offset);
    void apply_image(std::shared_ptr<QuoteImage> image, const SlotLayout &layout);
    void present_image(const std::shared_ptr<QuoteImage> &image, const SlotLayout &layout);
    void apply_slot(const SlotLayout &layout);
    void update_voice_indicator();
    void change_day(int delta);
    void set_message(const char *message);
    void toggle_voice();
    void stop_voice();
    void finish_voice(bool ok);

    lv_obj_t *gesture_ = nullptr;
    lv_obj_t *image_ = nullptr;
    lv_obj_t *message_ = nullptr;
    lv_image_dsc_t dsc_ = {};
    std::shared_ptr<QuoteImage> image_owner_;
    std::shared_ptr<QuoteImage> pending_image_;
    SlotLayout pending_layout_ = {};
    lv_timer_t *reveal_timer_ = nullptr;
    uint32_t loading_started_ms_ = 0;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
    std::atomic<uint32_t> voice_generation_{ 0 };
    std::atomic<bool> voice_stop_{ false };
    bool voice_active_ = false;
    bool have_layout_ = false;
    int32_t slot_x_ = 0;
    int32_t slot_y_ = 0;
    int32_t slot_w_ = 22;
    int32_t slot_h_ = 24;
    lv_obj_t *dash_ = nullptr;
    lv_obj_t *voice_icon_ = nullptr;
    lv_timer_t *retry_timer_ = nullptr;
    int fetch_retries_ = 0;
    WritingLoader loader_;
    VoiceWakeAvatar wake_avatar_;
    int offset_ = 0;
    lv_point_t press_ = {};
    bool swiped_ = false;
};
