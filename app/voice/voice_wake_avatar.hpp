/* SPDX-License-Identifier: MIT */
#pragma once
#include "lvgl.hpp"

#include <functional>

// Top-right avatar overlay for full-screen modes (Music, Quote) that hide the
// shelf toolbar.
//
// While the voice engine listens (state == "listen") the avatar shows and its
// image pulses between full and dim opacity. When a wake word opened a
// command window that closed without a matched command, the avatar stays for
// three seconds with a blinking border in the member colour (Hygge amber,
// Benben sky blue) and then disappears.
//
// The image is the transparent avatar cutout (public/avatar/{hygge,benben}.png
// from the benben.im / hygge.im portals). The circle behind it is fully
// transparent: a tinted backdrop fought with the Quote/Music artwork, so the
// member colour only shows up as the miss border.
class VoiceWakeAvatar {
public:
    VoiceWakeAvatar() = default;
    ~VoiceWakeAvatar();
    VoiceWakeAvatar(const VoiceWakeAvatar &) = delete;
    VoiceWakeAvatar &operator=(const VoiceWakeAvatar &) = delete;

    void create(lv_obj_t *parent);
    void destroy();
    void refresh_theme(bool dark, bool benben);
    // Briefly show the avatar on a screen tap (the planner's tap brings it up).
    void flash(uint32_t ms = 2000);
    // Keep the overlay above objects created later (the planner board).
    void raise();
    // Move the overlay in the top-right corner (default 18/18 px margins).
    void set_margins(int32_t right, int32_t top);
    // End a flash() early (tapping the planner again dismisses its top row).
    void clear_flash();
    // Optional tap handler for the avatar itself (the planner opens the
    // persona menu from it). Without one the overlay stays non-clickable.
    void set_on_click(std::function<void()> fn);

private:
    static void timer_cb(lv_timer_t *timer);
    void update();
    void show();
    void hide();
    void start_miss();

    lv_obj_t *box_ = nullptr;
    lv_obj_t *image_ = nullptr;
    lv_timer_t *timer_ = nullptr;
    bool listening_ = false;
    bool blink_on_ = false;
    bool dark_ = false;
    bool benben_ = false;
    bool miss_active_ = false;
    bool miss_blink_on_ = false;
    uint32_t miss_until_ms_ = 0;
    uint32_t flash_until_ms_ = 0;
    int32_t margin_right_ = 18;
    int32_t margin_top_ = 18;
    std::function<void()> on_click_;
    unsigned last_miss_count_ = 0;
};
