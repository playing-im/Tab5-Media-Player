/* SPDX-License-Identifier: MIT */
#include "avatar_chooser_screen.hpp"

#include "bsp.h"
#include "esp_log.h"
#include "media_controls.hpp"
#include "resources.h"
#include "screen_manager.hpp"
#include "settings.hpp"
#include "widgets.hpp"

#include <cstdlib>
#include <memory>

namespace {

constexpr const char *kTAG = "avatar_chooser";

struct Palette {
    uint32_t bg, card, text, muted, accent;
};

const Palette &palette() {
    static const Palette light = { 0xD6D3D1, 0xFFFFFF, 0x1C1917, 0x57534E, 0xF59E0B };
    static const Palette dark = { 0x1B1815, 0x2A241E, 0xF4EDE2, 0xBFB2A2, 0xF59E0B };
    return settings_shelf_dark() ? dark : light;
}

}  // namespace

void AvatarChooserScreen::build() {
    const Palette &p = palette();
    const bool dark = settings_shelf_dark();
    lv_obj_set_style_bg_color(root_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(p.text), 0);
    lv_obj_set_flex_flow(root_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_style_pad_row(root_, 0, 0);
    lv_obj_set_scrollable(root_, false);

    lv_obj_t *bar = lv_container_create(root_);
    lv_obj_set_size(bar, LV_PCT(100), 72);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    const MediaTopBar top = media_top_bar_build(bar, "Choose an Avatar",
                                                [] { screen_manager.pop(); }, nullptr);
    std::weak_ptr<AvatarChooserScreen> weak =
        std::static_pointer_cast<AvatarChooserScreen>(shared_from_this());
    media_top_bar_icon_text_button(
        bar, &icon_36, TABLER_POWER, "Power off",
        [weak](lv_obj_t *button, lv_obj_t *power_label) {
            if (!weak.lock()) return;
            ESP_LOGI(kTAG, "power off requested");
            lv_label_set_text(power_label, "Powering off...");
            lv_async_call([weak, button, power_label] {
                ESP_LOGI(kTAG, "calling bsp_power_off");
                esp_err_t err = ESP_FAIL;
#ifndef ESP_PLATFORM
                static bool fail_next = false;
                const char *fail_once = std::getenv("SIMULATOR_POWER_OFF_FAIL_ONCE");
                if (fail_once && *fail_once && !fail_next) {
                    fail_next = true;
                    ESP_LOGW(kTAG, "simulator: first power off fails");
                } else
#endif
                {
                    err = bsp_power_off();
                }
                if (err == ESP_OK || weak.expired()) return;
                ESP_LOGE(kTAG, "power off failed: %s", esp_err_to_name(err));
                lv_label_set_text(power_label, "Power off failed");
                lv_obj_remove_state(button, LV_STATE_DISABLED);
            });
        });
    media_top_bar_fit_title(bar, top.title);

    lv_obj_t *body = lv_container_create(root_);
    lv_obj_set_width(body, LV_PCT(100));
    lv_obj_set_flex_grow(body, 1);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(body, 0, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(body, 64, 0);
    lv_obj_set_style_pad_bottom(body, 28, 0);

    const bool current_benben = settings_shelf_benben();
    auto add_card = [&](const char *name, bool benben, const void *image,
                        uint32_t name_color) {
        lv_obj_t *button = lv_button_create(body);
        lv_obj_remove_style_all(button);
        lv_obj_set_size(button, 360, 430);
        lv_obj_set_style_bg_color(button, lv_color_hex(p.card), 0);
        lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(button, 32, 0);
        lv_obj_set_style_border_width(button, (current_benben == benben) ? 4 : 0, 0);
        lv_obj_set_style_border_color(button, lv_color_hex(name_color), 0);
        lv_obj_set_style_shadow_width(button, 0, 0);
        lv_obj_set_style_pad_all(button, 24, 0);
        lv_obj_set_style_bg_color(button, lv_color_hex(p.muted), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(button, LV_OPA_30, LV_STATE_PRESSED);
        lv_obj_set_flex_flow(button, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(button, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(button, 18, 0);
        lv_obj_set_scrollable(button, false);

        lv_obj_t *avatar = lv_image_create(button);
        lv_image_set_src(avatar, image);
        lv_obj_set_clickable(avatar, false);

        lv_obj_t *label = lv_label_create(button);
        lv_label_set_text(label, benben ? "Benben" : "Hygge");
        lv_obj_set_style_text_font(label, &lv_font_montserrat_32, 0);
        lv_obj_set_style_text_color(label, lv_color_hex(name_color), 0);
        lv_obj_set_clickable(label, false);

        lv_obj_t *hint = lv_label_create(button);
        lv_label_set_text(hint, (current_benben == benben) ? "Current" : "Tap to switch");
        lv_obj_set_style_text_color(hint, lv_color_hex(p.muted), 0);
        lv_obj_set_clickable(hint, false);

        lv_obj_add_event_fn(button, LV_EVENT_CLICKED, [this, benben](lv_event_t *) {
            auto callback = on_select_;
            screen_manager.pop();
            if (callback) callback(benben ? "benben" : "hygge");
        });
    };

    add_card("Benben", true,
             dark ? &benben_avatar_dark_large : &benben_avatar_light_large,
             0x38BDF8);
    add_card("Hygge", false,
             dark ? &haji_avatar_dark_large : &haji_avatar_light_large,
             0xF59E0B);
}
