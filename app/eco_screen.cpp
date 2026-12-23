/* SPDX-License-Identifier: MIT */
#include "eco_screen.hpp"

#include "eco_night.hpp"
#include "settings.hpp"
#include "bsp.h"

#include <ctime>

#include "esp_timer.h"
#include "esp_log.h"

static const char *kEcoTag = "eco";

namespace eco_screen {
namespace {

constexpr uint32_t kDefaultTimeoutMs = 30u * 60u * 1000u;
constexpr uint32_t kWakeFadeMs = 300;

lv_display_t *main_display_ = nullptr;
lv_display_t *s_display = nullptr;
lv_obj_t *wake_overlay_ = nullptr;
lv_timer_t *timer_ = nullptr;
uint32_t timeout_ms_ = kDefaultTimeoutMs;
bool screen_off_ = false;
bool fading_ = false;
uint32_t fade_start_ms_ = 0;
bool keep_awake_ = false;
bool night_suppressed_logged_ = false;

// Only after 21:00 local time is the idle timeout allowed to switch the
// panel off (eco_night.hpp). With no valid clock the old behavior stays.
bool night_now() {
    const time_t now = time(nullptr);
    if (now < 1700000000L) return true;
    struct tm tm_now = {};
    localtime_r(&now, &tm_now);
    return night_allowed(now, tm_now.tm_hour);
}

inline uint8_t wake_brightness(uint32_t elapsed_ms, uint32_t fade_ms, uint8_t full) {
    if (fade_ms == 0 || elapsed_ms >= fade_ms) return full;
    const uint32_t value = ((uint32_t)full * elapsed_ms) / fade_ms;
    return value > 255 ? (uint8_t)255 : (uint8_t)value;
}

void create_wake_overlay() {
    if (wake_overlay_ || !s_display) return;
    wake_overlay_ = lv_obj_create(lv_display_get_layer_top(s_display));
    lv_obj_set_size(wake_overlay_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(wake_overlay_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(wake_overlay_, 0, 0);
    lv_obj_set_style_pad_all(wake_overlay_, 0, 0);
    lv_obj_set_scrollable(wake_overlay_, false);
    lv_obj_add_event_fn(wake_overlay_, LV_EVENT_PRESSED, [](lv_event_t *) {
        if (!screen_off_ && !fading_) return;
        // Consume this touch instead of delivering a card/cover gesture.
        if (lv_indev_t *indev = lv_indev_active()) lv_indev_wait_release(indev);
        activity();
    });
    lv_obj_set_hidden(wake_overlay_, true);
}

void wake() {
    if (screen_off_ || fading_) ESP_LOGI(kEcoTag, "wake fade start");
    if (!fading_) {
        fading_ = true;
        fade_start_ms_ = static_cast<uint32_t>(esp_timer_get_time() / 1000);
        bsp_display_set_brightness(0);
    }
    screen_off_ = false;
}

void off() {
    if (timeout_ms_ == 0 || keep_awake_) return;
    ESP_LOGI(kEcoTag, "screen off");
    screen_off_ = true;
    bsp_display_set_brightness(0);
    create_wake_overlay();
    if (wake_overlay_) lv_obj_set_hidden(wake_overlay_, false);
}

void fade_tick() {
    if (!fading_) return;
    const uint32_t elapsed = static_cast<uint32_t>(esp_timer_get_time() / 1000) - fade_start_ms_;
    const uint8_t level = wake_brightness(elapsed, kWakeFadeMs, settings_display_brightness());
    if (elapsed >= kWakeFadeMs) {
        bsp_display_set_brightness(settings_display_brightness());
        fading_ = false;
        if (wake_overlay_) lv_obj_set_hidden(wake_overlay_, true);
        ESP_LOGI(kEcoTag, "wake fade done");
        return;
    }
    bsp_display_set_brightness(level);
}

}  // namespace

void init(lv_display_t *display) {
    // The night gate reads local time in Shanghai, like the clock screen.
    setenv("TZ", "CST-8", 1);
    tzset();
    main_display_ = display;
    s_display = display;
    timeout_ms_ = settings_screen_timeout_s() * 1000u;
    timer_ = lv_timer_create([](lv_timer_t *timer) {
        static_cast<void>(timer);
        tick();
    }, 250, nullptr);
}

void attach(lv_display_t *display) {
    s_display = display;
    create_wake_overlay();
}

void detach(lv_display_t *display) {
    if (display != s_display) return;
    if (wake_overlay_) {
        lv_obj_delete(wake_overlay_);
        wake_overlay_ = nullptr;
    }
    s_display = main_display_;
}

void tick() {
    fade_tick();
    if (screen_off_ || keep_awake_ || timeout_ms_ == 0) return;
    const uint32_t inactive_ms = s_display ? lv_display_get_inactive_time(s_display) : 0;
    if (inactive_ms < timeout_ms_) {
        night_suppressed_logged_ = false;
        return;
    }
    if (!night_now()) {
        if (!night_suppressed_logged_) {
            night_suppressed_logged_ = true;
            ESP_LOGI(kEcoTag, "screen off suppressed before 21:00 (inactive %u ms)",
                     (unsigned)inactive_ms);
        }
        return;
    }
    night_suppressed_logged_ = false;
    off();
}

void activity() {
    if (s_display) lv_display_trigger_activity(s_display);
    if (screen_off_ || fading_) wake();
}

void playback_begin(bool video) {
    keep_awake_ = video;
    activity();
}

void playback_end() {
    keep_awake_ = false;
    activity();
}

void hold_awake(bool on) {
    keep_awake_ = on;
    activity();
}

void set_timeout_ms(uint32_t timeout_ms) {
    timeout_ms_ = timeout_ms;
    activity();
}

bool is_screen_off() {
    return screen_off_ || fading_;
}

}  // namespace eco_screen
