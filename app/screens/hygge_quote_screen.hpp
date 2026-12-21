/* SPDX-License-Identifier: MIT */
#pragma once
#include "screen.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

class HyggeQuoteScreen : public Screen {
public:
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

    static void fetch_task(void *arg);
    void fetch(int offset);
    void apply_image(std::shared_ptr<QuoteImage> image);
    void change_day(int delta);
    void set_message(const char *message);
    lv_obj_t *create_back_button();

    lv_obj_t *gesture_ = nullptr;
    lv_obj_t *image_ = nullptr;
    lv_obj_t *message_ = nullptr;
    lv_image_dsc_t dsc_ = {};
    std::shared_ptr<QuoteImage> image_owner_;
    std::atomic<uint32_t> generation_{ 0 };
    std::atomic<bool> loading_{ false };
    int offset_ = 0;
    lv_point_t press_ = {};
    bool swiped_ = false;
};
