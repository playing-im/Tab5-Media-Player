/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Hiroki Kawakami
 */

#include "settings.hpp"
#include "eco_screen.hpp"
#include "esp_log.h"
#include "media_player.hpp"
#include "nvs_flash.h"
#include "ui_orientation.hpp"
#include "wifi_manager.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>

#ifndef NVS_KEY_NAME_MAX_SIZE
#define NVS_KEY_NAME_MAX_SIZE 16
#endif

namespace {

nvs_handle_t s_nvs;
bool s_nvs_open;

template <std::size_t N>
struct Key {
    static_assert(N <= NVS_KEY_NAME_MAX_SIZE, "NVS names are limited to 15 characters");

    char text[N];
    consteval Key(const char (&literal)[N]) {
        for (std::size_t i = 0; i < N; i++) text[i] = literal[i];
    }
};

constexpr Key kNamespace{"tab5mediaplayer"};

template <typename T>
struct Codec;

template <>
struct Codec<uint8_t> {
    static esp_err_t get(nvs_handle_t nvs, const char *key, uint8_t &value) {
        return nvs_get_u8(nvs, key, &value);
    }
    static esp_err_t set(nvs_handle_t nvs, const char *key, uint8_t value) {
        return nvs_set_u8(nvs, key, value);
    }
};

template <>
struct Codec<uint16_t> {
    static esp_err_t get(nvs_handle_t nvs, const char *key, uint16_t &value) {
        return nvs_get_u16(nvs, key, &value);
    }
    static esp_err_t set(nvs_handle_t nvs, const char *key, uint16_t value) {
        return nvs_set_u16(nvs, key, value);
    }
};

template <>
struct Codec<uint32_t> {
    static esp_err_t get(nvs_handle_t nvs, const char *key, uint32_t &value) {
        return nvs_get_u32(nvs, key, &value);
    }
    static esp_err_t set(nvs_handle_t nvs, const char *key, uint32_t value) {
        return nvs_set_u32(nvs, key, value);
    }
};

template <>
struct Codec<std::string> {
    static esp_err_t get(nvs_handle_t nvs, const char *key, std::string &value) {
        std::size_t size = 0;
        esp_err_t err = nvs_get_str(nvs, key, nullptr, &size);
        if (err != ESP_OK) return err;
        value.resize(size);
        err = nvs_get_str(nvs, key, value.data(), &size);
        value.resize(err == ESP_OK && size > 0 ? size - 1 : 0);
        return err;
    }
    static esp_err_t set(nvs_handle_t nvs, const char *key, const std::string &value) {
        return nvs_set_str(nvs, key, value.c_str());
    }
};

template <typename F>
struct SanitizeInput {
    using type = void;
};
template <typename R, typename A>
struct SanitizeInput<R (*)(A)> {
    using type = A;
};

template <Key K, typename T, auto Sanitize = nullptr>
class Setting {
    static constexpr bool kSanitized = !std::is_null_pointer_v<decltype(Sanitize)>;

public:
    using Input = std::conditional_t<kSanitized, typename SanitizeInput<decltype(Sanitize)>::type, T>;

    constexpr explicit Setting(T value) : value_(std::move(value)) {}

    const T &get() const { return value_; }

    bool set(Input value) {
        T next = sanitize(std::move(value));
        if (next == value_) return false;
        value_ = std::move(next);
        modified_ = true;
        return true;
    }

    void load(nvs_handle_t nvs) {
        T value{};
        if (Codec<T>::get(nvs, K.text, value) != ESP_OK) return;
        value_ = sanitize(std::move(value));
    }

    esp_err_t commit(nvs_handle_t nvs) {
        if (!modified_) return ESP_OK;
        // Keep modified_ set until the outer settings_commit has also
        // completed nvs_commit successfully, so every failure remains
        // retryable, including a later commit with the same requested value.
        return Codec<T>::set(nvs, K.text, value_);
    }

    bool modified() const { return modified_; }
    void mark_committed() { modified_ = false; }

private:
    static T sanitize(Input value) {
        if constexpr (kSanitized) {
            return Sanitize(std::move(value));
        } else {
            return value;
        }
    }

