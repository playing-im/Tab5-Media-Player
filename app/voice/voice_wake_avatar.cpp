/* SPDX-License-Identifier: MIT */
#include "voice_wake_avatar.hpp"

#include "resources.h"
#include "voice/voice_engine.hpp"

#include <cstring>

namespace {
constexpr uint32_t kWakeBlinkMs = 600;
constexpr lv_opa_t kWakeBlinkDim = LV_OPA_40;
constexpr int32_t kAvatarSize = 56;
constexpr int32_t kAvatarCircle = 64;
constexpr uint32_t kMissMs = 3000;
constexpr uint32_t kHyggeAccent = 0xF59E0B;  // amber
constexpr uint32_t kBenbenAccent = 0x38BDF8;  // sky
// The circle is only a frame for the transparent avatar cutout: a tinted
// backdrop fought with the Quote/Music artwork, so it stays fully transparent
// and the member colour shows up as the miss border instead.
constexpr lv_opa_t kCircleOpac = LV_OPA_TRANSP;
}  // namespace

VoiceWakeAvatar::~VoiceWakeAvatar() { destroy(); }

void VoiceWakeAvatar::create(lv_obj_t *parent) {
    if (!parent || box_) return;
    // A tinted translucent circle behind the transparent avatar cutout: the
    // white-background avatar art does not sit well on the Music/Quote posters.
    box_ = lv_obj_create(parent);
    lv_obj_remove_style_all(box_);
    lv_obj_set_size(box_, kAvatarCircle, kAvatarCircle);
    lv_obj_set_style_radius(box_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(box_, lv_color_hex(kHyggeAccent), 0);
    lv_obj_set_style_bg_opa(box_, kCircleOpac, 0);
    lv_obj_set_style_pad_all(box_, 0, 0);
    lv_obj_set_style_border_width(box_, 0, 0);
    lv_obj_set_scrollable(box_, false);
    if (on_click_) {
        lv_obj_set_clickable(box_, true);
        lv_obj_add_event_fn(box_, LV_EVENT_CLICKED, [this](lv_event_t *) {
            if (on_click_) on_click_();
        });
    } else {
        lv_obj_set_clickable(box_, false);
    }
    lv_obj_set_floating(box_, true);
    lv_obj_align(box_, LV_ALIGN_TOP_RIGHT, -margin_right_, margin_top_);
    lv_obj_add_flag(box_, LV_OBJ_FLAG_HIDDEN);

    image_ = lv_image_create(box_);
    lv_obj_set_size(image_, kAvatarSize, kAvatarSize);
    lv_obj_set_clickable(image_, false);
    lv_obj_center(image_);
    refresh_theme(false, false);
    // Start from the engine's current miss count: a fresh screen (Portal,
    // Planner, Music…) must not replay an old failed command as its border.
    last_miss_count_ = voice_engine_status().miss_count;

    timer_ = lv_timer_create(timer_cb, kWakeBlinkMs, this);
}

void VoiceWakeAvatar::destroy() {
    if (timer_) {
        lv_timer_delete(timer_);
        timer_ = nullptr;
    }
    box_ = nullptr;
    image_ = nullptr;
    flash_until_ms_ = 0;
    listening_ = false;
    blink_on_ = false;
    miss_active_ = false;
    miss_blink_on_ = false;
    last_miss_count_ = 0;
}

void VoiceWakeAvatar::refresh_theme(bool dark, bool benben) {
    dark_ = dark;
    benben_ = benben;
    const uint32_t accent = benben_ ? kBenbenAccent : kHyggeAccent;
    if (box_) {
        lv_obj_set_style_bg_color(box_, lv_color_hex(accent), 0);
        if (miss_active_) {
            lv_obj_set_style_border_color(box_, lv_color_hex(accent), 0);
        }
    }
    if (image_) {
        // Transparent cutouts (public/avatar/{hygge,benben}.png), not the
        // white-background shelf avatars.
        lv_image_set_src(image_, benben_ ? &benben_avatar_cutout : &haji_avatar_cutout);
    }
}

void VoiceWakeAvatar::flash(uint32_t ms) {
    if (!box_ || !image_) return;
    flash_until_ms_ = lv_tick_get() + (ms ? ms : 1);
    lv_obj_set_style_image_opa(image_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(box_, 0, 0);
    show();
}

void VoiceWakeAvatar::raise() {
    if (box_) lv_obj_move_foreground(box_);
}

void VoiceWakeAvatar::set_margins(int32_t right, int32_t top) {
    margin_right_ = right;
    margin_top_ = top;
    if (box_) lv_obj_align(box_, LV_ALIGN_TOP_RIGHT, -margin_right_, margin_top_);
}

void VoiceWakeAvatar::set_on_click(std::function<void()> fn) {
    on_click_ = std::move(fn);
    if (!box_) return;
    if (on_click_) {
        lv_obj_set_clickable(box_, true);
        lv_obj_add_event_fn(box_, LV_EVENT_CLICKED, [this](lv_event_t *) {
            if (on_click_) on_click_();
        });
    } else {
        lv_obj_set_clickable(box_, false);
    }
}

void VoiceWakeAvatar::clear_flash() {
    flash_until_ms_ = 0;
    if (!listening_ && !miss_active_) hide();
}

void VoiceWakeAvatar::timer_cb(lv_timer_t *timer) {
    auto *self = static_cast<VoiceWakeAvatar *>(lv_timer_get_user_data(timer));
    if (self) self->update();
}

void VoiceWakeAvatar::show() {
    if (!box_) return;
    lv_obj_clear_flag(box_, LV_OBJ_FLAG_HIDDEN);
}

void VoiceWakeAvatar::hide() {
    if (!box_) return;
    lv_obj_set_style_image_opa(image_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_opa(box_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(box_, 0, 0);
    lv_obj_add_flag(box_, LV_OBJ_FLAG_HIDDEN);
}

void VoiceWakeAvatar::start_miss() {
    if (!box_) return;
    const uint32_t accent = benben_ ? kBenbenAccent : kHyggeAccent;
    miss_active_ = true;
    miss_blink_on_ = true;
    miss_until_ms_ = lv_tick_get() + kMissMs;
    lv_obj_set_style_border_width(box_, 3, 0);
    lv_obj_set_style_border_color(box_, lv_color_hex(accent), 0);
    lv_obj_set_style_border_opa(box_, LV_OPA_COVER, 0);
    show();
}

void VoiceWakeAvatar::update() {
    if (!box_ || !image_) return;
    const VoiceEngineStatus status = voice_engine_status();
    if (status.miss_count != last_miss_count_) {
        last_miss_count_ = status.miss_count;
        start_miss();
    }
    const bool listening = std::strcmp(status.state, "listen") == 0;
    if (listening != listening_) {
        listening_ = listening;
        blink_on_ = false;
        if (listening) {
            lv_obj_set_style_image_opa(image_, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(box_, 0, 0);
            show();
        }
    }
    if (listening) {
        blink_on_ = !blink_on_;
        lv_obj_set_style_image_opa(image_, blink_on_ ? LV_OPA_COVER : kWakeBlinkDim, 0);
    }
    const bool flashing = flash_until_ms_ && lv_tick_get() < flash_until_ms_;
    if (miss_active_) {
        const uint32_t now = lv_tick_get();
        if (now >= miss_until_ms_) {
            miss_active_ = false;
            miss_blink_on_ = false;
            if (!listening_ && !flashing) hide();
            return;
        }
        miss_blink_on_ = !miss_blink_on_;
        lv_obj_set_style_border_opa(box_, miss_blink_on_ ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        show();
    } else if (listening_ || flashing) {
        show();
    } else {
        hide();
    }
}
