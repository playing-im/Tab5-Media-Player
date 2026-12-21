/* SPDX-License-Identifier: MIT */
#pragma once
#include "lvgl.hpp"

// Blinking top-right avatar overlay for full-screen modes that hide the shelf
// toolbar. It appears only while the voice engine is in the wake/listening
// window (state == "listen"), pulsing the avatar image between full and dim
// opacity, then hides again when the command window closes.
class VoiceWakeAvatar {
public:
    VoiceWakeAvatar() = default;
    ~VoiceWakeAvatar();
    VoiceWakeAvatar(const VoiceWakeAvatar &) = delete;
    VoiceWakeAvatar &operator=(const VoiceWakeAvatar &) = delete;

    void create(lv_obj_t *parent);
    void destroy();
    void refresh_theme(bool dark, bool benben);

private:
    static void timer_cb(lv_timer_t *timer);
    void update();

    lv_obj_t *box_ = nullptr;
    lv_obj_t *image_ = nullptr;
    lv_timer_t *timer_ = nullptr;
    bool listening_ = false;
    bool blink_on_ = false;
    bool dark_ = false;
    bool benben_ = false;
};
