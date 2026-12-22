/* SPDX-License-Identifier: MIT */
#include "benben_clock_screen.hpp"

#include "audio/audio_output.hpp"
#include "esp_log.h"
#include "heap_info.hpp"
#include "eco_screen.hpp"
#include "lvgl.hpp"
#include "media_controls.hpp"
#include "resources.h"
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

constexpr const char *kTAG = "clock";

struct Palette {
    uint32_t bg, card, text, muted, accent, track;
};

const Palette &palette() {
    static const Palette light = { 0xD6D3D1, 0xFFFFFF, 0x1C1917, 0x57534E, 0x78716C, 0xA8A29E };
    static const Palette dark = { 0x1B1815, 0x2A241E, 0xF4EDE2, 0xBFB2A2, 0x2563EB, 0x3A332B };
    return settings_shelf_dark() ? dark : light;
}

const lv_font_t *body_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_BODY);
    return font ? font : &lv_font_montserrat_24;
}

// The clock's face: Agdasima Bold, the digits and the colon.
const lv_font_t *clock_font() { return &agdasima_clock; }

// The labels under the token bars wear the same personality face, at a
// size that fits under a bar.
const lv_font_t *label_font() { return &agdasima_labels; }

// The top bar's height and the token row's box, in panel pixels.
constexpr int kTopBarHeight = 72;
constexpr int kClockToBars = 100;  // the air between the digits and the bars
constexpr int kBarHeight = 14;
constexpr int kBarGap = 36;        // the air between two bars
constexpr int kNameGap = 10;       // the air between a bar and its name
constexpr int kColonGap = 40;      // the air between the digits and the colon

// The ':' glyph's two ink blobs, as fractions of its ink box. Agdasima's
// colon is two SQUARES: the upper one sits at 15% of the box's height, the
// lower one at 85%, and each is as wide as the box. The P4X does the same —
// it reads the two squares off the glyph and paints circles where they were
// (the squares read as squares on the panel).
constexpr float kColonBlobTop = 0.148f;
constexpr float kColonBlobBottom = 0.848f;
constexpr float kColonBlobHeight = 0.30f;
// A circle as wide as the square it replaces looks smaller — a square is all
// corners — so the diameter is the square's side times this.
constexpr float kColonDotFill = 1.05f;

// The cell every digit sits in: as wide as the widest digit, so a '1' does
// not make the clock narrower than a '0' and the token row under it does not
// move when the minute rolls over (the P4X draws its digits from fixed
// HH / MM segments for the same reason).
int clock_cell_width(const lv_font_t *font) {
    int widest = 0;
    for (char c = '0'; c <= '9'; ++c) {
        lv_font_glyph_dsc_t dsc{};
        if (!lv_font_get_glyph_dsc(font, &dsc, c, 0)) continue;
        widest = std::max(widest, static_cast<int>(dsc.adv_w));
    }
    return widest;
}

// One glyph's ink, as LVGL reports it: where its box starts, how wide it is,
// and where its vertical centre sits against the baseline.
struct GlyphInk {
    int advance = 0;
    int left = 0;
    int right = 0;
    int center = 0;    // the ink's centre against the baseline (negative: above)
    int baseline = 0;  // the baseline, from the line box's top
    int box_w = 0;
    int box_h = 0;
    int ofs_y = 0;
};

