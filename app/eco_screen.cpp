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
bool enabled_ = true;
bool night_only_ = true;
bool no_clock_allow_off_ = true;
bool screen_off_ = false;
bool fading_ = false;
uint32_t fade_start_ms_ = 0;
bool keep_awake_ = false;
bool night_suppressed_logged_ = false;

bool clock_valid_now() {
    return time(nullptr) >= 1700000000L;
}

// Only after 21:00 local time is the idle timeout allowed to switch the
// panel off when night-only is enabled. Unknown-clock behavior is explicit.
bool night_now() {
    const time_t now = time(nullptr);
    struct tm tm_now = {};
    if (clock_valid_now()) localtime_r(&now, &tm_now);
    return timeout_allowed(now, tm_now.tm_hour, night_only_, no_clock_allow_off_);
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

bool off(bool force = false) {
    if (!enabled_ || keep_awake_ || (!force && timeout_ms_ == 0) || screen_off_) {
        return false;
    }
    ESP_LOGI(kEcoTag, "%s", force ? "forced screen off" : "screen off");
    fading_ = false;
    screen_off_ = true;
    bsp_display_set_brightness(0);
    create_wake_overlay();
    if (wake_overlay_) lv_obj_set_hidden(wake_overlay_, false);
    return true;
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
    enabled_ = settings_eco_enabled();
    night_only_ = settings_eco_night_only();
    no_clock_allow_off_ = settings_eco_no_clock_allow_off();
    timeout_ms_ = settings_screen_timeout_s() * 1000u;
    screen_off_ = false;
    fading_ = false;
    night_suppressed_logged_ = false;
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
    if (!enabled_ || screen_off_ || keep_awake_ || timeout_ms_ == 0) return;
    const uint32_t inactive_ms = s_display ? lv_display_get_inactive_time(s_display) : 0;
    if (inactive_ms < timeout_ms_) {
        night_suppressed_logged_ = false;
        return;
    }
    if (!night_now()) {
        if (!night_suppressed_logged_) {
            night_suppressed_logged_ = true;
            ESP_LOGI(kEcoTag, "screen off suppressed by night/clock policy (inactive %u ms, clock %s)",
                     (unsigned)inactive_ms, clock_valid_now() ? "valid" : "unknown");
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

void set_enabled(bool on) {
    const bool changed = enabled_ != on;
    enabled_ = on;
    if (changed) night_suppressed_logged_ = false;
    // `on:true` is also the backward-compatible Wake command. It must wake a
    // forced-off panel even when the persisted enabled value is already true.
    activity();
    if (changed) ESP_LOGI(kEcoTag, "%s", on ? "enabled" : "disabled");
}

void set_timeout_ms(uint32_t timeout_ms) {
    timeout_ms_ = timeout_ms;
    night_suppressed_logged_ = false;
    activity();
}

void set_night_only(bool on) {
    if (night_only_ == on) return;
    night_only_ = on;
    night_suppressed_logged_ = false;
    activity();
}

void set_no_clock_allow_off(bool allow) {
    if (no_clock_allow_off_ == allow) return;
    no_clock_allow_off_ = allow;
    night_suppressed_logged_ = false;
    activity();
}

bool force_screen_off() {
    return off(true);
}

bool is_ready() {
    return main_display_ != nullptr;
}

bool is_enabled() {
    return enabled_;
}

bool is_active() {
    return screen_off_ || fading_;
}

bool is_screen_off() {
    return screen_off_;
}

bool is_fading() {
    return fading_;
}

bool is_clock_valid() {
    return clock_valid_now();
}

bool is_keep_awake() {
    return keep_awake_;
}

bool is_night_only() {
    return night_only_;
}

bool is_no_clock_allow_off() {
    return no_clock_allow_off_;
}

uint8_t brightness() {
    if (screen_off_) return 0;
    if (fading_) {
        const uint32_t elapsed = static_cast<uint32_t>(esp_timer_get_time() / 1000) - fade_start_ms_;
        return wake_brightness(elapsed, kWakeFadeMs, settings_display_brightness());
    }
    return static_cast<uint8_t>(settings_display_brightness());
}

uint8_t restore_brightness() {
    return static_cast<uint8_t>(settings_display_brightness());
}

uint32_t timeout_ms() {
    return timeout_ms_;
}

uint32_t idle_ms() {
    return s_display ? lv_display_get_inactive_time(s_display) : 0;
}

}  // namespace eco_screen
