/* SPDX-License-Identifier: MIT */
#include "voice_wake_avatar.hpp"

#include "resources.h"
#include "voice/voice_engine.hpp"

#include <cstring>

namespace {
constexpr uint32_t kWakeBlinkMs = 600;
constexpr lv_opa_t kWakeBlinkDim = LV_OPA_40;
constexpr int32_t kAvatarSize = 56;
constexpr int32_t kAvatarMargin = 18;
constexpr uint32_t kCardLight = 0xFFFFFF;
constexpr uint32_t kCardDark = 0x2A241E;
}  // namespace

VoiceWakeAvatar::~VoiceWakeAvatar() { destroy(); }

void VoiceWakeAvatar::create(lv_obj_t *parent) {
    if (!parent || box_) return;
    box_ = lv_obj_create(parent);
    lv_obj_remove_style_all(box_);
    lv_obj_set_size(box_, kAvatarSize, kAvatarSize);
    lv_obj_set_style_radius(box_, 16, 0);
    lv_obj_set_style_bg_color(box_, lv_color_hex(kCardLight), 0);
    lv_obj_set_style_bg_opa(box_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(box_, 0, 0);
    lv_obj_set_style_border_width(box_, 0, 0);
    lv_obj_set_scrollable(box_, false);
    lv_obj_set_clickable(box_, false);
    lv_obj_set_floating(box_, true);
    lv_obj_align(box_, LV_ALIGN_TOP_RIGHT, -kAvatarMargin, kAvatarMargin);
    lv_obj_add_flag(box_, LV_OBJ_FLAG_HIDDEN);

    image_ = lv_image_create(box_);
    lv_obj_set_size(image_, kAvatarSize, kAvatarSize);
    lv_obj_set_clickable(image_, false);
    lv_obj_center(image_);
    refresh_theme(false, false);

    timer_ = lv_timer_create(timer_cb, kWakeBlinkMs, this);
}

void VoiceWakeAvatar::destroy() {
    if (timer_) {
        lv_timer_delete(timer_);
        timer_ = nullptr;
    }
    box_ = nullptr;
    image_ = nullptr;
    listening_ = false;
    blink_on_ = false;
}

void VoiceWakeAvatar::refresh_theme(bool dark, bool benben) {
    dark_ = dark;
    benben_ = benben;
    if (box_) lv_obj_set_style_bg_color(box_, lv_color_hex(dark_ ? kCardDark : kCardLight), 0);
    if (image_) {
        if (benben_) {
            lv_image_set_src(image_, dark_ ? &benben_avatar_dark : &benben_avatar_light);
        } else {
            lv_image_set_src(image_, dark_ ? &haji_avatar_dark : &haji_avatar_light);
        }
    }
}

void VoiceWakeAvatar::timer_cb(lv_timer_t *timer) {
    auto *self = static_cast<VoiceWakeAvatar *>(lv_timer_get_user_data(timer));
    if (self) self->update();
}

void VoiceWakeAvatar::update() {
    if (!box_ || !image_) return;
    const VoiceEngineStatus status = voice_engine_status();
    const bool listening = std::strcmp(status.state, "listen") == 0;
    if (listening != listening_) {
        listening_ = listening;
        blink_on_ = false;
        if (listening) {
            lv_obj_clear_flag(box_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_image_opa(image_, LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_image_opa(image_, LV_OPA_COVER, 0);
            lv_obj_add_flag(box_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (!listening) return;
    blink_on_ = !blink_on_;
    lv_obj_set_style_image_opa(image_, blink_on_ ? LV_OPA_COVER : kWakeBlinkDim, 0);
}