GlyphInk glyph_ink(const lv_font_t *font, char c) {
    GlyphInk ink;
    lv_font_glyph_dsc_t dsc{};
    if (!lv_font_get_glyph_dsc(font, &dsc, c, 0)) return ink;
    ink.advance = static_cast<int>(dsc.adv_w);
    ink.left = static_cast<int>(dsc.ofs_x);
    ink.right = static_cast<int>(dsc.ofs_x) + static_cast<int>(dsc.box_w);
    ink.box_w = static_cast<int>(dsc.box_w);
    ink.box_h = static_cast<int>(dsc.box_h);
    ink.ofs_y = static_cast<int>(dsc.ofs_y);
    // The baseline sits `line_height - base_line` below the line box's top.
    // LVGL's ofs_y is the ink box's BOTTOM edge against the baseline, so the
    // box hangs `box_h + ofs_y` above it.
    ink.baseline = static_cast<int>(font->line_height) - static_cast<int>(font->base_line);
    ink.center = -(ink.box_h + ink.ofs_y) / 2;
    return ink;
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
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_scrollable(root_, false);

    lv_obj_t *bar = lv_container_create(root_);
    lv_obj_set_size(bar, LV_PCT(100), kTopBarHeight);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    bar_ = bar;
    const MediaTopBar top = media_top_bar_build(bar, "Clock", [] { screen_manager.pop(); }, nullptr);

    // The speaker, while the token usage is being spoken. It sits in the
    // bar's right end, on the same line as the back chevron.
    voice_icon_ = lv_label_create(bar);
    lv_obj_set_clickable(voice_icon_, false);
    lv_obj_set_style_pad_all(voice_icon_, 8, 0);
    lv_label_set_text(voice_icon_, TABLER_VOLUME_2);
    lv_obj_set_style_text_font(voice_icon_, &icon_36, 0);
    lv_obj_set_style_text_color(voice_icon_, lv_color_hex(p.accent), 0);
    lv_obj_set_hidden(voice_icon_, true);
    media_top_bar_fit_title(bar, top.title);

    // The four digits, one per cell, and the colon's two dots between the
    // hour and the minute. The clock is drawn from cells, not from one
    // string, so the colon can be a pair of dots that blinks in place.
    for (int i = 0; i < 4; i++) {
        lv_obj_t *label = lv_label_create(root_);
        lv_label_set_text(label, "");
        lv_obj_set_style_text_font(label, clock_font(), 0);
        lv_obj_set_style_text_color(label, lv_color_hex(p.accent), 0);
        lv_obj_set_clickable(label, false);
        digit_label_[i] = label;
    }

    for (int i = 0; i < 2; i++) {
        lv_obj_t *dot = lv_obj_create(root_);
        lv_obj_remove_style_all(dot);
        lv_obj_set_style_bg_color(dot, lv_color_hex(p.accent), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(dot, 0, 0);
        lv_obj_set_style_pad_all(dot, 0, 0);
        lv_obj_set_clickable(dot, false);
        lv_obj_set_hidden(dot, true);
        dot_[i] = dot;
    }

    // The token row: one column per provider, the bar with its name under
    // it.
    usage_ = lv_container_create(root_);
    lv_obj_set_style_bg_opa(usage_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(usage_, 0, 0);
    lv_obj_set_style_pad_all(usage_, 0, 0);
    lv_obj_set_scrollable(usage_, false);

    static constexpr const char *kNames[3] = { "Zhipu", "Kimi", "MiniMax" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *col = lv_container_create(usage_);
        lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(col, 0, 0);
        lv_obj_set_style_pad_all(col, 0, 0);
        lv_obj_set_scrollable(col, false);
        lv_obj_t *label = lv_label_create(col);
        lv_label_set_text(label, kNames[i]);
        lv_obj_set_style_text_font(label, label_font(), 0);
        lv_obj_set_style_text_color(label, lv_color_hex(p.muted), 0);
        lv_obj_set_clickable(label, false);
        bar_name_[i] = label;
        bar_track_[i] = lv_obj_create(col);
        lv_obj_set_style_radius(bar_track_[i], kBarHeight / 2, 0);
        lv_obj_set_style_bg_color(bar_track_[i], lv_color_hex(p.track), 0);
        lv_obj_set_style_bg_opa(bar_track_[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(bar_track_[i], 0, 0);
        lv_obj_set_style_pad_all(bar_track_[i], 0, 0);
        lv_obj_set_scrollable(bar_track_[i], false);
        bar_fill_[i] = lv_obj_create(bar_track_[i]);
        lv_obj_set_pos(bar_fill_[i], 0, 0);
        lv_obj_set_size(bar_fill_[i], 0, kBarHeight);
        lv_obj_set_style_radius(bar_fill_[i], kBarHeight / 2, 0);
        lv_obj_set_style_bg_color(bar_fill_[i], lv_color_hex(p.accent), 0);
        lv_obj_set_style_bg_opa(bar_fill_[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(bar_fill_[i], 0, 0);
        lv_obj_set_style_pad_all(bar_fill_[i], 0, 0);
        lv_obj_set_scrollable(bar_fill_[i], false);
        lv_obj_set_clickable(bar_fill_[i], false);
    }

    // The gesture layer: a tap asks for the token usage in words, a swipe
    // down leaves the clock for the videos behind it.
    gesture_ = lv_obj_create(root_);
    lv_obj_set_size(gesture_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(gesture_, 0, kTopBarHeight);
    lv_obj_set_style_bg_opa(gesture_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(gesture_, 0, 0);
    lv_obj_set_style_pad_all(gesture_, 0, 0);
    lv_obj_set_clickable(gesture_, true);
    lv_obj_set_scrollable(gesture_, false);
    lv_obj_add_event_fn(gesture_, LV_EVENT_PRESSED, [this](lv_event_t *event) {
        swiped_ = false;
        lv_indev_t *indev = lv_event_get_indev(event);
        if (indev) lv_indev_get_point(indev, &press_);
    });
    lv_obj_add_event_fn(gesture_, LV_EVENT_PRESSING, [this](lv_event_t *event) {
        if (swiped_) return;
        lv_indev_t *indev = lv_event_get_indev(event);
        if (!indev) return;
        lv_point_t point = {};
        lv_indev_get_point(indev, &point);
        const int32_t dx = point.x - press_.x;
        const int32_t dy = point.y - press_.y;
        if (std::abs(dy) >= 100 && std::abs(dy) > std::abs(dx)) {
            if (dy > 0) {
                swiped_ = true;
                stop_voice();
                screen_manager.pop();
            }
            return;
        }
    });
    lv_obj_add_event_fn(gesture_, LV_EVENT_CLICKED, [this](lv_event_t *) {
        if (swiped_) return;
        speak_usage();
    });

    // The clock is the whole screen until something is said: no bar, no
    // provider names.
    update_voice_indicator();
}

void BenbenClockScreen::onEnter() {
    eco_screen::hold_awake(true);
    setenv("TZ", "CST-8", 1);
    tzset();
    update_time();
    update_bars();
    layout_clock();
    clock_timer_ = lv_timer_create([](lv_timer_t *timer) {
        static_cast<BenbenClockScreen *>(lv_timer_get_user_data(timer))->update_time();
    }, 250, this);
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
    stop_voice();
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
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *context = static_cast<FetchContext *>(arg);
        auto weak = context->weak;
        const uint32_t gen = context->generation;
        delete context;
        std::string body;
        station::CallStatus status = station::CallStatus::Ok;
        auto snapshot = std::make_shared<Snapshot>();
        if (station::http_call("GET", "/clock", nullptr, &body, &status)) {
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
        } else {
            ESP_LOGW(kTAG, "clock feed failed: %s (int_free=%u)",
                     station::call_status_name(status), heap_internal_free());
        }
        lv_lock();
        lv_async_call([weak, snapshot, gen] {
            if (auto self = weak.lock(); self && self->generation_.load() == gen) {
                self->loading_ = false;
                self->apply_snapshot(snapshot);
            }
        });
        lv_unlock();
    };
    run(arg);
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
    if (snapshot_ && snapshot_->ok) last_ok_ms_ = (uint32_t)(esp_timer_get_time() / 1000);
    update_time();
    update_bars();
    layout_clock();
}

void BenbenClockScreen::update_time() {
    if (!digit_label_[0]) return;
    const time_t now = time(nullptr);
    struct tm tmnow = {};
    localtime_r(&now, &tmnow);
    char text[5];
    if (now > 1700000000) {
        std::strftime(text, sizeof(text), "%H%M", &tmnow);
    } else {
        std::strcpy(text, "----");
    }
    if (std::memcmp(digits_, text, 4) != 0) {
        std::memcpy(digits_, text, 4);
        digits_[4] = '\0';
        for (int i = 0; i < 4; i++) {
            const char digit[2] = { digits_[i], '\0' };
            lv_label_set_text(digit_label_[i], digit);
        }
        layout_clock();
    }
    const bool known = now > 1700000000;
    for (int i = 0; i < 4; i++) {
        lv_obj_set_hidden(digit_label_[i], !known);
    }
    // The colon blinks on the wall clock: lit for a second, dark for a
    // second (the P4X's colon — one second per state change, not a fast
    // flicker).
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const bool lit = ((now_ms / 1000) & 1) == 0;
    for (int i = 0; i < 2; i++) {
        if (dot_[i]) lv_obj_set_hidden(dot_[i], !known || !lit);
    }
}

void BenbenClockScreen::layout_clock() {
    if (!digit_label_[0]) return;
    const lv_font_t *font = clock_font();
    const int panel_w = lv_obj_get_width(root_);
    const int panel_h = lv_obj_get_height(root_);

    const int cell = clock_cell_width(font);
    const GlyphInk colon = glyph_ink(font, ':');
    const int colon_cell = colon.advance;
    const int total = 4 * cell + colon_cell + 2 * kColonGap;
    const int x0 = (panel_w - total) / 2;
    const int line_height = static_cast<int>(font->line_height);

    // The clock's digits and the token bars are one composition, centred
    // vertically on the panel. Measure what the eye sees: the digits' ink
    // (not their line box, whose ascent and descent are mostly air) and the
    // bars; the provider names hang under the bars while the usage is
    // spoken and do not move the composition.
    const GlyphInk digits = glyph_ink(font, '0');
    const int ink_top_in_line = digits.baseline - digits.box_h - digits.ofs_y;
    const int ink_height = digits.box_h;
    const int name_height = static_cast<int>(label_font()->line_height);
    const int usage_height = kBarHeight + kNameGap + name_height;
    const int group_height = ink_height + kClockToBars + kBarHeight;
    const int group_top = std::max(0, (panel_h - group_height) / 2);
    const int top = group_top - ink_top_in_line;
    const int usage_top = group_top + ink_height + kClockToBars;

    // The four cells: two for the hour, the colon, two for the minute.
    const int colon_x = x0 + 2 * cell + kColonGap;
    const int cell_x[4] = {
        x0,
        x0 + cell,
        colon_x + colon_cell + kColonGap,
        colon_x + colon_cell + kColonGap + cell,
    };
    int ink_left = x0;
    int ink_right = x0 + total;
    int hour_ink_right = x0;
    int minute_ink_left = x0 + total;
    for (int i = 0; i < 4; i++) {
        const GlyphInk ink = glyph_ink(font, digits_[i]);
        const int dx = cell_x[i] + (cell - ink.advance) / 2;
        lv_obj_set_pos(digit_label_[i], dx, top);
        if (i == 0) ink_left = dx + ink.left;
        if (i == 1) hour_ink_right = dx + ink.right;
        if (i == 2) minute_ink_left = dx + ink.left;
        if (i == 3) ink_right = dx + ink.right;
    }

    // The colon's two dots, where the ':' glyph's two squares were, and
    // centred on the digits' ink: the glyph's box is lifted until its middle
    // sits on the digits' middle (the P4X moves its colon the same way).
    // Horizontally the dots sit halfway between the hour's last ink and the
    // minute's first ink — a '1' has a wide side bearing, so the fixed cell
    // would leave the colon nearer the hour than the minute.
    const int digits_center = top + digits.baseline + digits.center;
    const int colon_baseline = digits_center - colon.center;
    const int colon_box_top = colon_baseline - colon.box_h - colon.ofs_y;
    const int dot_size = std::max(8, static_cast<int>(colon.box_h * kColonBlobHeight * kColonDotFill));
    const int dot_x = (hour_ink_right + minute_ink_left) / 2 - dot_size / 2;
    const float blobs[2] = { kColonBlobTop, kColonBlobBottom };
    for (int i = 0; i < 2; i++) {
        if (!dot_[i]) continue;
        lv_obj_set_size(dot_[i], dot_size, dot_size);
        lv_obj_set_style_radius(dot_[i], dot_size / 2, 0);
        const int y = colon_box_top + static_cast<int>(blobs[i] * colon.box_h) - dot_size / 2;
        lv_obj_set_pos(dot_[i], dot_x, y);
    }

    // The token row: the first bar starts where the hour's ink starts, the
    // last ends where the minute's ink ends, and the one between them sits
    // in the middle (the P4X's rule).
    if (usage_) {
        lv_obj_set_pos(usage_, 0, usage_top);
        lv_obj_set_size(usage_, LV_PCT(100), usage_height);
    }
    const int span = ink_right - ink_left;
    const int bar_width = span > 0 ? (span - kBarGap * 2) / 3 : 0;
    bar_width_ = bar_width > 0 ? bar_width : 0;
    for (int i = 0; i < 3; i++) {
        lv_obj_t *col = lv_obj_get_parent(bar_name_[i]);
        if (!col) continue;
        int x = 0;
        if (bar_width_ > 0) {
            if (i == 0) x = ink_left;
            else if (i == 1) x = ink_left + (span - bar_width_) / 2;
            else x = ink_right - bar_width_;
        }
        lv_obj_set_pos(col, x, 0);
        lv_obj_set_size(col, bar_width_ > 0 ? bar_width_ : 1, usage_height);
        // The bar on top, its name under it.
        lv_obj_set_size(bar_track_[i], bar_width_ > 0 ? bar_width_ : 1, kBarHeight);
        lv_obj_align(bar_track_[i], LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_align(bar_name_[i], LV_ALIGN_TOP_MID, 0, kBarHeight + kNameGap);
    }
    update_bars();
}

void BenbenClockScreen::update_bars() {
    const Palette &p = palette();
    for (int i = 0; i < 3; i++) {
        const bool has = snapshot_ && snapshot_->has[i];
        const int pct = has ? snapshot_->percent[i] : 0;
        const int width = has ? std::max(kBarHeight,
                                         (bar_width_ * std::max(0, std::min(100, pct))) / 100)
                              : 0;
        lv_obj_set_width(bar_fill_[i], width);
        lv_obj_set_hidden(bar_fill_[i], !has);
        if (has) {
            lv_obj_set_style_bg_color(bar_fill_[i],
                                      lv_color_hex(pct >= 100 ? p.muted : p.accent), 0);
        }
    }
}

void BenbenClockScreen::speak_usage() {
    if (voice_active_) {
        stop_voice();
        return;
    }
    voice_generation_.fetch_add(1);
    voice_stop_.store(false);
    voice_active_ = true;
    update_voice_indicator();
    auto self = std::static_pointer_cast<BenbenClockScreen>(shared_from_this());
    auto *context = new VoiceContext{ self, voice_generation_.load() };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        voice_task, "clock_voice", 16384, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created = xTaskCreate(voice_task, "clock_voice", 16384, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        voice_active_ = false;
        update_voice_indicator();
    }
}

void BenbenClockScreen::stop_voice() {
    voice_generation_.fetch_add(1);
    voice_stop_.store(true);
    audio_output_close();
    voice_active_ = false;
    update_voice_indicator();
}

void BenbenClockScreen::update_voice_indicator() {
    // The clock owns the whole screen: the bar (the back chevron, the title
    // and the speaker) and the provider names appear only while the token
    // usage is being spoken, and go away when the voice ends. The bars
    // themselves stay put.
    if (bar_) lv_obj_set_hidden(bar_, !voice_active_);
    if (voice_icon_) lv_obj_set_hidden(voice_icon_, !voice_active_);
    for (int i = 0; i < 3; i++) {
        if (bar_name_[i]) lv_obj_set_hidden(bar_name_[i], !voice_active_);
    }
}

void BenbenClockScreen::voice_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *context = static_cast<VoiceContext *>(arg);
        auto weak = context->weak;
        const uint32_t gen = context->generation;
        delete context;
        auto still_running = [weak, gen]() {
            auto self = weak.lock();
            return self && self->voice_generation_.load() == gen && !self->voice_stop_.load();
        };
        if (still_running()) vTaskDelay(pdMS_TO_TICKS(600));
        if (still_running()) {
            const esp_err_t err = audio_output_open(48000, 16, 2, AudioContent::Music);
            if (err == ESP_OK) {
                if (!still_running()) {
                    audio_output_close();
                } else {
                    uint8_t pending[4] = {};
                    std::size_t pending_len = 0;
                    station::http_stream_binary(
                        "/clock/voice",
                        [still_running, &pending, &pending_len](uint8_t *data, std::size_t len) {
                            if (!still_running()) return false;
                            std::size_t offset = 0;
                            if (pending_len > 0) {
                                uint8_t frame[4] = {};
                                for (std::size_t i = 0; i < pending_len; i++) frame[i] = pending[i];
                                std::size_t fill = pending_len;
                                while (fill < 4 && offset < len) frame[fill++] = data[offset++];
                                if (fill < 4) {
                                    for (std::size_t i = 0; i < fill; i++) pending[i] = frame[i];
                                    pending_len = fill;
                                    return true;
                                }
                                if (audio_output_write(frame, 4) != ESP_OK) return false;
                                pending_len = 0;
                            }
                            const std::size_t remaining = len - offset;
                            const std::size_t aligned = remaining & ~static_cast<std::size_t>(3);
                            if (aligned > 0 &&
                                audio_output_write(data + offset, aligned) != ESP_OK) {
                                return false;
                            }
                            offset += aligned;
                            while (offset < len) pending[pending_len++] = data[offset++];
                            return true;
                        },
                        120);
                    audio_output_close();
                }
            }
        }
        lv_lock();
        lv_async_call([weak, gen] {
            if (auto self = weak.lock(); self && self->voice_generation_.load() == gen) {
                self->voice_active_ = false;
                self->update_voice_indicator();
            }
        });
        lv_unlock();
    };
    run(arg);
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}
