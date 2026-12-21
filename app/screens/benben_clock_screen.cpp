/* SPDX-License-Identifier: MIT */
#include "benben_clock_screen.hpp"

#include "eco_screen.hpp"
#include "lvgl.hpp"
#include "resources.h"
#include "media_controls.hpp"
#include "screen_manager.hpp"
#include "settings.hpp"
#include "station_client.hpp"
#include "ui_font.hpp"
#include "widgets.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sys/time.h>
#include <vector>

namespace {

struct Palette {
    uint32_t bg, card, text, muted, accent, track;
};

const Palette &palette() {
    static const Palette light = { 0xF3EFE7, 0xFFFFFF, 0x1E1B16, 0x6B6257, 0x8C8C94, 0xDDD8CE };
    static const Palette dark = { 0x1B1815, 0x2A241E, 0xF4EDE2, 0xBFB2A2, 0x2563EB, 0x3A332B };
    return settings_shelf_dark() ? dark : light;
}

const lv_font_t *body_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_BODY);
    return font ? font : &lv_font_montserrat_24;
}

std::string json_string(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return {};
    std::size_t pos = at + needle.size();
    while (pos < object.size() && object[pos] == ' ') pos++;
    if (pos >= object.size() || object[pos] != '"') return {};
    pos++;
    std::string out;
    while (pos < object.size() && object[pos] != '"') out.push_back(object[pos++]);
    return out;
}

int json_int(const std::string &object, const char *key, int fallback) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return fallback;
    return std::atoi(object.c_str() + at + needle.size());
}

bool json_bool(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return false;
    std::size_t pos = at + needle.size();
    while (pos < object.size() && object[pos] == ' ') pos++;
    return object.compare(pos, 4, "true") == 0;
}

int64_t json_i64(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return 0;
    return std::atoll(object.c_str() + at + needle.size());
}

std::vector<std::string> json_objects(const std::string &body, const char *section) {
    std::vector<std::string> objects;
    const std::string needle = std::string("\"") + section + "\":";
    const std::size_t at = body.find(needle);
    if (at == std::string::npos) return objects;
    std::size_t pos = body.find('[', at);
    if (pos == std::string::npos) return objects;
    bool in_string = false, escaped = false;
    int depth = 0;
    std::size_t start = std::string::npos;
    for (; pos < body.size(); pos++) {
        const char c = body[pos];
        if (in_string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') in_string = true;
        else if (c == '{') {
            if (depth++ == 0) start = pos;
        } else if (c == '}') {
            if (--depth == 0 && start != std::string::npos) {
                objects.push_back(body.substr(start, pos - start + 1));
                start = std::string::npos;
            }
        } else if (c == ']' && depth == 0) break;
    }
    return objects;
}

}  // namespace