    T value_;
    bool modified_ = false;
};

Setting<"brightness", uint8_t, +[](int percent) -> uint8_t {
    return std::clamp(percent, kMinDisplayBrightness, 100);
}> s_display_brightness{80};

Setting<"colordepth", uint8_t, +[](int bits) -> uint8_t {
    return bits == 24 ? 24 : 16;
}> s_display_color_depth{16};

constexpr uint8_t kRotationLocked = 4;

Setting<"rotation", uint8_t, +[](int value) -> uint8_t {
    return value >= 0 && value <= (kRotationLocked | BSP_ROTATION_270) ? value : 0;
}> s_rotation{0};

constexpr auto clamp_volume = +[](int percent) -> uint8_t {
    return std::clamp(percent, 0, kMaxAudioVolume);
};

Setting<"spkvolume", uint8_t, clamp_volume> s_speaker_volume{kDefaultSpeakerVolume};
Setting<"hpvolume", uint8_t, clamp_volume> s_headphone_volume{kDefaultHeadphoneVolume};
Setting<"usbvolume", uint8_t, clamp_volume> s_usb_volume{kDefaultUsbVolume};

Setting<"equalizer", uint8_t, +[](bool enabled) -> uint8_t {
    return enabled ? 1 : 0;
}> s_equalizer{1};

constexpr auto sanitize_repeat = +[](int mode) -> uint8_t {
    return mode >= 0 && mode <= (int)RepeatMode::One ? mode : 0;
};
constexpr auto sanitize_flag = +[](bool enabled) -> uint8_t {
    return enabled ? 1 : 0;
};

Setting<"audiorepeat", uint8_t, sanitize_repeat> s_audio_repeat{(uint8_t)RepeatMode::Off};
Setting<"audioshuffle", uint8_t, sanitize_flag> s_audio_shuffle{0};
Setting<"videorepeat", uint8_t, sanitize_repeat> s_video_repeat{(uint8_t)RepeatMode::Off};
Setting<"videoshuffle", uint8_t, sanitize_flag> s_video_shuffle{0};

Setting<"slideinterval", uint16_t, +[](int seconds) -> uint16_t {
    return std::clamp(seconds, kMinSlideshowInterval, kMaxSlideshowInterval);
}> s_slideshow_interval{kMinSlideshowInterval};

Setting<"slideshuffle", uint8_t, sanitize_flag> s_slideshow_shuffle{0};

Setting<"slidetrans", uint8_t, +[](int kind) -> uint8_t {
    return kind >= 0 && kind < kTransitionKinds ? kind : 0;
}> s_slideshow_transition{(uint8_t)TransitionKind::Fade};

Setting<"slidedir", uint8_t, +[](int direction) -> uint8_t {
    return direction >= 0 && direction < kTransitionDirections ? direction : 0;
}> s_slideshow_direction{(uint8_t)TransitionDirection::LeftToRight};

Setting<"slidehold", uint8_t, sanitize_flag> s_slideshow_hold_to_exit{0};

Setting<"slidebgm", uint8_t, +[](bool enabled) -> uint8_t {
    return enabled ? 1 : 0;
}> s_slideshow_bgm{0};

Setting<"slidebgmshuf", uint8_t, sanitize_flag> s_slideshow_bgm_shuffle{0};

Setting<"slidebgmpath", std::string> s_slideshow_bgm_path{std::string()};

Setting<"wifi", uint8_t, sanitize_flag> s_wifi{0};

Setting<"vinwidth", uint16_t> s_video_input_width{0};
Setting<"vinheight", uint16_t> s_video_input_height{0};
Setting<"vininterval", uint32_t> s_video_input_interval{0};
Setting<"vinstretch", uint8_t, sanitize_flag> s_video_input_stretch{0};

Setting<"browserlayout", uint8_t, +[](int layout) -> uint8_t {
    return layout >= 0 && layout < kBrowserLayouts ? layout : 0;
}> s_browser_layout{(uint8_t)BrowserLayout::Compact};

Setting<"screentimeout", uint32_t, +[](uint32_t seconds) -> uint32_t {
    return seconds == 0 ? (uint32_t)0
                        : std::clamp(seconds, (uint32_t)1, (uint32_t)7200);
}> s_screen_timeout{1800};

Setting<"ecoenabled", uint8_t, sanitize_flag> s_eco_enabled{1};
Setting<"econight", uint8_t, sanitize_flag> s_eco_night_only{1};
Setting<"econoclock", uint8_t, sanitize_flag> s_eco_no_clock_allow_off{1};

Setting<"shelfdark", uint8_t, sanitize_flag> s_shelf_dark{0};
Setting<"shelfmember", uint8_t, sanitize_flag> s_shelf_benben{0};

template <typename Fn>
void for_each_setting(Fn &&fn) {
    fn(s_display_brightness);
    fn(s_display_color_depth);
    fn(s_rotation);
    fn(s_speaker_volume);
    fn(s_headphone_volume);
    fn(s_usb_volume);
    fn(s_equalizer);
    fn(s_audio_repeat);
    fn(s_audio_shuffle);
    fn(s_video_repeat);
    fn(s_video_shuffle);
    fn(s_slideshow_interval);
    fn(s_slideshow_shuffle);
    fn(s_slideshow_transition);
    fn(s_slideshow_direction);
    fn(s_slideshow_hold_to_exit);
    fn(s_slideshow_bgm);
    fn(s_slideshow_bgm_shuffle);
    fn(s_slideshow_bgm_path);
    fn(s_wifi);
    fn(s_video_input_width);
    fn(s_video_input_height);
    fn(s_video_input_interval);
    fn(s_video_input_stretch);
    fn(s_browser_layout);
    fn(s_screen_timeout);
    fn(s_eco_enabled);
    fn(s_eco_night_only);
    fn(s_eco_no_clock_allow_off);
    fn(s_shelf_dark);
    fn(s_shelf_benben);
}

}  // namespace