void BenbenClockScreen::build() {
    const Palette &p = palette();
    lv_obj_set_style_bg_color(root_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(p.text), 0);
    lv_obj_set_flex_flow(root_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(root_, 18, 0);
    lv_obj_set_style_pad_row(root_, 0, 0);
    lv_obj_set_scrollable(root_, false);

    lv_obj_t *bar = lv_container_create(root_);
    lv_obj_set_size(bar, LV_PCT(100), 72);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    media_top_bar_build(bar, "Clock", [] { screen_manager.pop(); }, nullptr);

    lv_obj_t *center = lv_container_create(root_);
    lv_obj_set_width(center, LV_PCT(100));
    lv_obj_set_flex_grow(center, 1);
    lv_obj_set_style_bg_opa(center, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(center, 0, 0);
    lv_obj_set_style_pad_all(center, 0, 0);

    time_label_ = lv_label_create(center);
    lv_label_set_text(time_label_, "--:--");
    lv_obj_set_style_text_font(time_label_, &agdasima_clock, 0);
    lv_obj_set_style_text_color(time_label_, lv_color_hex(p.accent), 0);
    lv_obj_align(time_label_, LV_ALIGN_CENTER, 0, -40);

    status_label_ = lv_label_create(center);
    lv_label_set_text(status_label_, "Syncing token usage...");
    lv_obj_set_style_text_font(status_label_, body_font(), 0);
    lv_obj_set_style_text_color(status_label_, lv_color_hex(p.muted), 0);
    lv_obj_align(status_label_, LV_ALIGN_CENTER, 0, 100);

    lv_obj_t *bars = lv_container_create(root_);
    lv_obj_set_size(bars, 900, 74);
    lv_obj_align(bars, LV_ALIGN_BOTTOM_MID, 0, -34);
    lv_obj_set_style_bg_opa(bars, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bars, 0, 0);
    lv_obj_set_style_pad_all(bars, 0, 0);
    lv_obj_set_flex_flow(bars, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bars, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bars, 28, 0);

    static constexpr const char *kNames[3] = { "Zhipu", "Kimi", "MiniMax" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *col = lv_container_create(bars);
        lv_obj_set_width(col, 270);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(col, 0, 0);
        lv_obj_set_style_pad_all(col, 0, 0);
        lv_obj_set_style_pad_row(col, 8, 0);
        lv_obj_t *label = lv_label_create(col);
        lv_label_set_text(label, kNames[i]);
        lv_obj_set_style_text_font(label, body_font(), 0);
        lv_obj_set_style_text_color(label, lv_color_hex(p.muted), 0);
        bar_track_[i] = lv_obj_create(col);
        lv_obj_set_size(bar_track_[i], 260, 14);
        lv_obj_set_style_radius(bar_track_[i], 7, 0);
        lv_obj_set_style_bg_color(bar_track_[i], lv_color_hex(p.track), 0);
        lv_obj_set_style_bg_opa(bar_track_[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(bar_track_[i], 0, 0);
        lv_obj_set_style_pad_all(bar_track_[i], 0, 0);
        lv_obj_set_scrollable(bar_track_[i], false);
        bar_fill_[i] = lv_obj_create(bar_track_[i]);
        lv_obj_set_pos(bar_fill_[i], 0, 0);
        lv_obj_set_size(bar_fill_[i], 0, 14);
        lv_obj_set_style_radius(bar_fill_[i], 7, 0);
        lv_obj_set_style_bg_color(bar_fill_[i], lv_color_hex(p.accent), 0);
        lv_obj_set_style_bg_opa(bar_fill_[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(bar_fill_[i], 0, 0);
        lv_obj_set_style_pad_all(bar_fill_[i], 0, 0);
        lv_obj_set_scrollable(bar_fill_[i], false);
        lv_obj_set_clickable(bar_fill_[i], false);
    }
}

void BenbenClockScreen::onEnter() {
    eco_screen::hold_awake(true);
    setenv("TZ", "CST-8", 1);
    tzset();
    update_time();
    update_bars();
    clock_timer_ = lv_timer_create([](lv_timer_t *timer) {
        static_cast<BenbenClockScreen *>(lv_timer_get_user_data(timer))->update_time();
    }, 500, this);
    refresh_timer_ = lv_timer_create([](lv_timer_t *timer) {
        auto *self = static_cast<BenbenClockScreen *>(lv_timer_get_user_data(timer));
        const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        if (self->loading_) return;
        if (self->snapshot_ && self->snapshot_->ok && now - self->last_ok_ms_ < 300000) return;
        self->start_fetch();
    }, 5000, this);
    start_fetch();
}

void BenbenClockScreen::onExit() {
    eco_screen::hold_awake(false);
    if (clock_timer_) {
        lv_timer_delete(clock_timer_);
        clock_timer_ = nullptr;
    }
    if (refresh_timer_) {
        lv_timer_delete(refresh_timer_);
        refresh_timer_ = nullptr;
    }
    generation_.fetch_add(1);
}

void BenbenClockScreen::start_fetch() {
    if (loading_.exchange(true)) return;
    auto self = std::static_pointer_cast<BenbenClockScreen>(shared_from_this());
    auto *context = new FetchContext{ self, generation_.load() };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        fetch_task, "clock_fetch", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created = xTaskCreate(fetch_task, "clock_fetch", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        loading_ = false;
    }
}

void BenbenClockScreen::fetch_task(void *arg) {
    auto *context = static_cast<FetchContext *>(arg);
    auto weak = context->weak;
    const uint32_t gen = context->generation;
    delete context;
    std::string body;
    auto snapshot = std::make_shared<Snapshot>();
    if (station::http_call("GET", "/clock", nullptr, &body)) {
        snapshot->epoch = json_i64(body, "epoch");
        for (const std::string &row : json_objects(body, "providers")) {
            const std::string provider = json_string(row, "provider");
            int idx = -1;
            if (provider == "zhipu") idx = 0;
            else if (provider == "kimi") idx = 1;
            else if (provider == "minimax") idx = 2;
            if (idx < 0) continue;
            snapshot->percent[idx] = json_int(row, "percent", 0);
            snapshot->has[idx] = json_bool(row, "has");
        }
        snapshot->ok = snapshot->has[0] || snapshot->has[1] || snapshot->has[2];
    }
    lv_lock();
    lv_async_call([weak, snapshot, gen] {
        if (auto self = weak.lock(); self && self->generation_.load() == gen) {
            self->loading_ = false;
            self->apply_snapshot(snapshot);
        }
    });
    lv_unlock();
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void BenbenClockScreen::apply_snapshot(std::shared_ptr<Snapshot> snapshot) {
    snapshot_ = std::move(snapshot);
    if (snapshot_ && snapshot_->epoch > 1700000000) {
        setenv("TZ", "CST-8", 1);
        tzset();
        timeval tv = {};
        tv.tv_sec = (time_t)snapshot_->epoch;
        settimeofday(&tv, nullptr);
    }
    if (snapshot_ && snapshot_->ok) {
        last_ok_ms_ = (uint32_t)(esp_timer_get_time() / 1000);
        lv_obj_set_hidden(status_label_, true);
    } else {
        lv_label_set_text(status_label_, "Token usage unavailable");
        lv_obj_set_hidden(status_label_, false);
    }
    update_time();
    update_bars();
}

void BenbenClockScreen::update_time() {
    if (!time_label_) return;
    const time_t now = time(nullptr);
    struct tm tmnow = {};
    localtime_r(&now, &tmnow);
    char text[16];
    if (now > 1700000000) {
        std::strftime(text, sizeof(text), "%H:%M", &tmnow);
    } else {
        std::strcpy(text, "--:--");
    }
    if (std::strcmp(lv_label_get_text(time_label_), text) != 0) {
        lv_label_set_text(time_label_, text);
    }
}

void BenbenClockScreen::update_bars() {
    const Palette &p = palette();
    for (int i = 0; i < 3; i++) {
        const bool has = snapshot_ && snapshot_->has[i];
        const int pct = has ? snapshot_->percent[i] : 0;
        const int width = has ? std::max(14, (260 * std::max(0, std::min(100, pct))) / 100) : 0;
        lv_obj_set_width(bar_fill_[i], width);
        lv_obj_set_hidden(bar_fill_[i], !has);
        if (has) {
            lv_obj_set_style_bg_color(bar_fill_[i],
                                      lv_color_hex(pct >= 100 ? p.muted : p.accent), 0);
        }
    }
}