void settings_init() {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    s_nvs_open = err == ESP_OK && nvs_open(kNamespace.text, NVS_READWRITE, &s_nvs) == ESP_OK;
    if (s_nvs_open) for_each_setting([](auto &setting) { setting.load(s_nvs); });
}

void settings_apply() {
    bsp_display_set_brightness(s_display_brightness.get());
    bsp_audio_set_eq_enabled(s_equalizer.get() != 0);
    if (settings_wifi_enabled()) wifi::manager().set_enabled(true);
}

esp_err_t settings_commit() {
    if (!s_nvs_open) return ESP_ERR_NVS_NOT_INITIALIZED;
    bool attempted = false;
    esp_err_t result = ESP_OK;
    for_each_setting([&](auto &setting) {
        if (!setting.modified()) return;
        attempted = true;
        const esp_err_t err = setting.commit(s_nvs);
        if (result == ESP_OK && err != ESP_OK) result = err;
    });
    if (result == ESP_OK && attempted) {
        result = nvs_commit(s_nvs);
    }
    if (result == ESP_OK) {
        for_each_setting([](auto &setting) { setting.mark_committed(); });
    } else {
        ESP_LOGW("settings", "NVS commit failed: %s", esp_err_to_name(result));
    }
    return result;
}

int settings_display_brightness() {
    return s_display_brightness.get();
}

void settings_set_display_brightness(int percent) {
    if (!s_display_brightness.set(percent)) return;
    bsp_display_set_brightness(s_display_brightness.get());
    eco_screen::activity();
}

uint32_t settings_screen_timeout_s() {
    return s_screen_timeout.get();
}

void settings_set_screen_timeout_s(uint32_t seconds) {
    if (!s_screen_timeout.set(seconds)) return;
    eco_screen::set_timeout_ms(s_screen_timeout.get() * 1000u);
}

bool settings_eco_enabled() {
    return s_eco_enabled.get() != 0;
}

void settings_set_eco_enabled(bool enabled) {
    s_eco_enabled.set(enabled);
    // Apply even when NVS was already equal: enabling Eco is also the Wake
    // action, and Setting::set() deliberately returns false when unchanged.
    eco_screen::set_enabled(enabled);
}

bool settings_eco_night_only() {
    return s_eco_night_only.get() != 0;
}

void settings_set_eco_night_only(bool enabled) {
    if (!s_eco_night_only.set(enabled)) return;
    eco_screen::set_night_only(enabled);
}

bool settings_eco_no_clock_allow_off() {
    return s_eco_no_clock_allow_off.get() != 0;
}

void settings_set_eco_no_clock_allow_off(bool allow) {
    if (!s_eco_no_clock_allow_off.set(allow)) return;
    eco_screen::set_no_clock_allow_off(allow);
}

bsp_pixel_format_t settings_display_pixel_format() {
    return s_display_color_depth.get() == 24 ? BSP_PIXEL_FORMAT_RGB888
                                             : BSP_PIXEL_FORMAT_RGB565;
}

esp_err_t settings_set_display_pixel_format(bsp_pixel_format_t format) {
    if (format == settings_display_pixel_format()) return ESP_OK;
    esp_err_t err = media_player_set_display_pixel_format(format);
    if (err != ESP_OK) return err;
    s_display_color_depth.set((int)bsp_pixel_format_bytes(format) * 8);
    return ESP_OK;
}

bool settings_rotation_locked() {
    return (s_rotation.get() & kRotationLocked) != 0;
}

bsp_rotation_t settings_rotation() {
    return (bsp_rotation_t)(s_rotation.get() & ~kRotationLocked);
}

void settings_set_rotation(bsp_rotation_t rotation) {
    s_rotation.set((s_rotation.get() & kRotationLocked) | rotation);
}

void settings_set_rotation_lock(bool locked) {
    const bsp_rotation_t rotation = ui_orientation_current();
    if (!s_rotation.set((locked ? kRotationLocked : 0) | rotation)) return;
    ui_orientation_set_locked(locked, rotation);
}

int settings_route_volume(AudioRoute route) {
    switch (route) {
    case AudioRoute::Headphone: return s_headphone_volume.get();
    case AudioRoute::Usb: return s_usb_volume.get();
    default: return s_speaker_volume.get();
    }
}

bool settings_set_route_volume(AudioRoute route, int percent) {
    switch (route) {
    case AudioRoute::Headphone: return s_headphone_volume.set(percent);
    case AudioRoute::Usb: return s_usb_volume.set(percent);
    default: return s_speaker_volume.set(percent);
    }
}

bool settings_equalizer_enabled() {
    return s_equalizer.get() != 0;
}

void settings_set_equalizer_enabled(bool enabled) {
    if (!s_equalizer.set(enabled)) return;
    bsp_audio_set_eq_enabled(enabled);
}

RepeatMode settings_audio_repeat() {
    return (RepeatMode)s_audio_repeat.get();
}

void settings_set_audio_repeat(RepeatMode mode) {
    s_audio_repeat.set((int)mode);
}

bool settings_audio_shuffle() {
    return s_audio_shuffle.get() != 0;
}

void settings_set_audio_shuffle(bool enabled) {
    s_audio_shuffle.set(enabled);
}

RepeatMode settings_video_repeat() {
    return (RepeatMode)s_video_repeat.get();
}

void settings_set_video_repeat(RepeatMode mode) {
    s_video_repeat.set((int)mode);
}

bool settings_video_shuffle() {
    return s_video_shuffle.get() != 0;
}

void settings_set_video_shuffle(bool enabled) {
    s_video_shuffle.set(enabled);
}

int settings_slideshow_interval() {
    return s_slideshow_interval.get();
}

void settings_set_slideshow_interval(int seconds) {
    s_slideshow_interval.set(seconds);
}

bool settings_slideshow_shuffle() {
    return s_slideshow_shuffle.get() != 0;
}

void settings_set_slideshow_shuffle(bool enabled) {
    s_slideshow_shuffle.set(enabled);
}

TransitionKind settings_slideshow_transition() {
    return (TransitionKind)s_slideshow_transition.get();
}

void settings_set_slideshow_transition(TransitionKind kind) {
    s_slideshow_transition.set((int)kind);
}

TransitionDirection settings_slideshow_direction() {
    return (TransitionDirection)s_slideshow_direction.get();
}

void settings_set_slideshow_direction(TransitionDirection direction) {
    s_slideshow_direction.set((int)direction);
}

bool settings_slideshow_hold_to_exit() {
    return s_slideshow_hold_to_exit.get() != 0;
}

void settings_set_slideshow_hold_to_exit(bool enabled) {
    s_slideshow_hold_to_exit.set(enabled);
}

bool settings_slideshow_bgm() {
    return s_slideshow_bgm.get() != 0;
}

void settings_set_slideshow_bgm(bool enabled) {
    s_slideshow_bgm.set(enabled);
}

bool settings_slideshow_bgm_shuffle() {
    return s_slideshow_bgm_shuffle.get() != 0;
}

void settings_set_slideshow_bgm_shuffle(bool enabled) {
    s_slideshow_bgm_shuffle.set(enabled);
}

const std::string &settings_slideshow_bgm_path() {
    return s_slideshow_bgm_path.get();
}

void settings_set_slideshow_bgm_path(const std::string &path) {
    s_slideshow_bgm_path.set(path);
}

bool settings_wifi_enabled() {
    return s_wifi.get() != 0;
}

void settings_set_wifi_enabled(bool enabled, std::function<void()> done) {
    s_wifi.set(enabled);
    wifi::manager().set_enabled(enabled, std::move(done));
}

void settings_video_input_format(uint16_t *width, uint16_t *height, uint32_t *interval) {
    *width = s_video_input_width.get();
    *height = s_video_input_height.get();
    *interval = s_video_input_interval.get();
}

void settings_set_video_input_format(uint16_t width, uint16_t height, uint32_t interval) {
    s_video_input_width.set(width);
    s_video_input_height.set(height);
    s_video_input_interval.set(interval);
}

bool settings_video_input_stretch() {
    return s_video_input_stretch.get() != 0;
}

void settings_set_video_input_stretch(bool stretch) {
    s_video_input_stretch.set(stretch);
}

BrowserLayout settings_browser_layout() {
    return (BrowserLayout)s_browser_layout.get();
}

void settings_set_browser_layout(BrowserLayout layout) {
    s_browser_layout.set((int)layout);
}

bool settings_shelf_dark() {
    return s_shelf_dark.get() != 0;
}

void settings_set_shelf_dark(bool dark) {
    s_shelf_dark.set(dark);
}

bool settings_shelf_benben() {
    return s_shelf_benben.get() != 0;
}

void settings_set_shelf_benben(bool benben) {
    s_shelf_benben.set(benben);
}
