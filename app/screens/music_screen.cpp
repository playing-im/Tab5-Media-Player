/* SPDX-License-Identifier: MIT */
#include "music_screen.hpp"

#include "audio/audio_output.hpp"
#include "esp_log.h"
#include "heap_info.hpp"
#include "lvgl.hpp"
#include "screens/benben_clock_screen.hpp"
#include "screens/hygge_quote_screen.hpp"
#include "screens/media_controls.hpp"
#include "resources.h"
#include "screen_manager.hpp"
#include "settings.hpp"
#include "station_client.hpp"
#include "ui_font.hpp"
#include "widgets.hpp"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr const char *kTAG = "music";
constexpr int kCardGap = 10;
constexpr int kCardHeight = 92;
// Both music surfaces share Stack-chan's quiet-clock rule: playback or a
// track change keeps the screen alive; seven quiet minutes return to the
// persona's standby screen. The simulator can shorten only its own timeout
// so the integration check does not have to wait seven real minutes.
constexpr int64_t kMusicIdleTimeoutUs = 420LL * 1000000LL;

int64_t music_idle_timeout_us() {
#ifndef ESP_PLATFORM
    const char *raw = std::getenv("SIMULATOR_MUSIC_IDLE_TIMEOUT_MS");
    if (raw && *raw) {
        char *end = nullptr;
        const long long ms = std::strtoll(raw, &end, 10);
        if (end != raw && end && *end == '\0' && ms > 0) return ms * 1000LL;
    }
#endif
    return kMusicIdleTimeoutUs;
}

// 300 ms of 48 kHz stereo s16le PCM is buffered before the output opens so
// the first I2S writes never underrun while ffmpeg/network catch up.
constexpr std::size_t kAudioPrebufferBytes = 48000 * 4 * 3 / 10;

struct Palette {
    uint32_t bg;       // playback pane / root background
    uint32_t card;     // queue pane background
    uint32_t card_bg;  // playlist card background
    uint32_t tile;     // number tile background
    uint32_t text, muted, accent, border, track, selection, selection_border;
};

const Palette &palette() {
    // Light: stone-300 queue pane with white cards and stone-300 ID tiles;
    // white playback pane with a stone-300 progress track. The selected track
    // outline and its ID text are black in light mode (avatar accent in dark).
    static const Palette light_hygge = {
        0xFFFFFF, 0xD6D3D1, 0xFFFFFF, 0xD6D3D1,
        0x1C1917, 0x57534E, 0xF59E0B, 0xD6D3D1, 0xD6D3D1,
        0x1C1917, 0x44403C,
    };
    static const Palette dark_hygge = {
        0x1B1815, 0x2A241E, 0x1B1815, 0x2A241E,
        0xF4EDE2, 0xBFB2A2, 0xF59E0B, 0x3D342B, 0x3A322A,
        0xF59E0B, 0x57534E,
    };
    static const Palette light_benben = {
        0xFFFFFF, 0xD6D3D1, 0xFFFFFF, 0xD6D3D1,
        0x1C1917, 0x57534E, 0x38BDF8, 0xD6D3D1, 0xD6D3D1,
        0x1C1917, 0x44403C,
    };
    static const Palette dark_benben = {
        0x1B1815, 0x2A241E, 0x1B1815, 0x2A241E,
        0xF4EDE2, 0xBFB2A2, 0x38BDF8, 0x3D342B, 0x3A322A,
        0x38BDF8, 0x57534E,
    };
    const bool benben = settings_shelf_benben();
    if (settings_shelf_dark()) return benben ? dark_benben : dark_hygge;
    return benben ? light_benben : light_hygge;
}

const lv_font_t *body_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_BODY);
    return font ? font : &lv_font_montserrat_24;
}

const lv_font_t *title_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_TITLE);
    return font ? font : &lv_font_montserrat_32;
}

uint8_t *alloc_cover(size_t size) {
#ifdef ESP_PLATFORM
    return static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
    return static_cast<uint8_t *>(malloc(size));
#endif
}

void free_cover(uint8_t *data) {
    if (!data) return;
#ifdef ESP_PLATFORM
    heap_caps_free(data);
#else
    free(data);
#endif
}

std::string json_raw(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    std::size_t pos = object.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    while (pos < object.size() && (object[pos] == ' ' || object[pos] == '\t' ||
                                   object[pos] == '\n' || object[pos] == '\r')) {
        pos++;
    }
    if (pos >= object.size()) return {};
    if (object[pos] == '"') {
        pos++;
        std::string out;
        while (pos < object.size() && object[pos] != '"') {
            if (object[pos] == '\\' && pos + 1 < object.size()) {
                pos++;
                if (object[pos] == 'n' || object[pos] == 'r' || object[pos] == 't') {
                    out.push_back(' ');
                } else if (object[pos] == 'u' && pos + 4 < object.size()) {
                    out += "?";
                    pos += 4;
                } else {
                    out.push_back(object[pos]);
                }
            } else {
                out.push_back(object[pos]);
            }
            pos++;
        }
        return out;
    }
    std::size_t end = pos;
    while (end < object.size() && object[end] != ',' && object[end] != '}' &&
           object[end] != ']' && object[end] != '\n' && object[end] != ' ') {
        end++;
    }
    return object.substr(pos, end - pos);
}

std::string json_string(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    std::size_t pos = object.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    while (pos < object.size() && (object[pos] == ' ' || object[pos] == '\t' ||
                                   object[pos] == '\n' || object[pos] == '\r')) {
        pos++;
    }
    if (pos >= object.size() || object[pos] != '"') return {};
    pos++;
    std::string out;
    while (pos < object.size() && object[pos] != '"') {
        if (object[pos] == '\\' && pos + 1 < object.size()) {
            pos++;
            if (object[pos] == 'n' || object[pos] == 'r' || object[pos] == 't') {
                out.push_back(' ');
            } else if (object[pos] == 'u' && pos + 4 < object.size()) {
                out += "?";
                pos += 4;
            } else {
                out.push_back(object[pos]);
            }
        } else {
            out.push_back(object[pos]);
        }
        pos++;
    }
    return out;
}

double json_number(const std::string &object, const char *key, double fallback) {
    const std::string raw = json_raw(object, key);
    if (raw.empty()) return fallback;
    char *end = nullptr;
    const double value = std::strtod(raw.c_str(), &end);
    return end == raw.c_str() ? fallback : value;
}

int json_int(const std::string &object, const char *key, int fallback) {
    const std::string raw = json_raw(object, key);
    if (raw.empty()) return fallback;
    char *end = nullptr;
    const long value = std::strtol(raw.c_str(), &end, 10);
    return end == raw.c_str() ? fallback : static_cast<int>(value);
}

bool json_bool(const std::string &object, const char *key, bool fallback) {
    const std::string raw = json_raw(object, key);
    if (raw == "true") return true;
    if (raw == "false") return false;
    return fallback;
}

std::string json_object_field(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    std::size_t pos = object.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    while (pos < object.size() && object[pos] != '{') {
        if (object[pos] != ' ' && object[pos] != '\t' && object[pos] != '\n' &&
            object[pos] != '\r') {
            return {};
        }
        pos++;
    }
    if (pos >= object.size()) return {};
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    const std::size_t start = pos;
    for (; pos < object.size(); pos++) {
        const char c = object[pos];
        if (in_string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') in_string = true;
        else if (c == '{') depth++;
        else if (c == '}') {
            depth--;
            if (depth == 0) return object.substr(start, pos - start + 1);
        }
    }
    return {};
}

// Parses the opaque queue array of {title, artist, duration} objects.
std::vector<MusicScreen::Track> parse_queue(const std::string &body) {
    std::vector<MusicScreen::Track> tracks;
    const std::string needle = "\"queue\":";
    std::size_t pos = body.find(needle);
    if (pos == std::string::npos) return tracks;
    pos += needle.size();
    while (pos < body.size() && body[pos] != '[') {
        if (body[pos] != ' ' && body[pos] != '\t' && body[pos] != '\n' && body[pos] != '\r') {
            return tracks;
        }
        pos++;
    }
    if (pos >= body.size()) return tracks;
    pos++;
    bool in_string = false;
    bool escaped = false;
    int depth = 0;
    std::size_t item_start = std::string::npos;
    for (; pos < body.size(); pos++) {
        const char c = body[pos];
        if (in_string) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') {
            in_string = true;
            continue;
        }
        if (c == '{') {
            if (depth == 0) item_start = pos;
            depth++;
        } else if (c == '}') {
            depth--;
            if (depth == 0 && item_start != std::string::npos) {
                const std::string item = body.substr(item_start, pos - item_start + 1);
                MusicScreen::Track track;
                track.title = json_string(item, "title");
                track.artist = json_string(item, "artist");
                track.duration = json_number(item, "duration", 0.0);
                if (!track.title.empty()) tracks.push_back(std::move(track));
                item_start = std::string::npos;
            }
        } else if (c == ']' && depth == 0) {
            break;
        }
    }
    return tracks;
}

}  // namespace

MusicScreen::CoverImage::~CoverImage() { free_cover(data); }

std::atomic<MusicScreen::Mode> MusicScreen::active_mode_{ MusicScreen::Mode::Listening };

void MusicScreen::build() {
    const Palette &p = palette();
    // Benben mirrors both pane positions AND widths: the wide 768 px playback
    // pane sits left, the narrow 512 px queue sits right. Hygge keeps the
    // original 512 px queue on the left and 768 px playback pane on the right.
    const bool cover_on_left = settings_shelf_benben();
    const int list_x = cover_on_left ? kRightWidth : 0;
    const int cover_x = cover_on_left ? 0 : kListWidth;
    lv_obj_set_style_bg_color(root_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(p.text), 0);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_scrollable(root_, false);

    // Playlist pane: right for Benben, left for Hygge.
    list_panel_ = lv_obj_create(root_);
    lv_obj_remove_style_all(list_panel_);
    lv_obj_set_size(list_panel_, kListWidth, kHeight);
    lv_obj_set_pos(list_panel_, list_x, 0);
    lv_obj_set_style_bg_color(list_panel_, lv_color_hex(p.card), 0);
    lv_obj_set_style_bg_opa(list_panel_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(list_panel_, 24, 0);
    lv_obj_set_style_pad_top(list_panel_, 16, 0);
    lv_obj_set_style_pad_bottom(list_panel_, 20, 0);
    lv_obj_set_style_pad_row(list_panel_, 12, 0);
    lv_obj_set_flex_flow(list_panel_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list_panel_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(list_panel_, false);
    lv_obj_set_clickable(list_panel_, false);

    list_ = lv_obj_create(list_panel_);
    lv_obj_remove_style_all(list_);
    lv_obj_set_size(list_, kListWidth - 48, kHeight - 16 - 20);
    lv_obj_set_flex_flow(list_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(list_, kCardGap, 0);
    lv_obj_set_scroll_dir(list_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list_, LV_SCROLLBAR_MODE_OFF);

    // Playback pane: cover top, progress + info + controls middle, meta bottom.
    lv_obj_t *panel = lv_obj_create(root_);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, kRightWidth, kHeight);
    lv_obj_set_pos(panel, cover_x, 0);
    lv_obj_set_style_pad_hor(panel, kRightPad, 0);
    lv_obj_set_style_pad_top(panel, 24, 0);
    lv_obj_set_style_pad_bottom(panel, 12, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(panel, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(panel, false);
    lv_obj_set_clickable(panel, false);

    cover_slot_ = lv_obj_create(panel);
    lv_obj_remove_style_all(cover_slot_);
    lv_obj_set_size(cover_slot_, kRightContent, kCoverSize);
    lv_obj_set_scrollable(cover_slot_, false);
    lv_obj_set_clickable(cover_slot_, false);
    image_ = lv_image_create(cover_slot_);
    lv_obj_set_clickable(image_, false);
    lv_obj_set_pos(image_, (kRightContent - kCoverSize) / 2, 0);
    lv_obj_set_hidden(image_, true);
    lv_obj_t *info = lv_obj_create(panel);
    lv_obj_remove_style_all(info);
    lv_obj_set_size(info, kCoverSize, 48);
    lv_obj_set_flex_flow(info, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(info, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(info, 12, 0);
    lv_obj_set_scrollable(info, false);
    lv_obj_set_clickable(info, false);
    lv_obj_t *left_col = lv_obj_create(info);
    lv_obj_remove_style_all(left_col);
    lv_obj_set_width(left_col, 0);
    lv_obj_set_flex_grow(left_col, 1);
    lv_obj_set_height(left_col, lv_font_get_line_height(body_font()));
    lv_obj_set_scrollable(left_col, false);
    lv_obj_set_clickable(left_col, false);
    title_label_ = lv_label_create(left_col);
    lv_obj_set_size(title_label_, LV_PCT(100), lv_font_get_line_height(body_font()));
    lv_label_set_long_mode(title_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(title_label_, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_text_font(title_label_, body_font(), 0);
    lv_obj_set_style_text_color(title_label_, lv_color_hex(p.text), 0);
    lv_obj_set_style_text_outline_stroke_width(title_label_, 1, 0);
    lv_obj_set_style_text_outline_stroke_color(title_label_, lv_color_hex(p.text), 0);
    lv_obj_set_style_text_outline_stroke_opa(title_label_, LV_OPA_COVER, 0);
    lv_label_set_text(title_label_, "");
    lv_obj_set_clickable(title_label_, false);
    message_label_ = lv_label_create(info);
    lv_label_set_long_mode(message_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_max_width(message_label_, 300, 0);
    lv_obj_set_style_text_align(message_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(message_label_, body_font(), 0);
    lv_obj_set_style_text_color(message_label_, lv_color_hex(p.accent), 0);
    lv_label_set_text(message_label_, "");
    lv_obj_set_hidden(message_label_, true);
    lv_obj_set_clickable(message_label_, false);
    lv_obj_t *right_col = lv_obj_create(info);
    lv_obj_remove_style_all(right_col);
    lv_obj_set_width(right_col, 0);
    lv_obj_set_flex_grow(right_col, 1);
    lv_obj_set_height(right_col, lv_font_get_line_height(body_font()));
    lv_obj_set_scrollable(right_col, false);
    lv_obj_set_clickable(right_col, false);
    artist_label_ = lv_label_create(right_col);
    lv_obj_set_size(artist_label_, LV_PCT(100), lv_font_get_line_height(body_font()));
    lv_label_set_long_mode(artist_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(artist_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_font(artist_label_, body_font(), 0);
    lv_obj_set_style_text_color(artist_label_, lv_color_hex(p.muted), 0);
    lv_obj_set_style_text_outline_stroke_width(artist_label_, 1, 0);
    lv_obj_set_style_text_outline_stroke_color(artist_label_, lv_color_hex(p.muted), 0);
    lv_obj_set_style_text_outline_stroke_opa(artist_label_, LV_OPA_COVER, 0);
    lv_label_set_text(artist_label_, "");
    lv_obj_set_clickable(artist_label_, false);

    progress_track_ = lv_obj_create(panel);
    lv_obj_remove_style_all(progress_track_);
    lv_obj_set_size(progress_track_, kCoverSize, 8);
    lv_obj_set_style_radius(progress_track_, 4, 0);
    lv_obj_set_style_bg_color(progress_track_, lv_color_hex(p.track), 0);
    lv_obj_set_style_bg_opa(progress_track_, LV_OPA_COVER, 0);
    lv_obj_set_clickable(progress_track_, false);
    lv_obj_set_scrollable(progress_track_, false);
    lv_obj_set_style_translate_y(progress_track_, -6, 0);
    lv_obj_set_hidden(progress_track_, true);
    progress_fill_ = lv_obj_create(progress_track_);
    lv_obj_remove_style_all(progress_fill_);
    lv_obj_set_size(progress_fill_, 0, 8);
    lv_obj_set_pos(progress_fill_, 0, 0);
    lv_obj_set_style_radius(progress_fill_, 4, 0);
    lv_obj_set_style_bg_color(progress_fill_, lv_color_hex(p.accent), 0);
    lv_obj_set_style_bg_opa(progress_fill_, LV_OPA_COVER, 0);
    lv_obj_set_clickable(progress_fill_, false);
    lv_obj_set_scrollable(progress_fill_, false);
    time_row_ = lv_obj_create(panel);
    lv_obj_remove_style_all(time_row_);
    lv_obj_set_size(time_row_, kCoverSize, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(time_row_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(time_row_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(time_row_, false);
    lv_obj_set_clickable(time_row_, false);
    lv_obj_set_hidden(time_row_, true);
    time_current_ = lv_label_create(time_row_);
    lv_obj_set_style_text_font(time_current_, body_font(), 0);
    lv_obj_set_style_text_color(time_current_, lv_color_hex(p.muted), 0);
    lv_label_set_text(time_current_, "0:00");
    lv_obj_set_clickable(time_current_, false);
    time_duration_ = lv_label_create(time_row_);
    lv_obj_set_style_text_font(time_duration_, body_font(), 0);
    lv_obj_set_style_text_color(time_duration_, lv_color_hex(p.muted), 0);
    lv_label_set_text(time_duration_, "0:00");
    lv_obj_set_clickable(time_duration_, false);

    gesture_ = lv_obj_create(root_);
    lv_obj_set_size(gesture_, kRightWidth, kHeight);
    lv_obj_set_pos(gesture_, cover_x, 0);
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
        if (std::abs(dy) >= 80 && std::abs(dy) > std::abs(dx)) {
            swiped_ = true;
            if (dy > 0) {
                // Downward swipe is always the way back, even when the
                // station/source is unavailable or rejected.
                screen_manager.pop();
            } else if (can_control()) {
                send_control("volumeup");
            }
            return;
        }
        if (std::abs(dx) < 80 || std::abs(dx) <= std::abs(dy)) return;
        swiped_ = true;
        if (can_control()) send_control(dx > 0 ? "next" : "previous");
    });
    lv_obj_add_event_fn(gesture_, LV_EVENT_CLICKED, [this](lv_event_t *) {
        if (swiped_ || !can_control()) return;
        send_control("playpause");
    });

    // Full-screen loading state, laid out like the shelf's Watching loader:
    // mark, brand line, progress bar and caption centred on the panel.
    // Opening Roon shows the Roon mark animation ported from Stack-chan;
    // listening.im keeps its five-bar listening marker.
    lv_obj_t *loader_root = nullptr;
    if (roon_mode()) {
        roon_loader_ = roon_loader_create(root_, p.bg, p.text, p.muted, p.accent, true);
        loader_root = roon_loader_.root;
    } else {
        loader_ = listening_loader_create(root_, p.bg, p.text, p.muted, p.accent, true);
        loader_root = loader_.root;
    }
    lv_obj_set_size(loader_root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_floating(loader_root, true);
    lv_obj_align(loader_root, LV_ALIGN_CENTER, 0, 0);
    wake_avatar_.create(root_);
    wake_avatar_.refresh_theme(settings_shelf_dark(), settings_shelf_benben());
}

void MusicScreen::onEnter() {
    active_mode_.store(mode_);
    theme_ = settings_shelf_dark() ? "dark" : "light";
    member_ = settings_shelf_benben() ? "benben" : "hygge";
    wake_avatar_.refresh_theme(settings_shelf_dark(), settings_shelf_benben());
    saved_volume_ = audio_output_volume();
    if (!state_timer_) {
        state_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<MusicScreen *>(lv_timer_get_user_data(timer));
            if (!self->check_idle_timeout()) self->schedule_state();
        }, 1000, this);
    } else {
        lv_timer_resume(state_timer_);
    }
    if (!progress_timer_) {
        progress_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<MusicScreen *>(lv_timer_get_user_data(timer));
            self->update_progress();
        }, 250, this);
    } else {
        lv_timer_resume(progress_timer_);
    }
    // Opening Music never auto-plays: the first state fetch below decides
    // how to handle a lingering local listening player (silent pause) while
    // leaving Roon playback alone.
    initial_state_handled_ = false;
    state_error_ = false;
    entering_ = true;
    entry_notice_.clear();
    entry_notice_pending_ = true;
    idle_activity_us_ = esp_timer_get_time();
    idle_track_.clear();
    schedule_state();
    update_loader();
}

void MusicScreen::onExit() {
    Mode expected = mode_;
    active_mode_.compare_exchange_strong(expected, Mode::Listening);
    generation_.fetch_add(1);
    cover_generation_.fetch_add(1);
    state_fetching_.store(false);
    cover_fetching_.store(false);
    if (state_timer_) {
        lv_timer_delete(state_timer_);
        state_timer_ = nullptr;
    }
    if (progress_timer_) {
        lv_timer_delete(progress_timer_);
        progress_timer_ = nullptr;
    }
    if (notice_timer_) {
        lv_timer_delete(notice_timer_);
        notice_timer_ = nullptr;
    }
    entry_notice_.clear();
    stop_audio();
    if (roon_mode()) roon_loader_set_active(roon_loader_, false);
    else listening_loader_set_active(loader_, false);
    audio_output_apply_volume(saved_volume_);
    wake_avatar_.destroy();
}

void MusicScreen::schedule_state() {
    if (state_fetching_.load()) return;
    state_fetching_.store(true);
    auto self = std::static_pointer_cast<MusicScreen>(shared_from_this());
    const uint32_t serial = state_serial_.fetch_add(1) + 1;
    auto *context = new StateTaskContext{
        self, generation_.load(), serial, mode_name(), theme_, member_,
    };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        state_task, "music_state", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(state_task, "music_state", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        state_fetching_.store(false);
    }
}

void MusicScreen::state_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before the task exits.
    auto run = [](void *arg) {

        auto *context = static_cast<StateTaskContext *>(arg);
        const std::weak_ptr<MusicScreen> weak = context->weak;
        const uint32_t gen = context->generation;
        const uint32_t serial = context->serial;
        const std::string mode = context->mode;
        const std::string theme = context->theme;
        const std::string member = context->member;
        delete context;
        const std::string path =
            "/music/state?mode=" + mode + "&theme=" + theme + "&member=" + member;
        std::string body;
        station::CallStatus status = station::CallStatus::Ok;
        const bool ok = station::http_call("GET", path.c_str(), nullptr, &body, &status);
        if (!ok) {
            ESP_LOGW(kTAG, "music state failed: %s (int_free=%u)",
                     station::call_status_name(status), heap_internal_free());
        }
        lv_lock();
        lv_async_call([weak, gen, serial, ok, body] {
            if (auto self = weak.lock();
                self && self->generation_.load() == gen && self->state_serial_.load() == serial) {
                self->state_fetching_.store(false);
                self->finish_state(ok, body, true);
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


void MusicScreen::finish_state(bool ok, const std::string &body, bool from_poll) {
    if (!ok) {
        station_ok_ = false;
        have_state_ = false;
        state_error_ = true;
        if (audio_active_.load()) stop_audio();
        update_progress();
        update_loader();
        set_status("Station unavailable");
        if (!roon_mode() && ++station_failures_ >= 3) {
            fallback_to_default();
        }
        return;
    }
    State state;
    state.ok = json_bool(body, "ok", false);
    state.source = json_string(body, "source");
    state.state = json_string(body, "state");
    state.title = json_string(body, "title");
    state.artist = json_string(body, "artist");
    state.album = json_string(body, "album");
    state.source_label = json_string(body, "source_label");
    state.cover_key = json_string(body, "cover_key");
    state.cover_paused_key = json_string(body, "cover_paused_key");
    state.message = json_string(body, "message");
    state.track_id = json_string(body, "track_id");
    state.should_play = json_bool(body, "should_play", false);
    state.position = json_number(body, "position", 0.0);
    state.duration = json_number(body, "duration", 0.0);
    state.volume = json_int(body, "volume", 60);
    state.index = json_int(body, "index", -1);
    state.queue = parse_queue(body);
    const std::string window = json_object_field(body, "window");
    if (!window.empty()) {
        state.window_playlist = json_string(window, "playlist");
        state.window_title = json_string(window, "title");
        state.window_agent = json_string(window, "agent");
        state.window_track_count = json_int(window, "track_count", 0);
    }
    if (!state.ok) {
        station_ok_ = false;
        have_state_ = false;
        state_error_ = true;
        if (audio_active_.load()) stop_audio();
        update_progress();
        update_loader();
        set_status(state.message.empty() ? "Music unavailable" : state.message.c_str());
        if (!roon_mode() && ++station_failures_ >= 3) {
            fallback_to_default();
        }
        return;
    }
    const bool expected_source = roon_mode()
                                     ? (state.source == "roon" || state.source == "none")
                                     : (state.source == "listening" ||
                                        state.source == "schedule" || state.source == "none");
    const bool source_rejected = !expected_source;
    if (source_rejected) {
        // A mode never borrows the other source's current track. In particular,
        // an old station's Roon-first listening response is not Hygge Music.
        State rejected;
        rejected.ok = true;
        rejected.source = "none";
        rejected.source_label = roon_mode() ? "Roon" : "Listening.im";
        rejected.message = roon_mode() ? "Roon source unavailable"
                                       : "Listening.im source unavailable";
        rejected.volume = state.volume;
        state = std::move(rejected);
        if (!roon_mode() && ++station_failures_ >= 3) {
            // Do not trap someone on listening when the station keeps
            // answering with the wrong source: return to the default screen.
            fallback_to_default();
            return;
        }
    } else if (from_poll) {
        // A control error is shown on its own response, then stops sticking:
        // the first valid poll after recovery returns to state.message.
        control_message_.clear();
    }
    if (!initial_state_handled_) {
        initial_state_handled_ = true;
        if (!roon_mode() && state.source == "listening" && state.should_play) {
            // Opening Music must not auto-play the station's local listening
            // player: freeze it paused and ask the station to pause silently;
            // Roon keeps playing (it plays in its own zone, not on Tab5).
            state.state = "paused";
            state.should_play = false;
            send_control("pause", -1, true);
        }
    }
    if (!source_rejected) station_failures_ = 0;
    station_ok_ = true;
    state_error_ = state.source == "none";
    apply_state(state);
}

void MusicScreen::apply_state(const State &state) {
    state_ = state;
    have_state_ = true;
    state_at_us_ = esp_timer_get_time();

    // A timetable poster is already a resting surface, not playback. For an
    // actual music source, any non-resting state (including loading) is alive;
    // a changed title/artist is activity even when the new track is paused.
    // When a track disappears, keep its identity: stopping is not a change and
    // must not restart the quiet clock.
    const bool music_source = state.source == "listening" || state.source == "roon";
    const bool resting = state.state == "paused" || state.state == "stopped" ||
                         state.state == "standby";
    const bool playing = music_source &&
                         (state.should_play || (!state.state.empty() && !resting));
    std::string track;
    if (music_source && !state.title.empty()) {
        track = state.title + "\x1f" + state.artist;
    }
    const bool track_changed = !track.empty() && !idle_track_.empty() &&
                               track != idle_track_;
    if (playing || track_changed) idle_activity_us_ = state_at_us_;
    if (!track.empty()) idle_track_ = std::move(track);

    if (roon_mode() && entry_notice_pending_ && state.source == "roon" &&
        state.message.empty() && !state.source_label.empty()) {
        entry_notice_pending_ = false;
        entry_notice_ = state.source_label;
        if (!notice_timer_) {
            notice_timer_ = lv_timer_create([](lv_timer_t *timer) {
                auto *self = static_cast<MusicScreen *>(lv_timer_get_user_data(timer));
                self->notice_timer_ = nullptr;
                self->entry_notice_.clear();
                lv_timer_delete(timer);
                if (!self->message_label_) return;
                const std::string &message = self->control_message_.empty()
                                                 ? self->state_.message
                                                 : self->control_message_;
                lv_label_set_text(self->message_label_, message.c_str());
                lv_obj_set_hidden(self->message_label_, message.empty());
            }, 3200, this);
        }
    }
    if (message_label_) {
        std::string message = control_message_.empty() ? state.message : control_message_;
        if (message.empty() && roon_mode() && !entry_notice_.empty()) {
            message = entry_notice_;
        }
        lv_label_set_text(message_label_, message.c_str());
        lv_obj_set_hidden(message_label_, message.empty());
    }

    if (title_label_) lv_label_set_text(title_label_, state.title.c_str());
    if (artist_label_) lv_label_set_text(artist_label_, state.artist.c_str());
    // Roon volume belongs to its external zone. It must never reconfigure the
    // Tab5's local output; only listening.im opens local PCM playback.
    if (!roon_mode()) audio_output_apply_volume(state.volume);

    const bool paused = state.state == "paused" && !state.cover_paused_key.empty();
    const std::string desired = paused ? state.cover_paused_key : state.cover_key;
    if (desired.empty() && !desired_cover_key_.empty()) {
        desired_cover_key_.clear();
        requested_cover_key_.clear();
        shown_cover_key_.clear();
        failed_cover_key_.clear();
        cover_generation_.fetch_add(1);
        cover_fetching_.store(false);
        lv_obj_set_hidden(image_, true);
        image_owner_.reset();
    }
    if (!desired.empty() && desired != desired_cover_key_) {
        desired_cover_key_ = desired;
        cover_generation_.fetch_add(1);
        cover_fetching_.store(false);
        failed_cover_key_.clear();
    }
    if (!desired_cover_key_.empty() && !cover_fetching_.load() &&
        shown_cover_key_ != desired_cover_key_ &&
        failed_cover_key_ != desired_cover_key_) {
        schedule_cover(desired_cover_key_);
    }

    rebuild_queue();
    update_queue_selection();

    if (!roon_mode() && state.source == "listening" && state.should_play) {
        if (audio_active_.load()) {
            if (!audio_track_id_.empty() && audio_track_id_ != state.track_id) {
                stop_audio();
            }
        } else {
            start_audio(state);
        }
    } else if (audio_active_.load()) {
        stop_audio();
    }
    update_progress();
    update_loader();
}

void MusicScreen::rebuild_queue() {
    if (!list_) return;
    std::string signature;
    for (const Track &track : state_.queue) {
        signature += track.title;
        signature.push_back('\x1f');
        signature += track.artist;
        signature.push_back('\x1e');
    }
    if (signature == shown_queue_) return;
    shown_queue_ = signature;
    cards_.clear();
    card_icons_.clear();
    lv_obj_clean(list_);
    const Palette &p = palette();
    const int card_width = kListWidth - 48;
    constexpr int kIconBox = 48;
    constexpr int kIconGap = 14;
    const int text_width = card_width - 32 - kIconBox - kIconGap - 4;
    for (std::size_t i = 0; i < state_.queue.size(); i++) {
        const Track &track = state_.queue[i];
        lv_obj_t *card = lv_obj_create(list_);
        lv_obj_remove_style_all(card);
        lv_obj_set_size(card, card_width, kCardHeight);
        lv_obj_set_style_radius(card, 16, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(p.card_bg), 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(p.border), 0);
        lv_obj_set_style_border_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(card, 16, 0);
        lv_obj_set_style_pad_ver(card, 12, 0);
        lv_obj_set_style_pad_column(card, kIconGap, 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_20, LV_STATE_PRESSED);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(card, false);
        lv_obj_t *icon_box = lv_obj_create(card);
        lv_obj_remove_style_all(icon_box);
        lv_obj_set_size(icon_box, kIconBox, kIconBox);
        lv_obj_set_style_radius(icon_box, 12, 0);
        lv_obj_set_style_bg_color(icon_box, lv_color_hex(p.tile), 0);
        lv_obj_set_style_bg_opa(icon_box, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(icon_box, 1, 0);
        lv_obj_set_style_border_color(icon_box, lv_color_hex(p.border), 0);
        lv_obj_set_style_border_opa(icon_box, LV_OPA_COVER, 0);
        lv_obj_set_flex_flow(icon_box, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(icon_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_clickable(icon_box, false);
        lv_obj_set_scrollable(icon_box, false);
        lv_obj_t *icon = lv_label_create(icon_box);
        lv_obj_set_style_text_font(icon, body_font(), 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(p.muted), 0);
        char number[16];
        std::snprintf(number, sizeof(number), "%02u", static_cast<unsigned>(i + 1));
        lv_label_set_text(icon, number);
        lv_obj_set_clickable(icon, false);
        lv_obj_t *text_col = lv_obj_create(card);
        lv_obj_remove_style_all(text_col);
        lv_obj_set_size(text_col, text_width, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(text_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(text_col, 2, 0);
        lv_obj_set_clickable(text_col, false);
        lv_obj_set_scrollable(text_col, false);
        lv_obj_t *title = lv_label_create(text_col);
        lv_obj_set_size(title, text_width, lv_font_get_line_height(body_font()));
        lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(title, body_font(), 0);
        lv_obj_set_style_text_color(title, lv_color_hex(p.text), 0);
        lv_label_set_text(title, track.title.c_str());
        lv_obj_set_clickable(title, false);
        lv_obj_t *artist = lv_label_create(text_col);
        lv_obj_set_size(artist, text_width, lv_font_get_line_height(body_font()));
        lv_label_set_long_mode(artist, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(artist, body_font(), 0);
        lv_obj_set_style_text_color(artist, lv_color_hex(p.muted), 0);
        lv_label_set_text(artist, track.artist.c_str());
        lv_obj_set_clickable(artist, false);
        lv_obj_add_event_fn(card, LV_EVENT_CLICKED, [this, i](lv_event_t *) {
            if (!can_control()) return;
            send_control("select", static_cast<int>(i));
        });
        cards_.push_back(card);
        card_icons_.push_back(icon);
    }
    scrolled_index_ = -2;
}

void MusicScreen::update_queue_selection() {
    if (cards_.empty()) return;
    const Palette &p = palette();
    for (std::size_t i = 0; i < cards_.size(); i++) {
        const bool active = static_cast<int>(i) == state_.index;
        lv_obj_set_style_border_width(cards_[i], active ? 2 : 1, 0);
        lv_obj_set_style_border_color(
            cards_[i], lv_color_hex(active ? p.selection_border : p.border), 0);
        if (i < card_icons_.size()) {
            lv_obj_set_style_text_color(
                card_icons_[i], lv_color_hex(active ? p.selection : p.muted), 0);
            lv_obj_set_style_text_outline_stroke_width(card_icons_[i], active ? 1 : 0, 0);
            lv_obj_set_style_text_outline_stroke_color(
                card_icons_[i], lv_color_hex(active ? p.selection : p.muted), 0);
            lv_obj_set_style_text_outline_stroke_opa(card_icons_[i], LV_OPA_COVER, 0);
        }
    }
    if (state_.index >= 0 && static_cast<std::size_t>(state_.index) < cards_.size() &&
        state_.index != scrolled_index_) {
        lv_obj_scroll_to_view(cards_[static_cast<std::size_t>(state_.index)], LV_ANIM_OFF);
    }
    scrolled_index_ = state_.index;
}

void MusicScreen::schedule_cover(const std::string &key) {
    cover_fetching_.store(true);
    requested_cover_key_ = key;
    auto self = std::static_pointer_cast<MusicScreen>(shared_from_this());
    auto *context = new CoverTaskContext{ self, cover_generation_.load(), key, theme_ };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        cover_task, "music_cover", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(cover_task, "music_cover", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        cover_fetching_.store(false);
    }
}

void MusicScreen::cover_task(void *arg) {
    // Run the body in a scope so local shared_ptr/string destructors execute
    // before vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {

        auto *context = static_cast<CoverTaskContext *>(arg);
        const std::weak_ptr<MusicScreen> weak = context->weak;
        const uint32_t gen = context->generation;
        const std::string key = context->key;
        const std::string theme = context->theme;
        delete context;
        const std::string path = "/music/cover?key=" + key + "&theme=" + theme;
        std::shared_ptr<CoverImage> image;
        uint8_t *buffer = alloc_cover(kCoverBytes);
        if (buffer) {
            size_t written = 0;
            if (station::http_get_binary(path.c_str(), buffer, kCoverBytes, &written) &&
                written == kCoverBytes) {
                image = std::make_shared<CoverImage>();
                image->data = buffer;
            } else {
                free_cover(buffer);
            }
        }
        lv_lock();
        lv_async_call([weak, gen, image, key] {
            if (auto self = weak.lock(); self && self->cover_generation_.load() == gen) {
                self->cover_fetching_.store(false);
                self->requested_cover_key_.clear();
                if (image) {
                    self->shown_cover_key_ = key;
                    self->failed_cover_key_.clear();
                    self->apply_cover(image, key);
                } else {
                    self->failed_cover_key_ = key;
                }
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

void MusicScreen::apply_cover(std::shared_ptr<CoverImage> image, const std::string &key) {
    (void)key;
    dsc_ = {};
    dsc_.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc_.header.cf = LV_COLOR_FORMAT_RGB565;
    dsc_.header.w = kCoverSize;
    dsc_.header.h = kCoverSize;
    dsc_.header.stride = kCoverSize * 2;
    dsc_.data = image->data;
    dsc_.data_size = kCoverBytes;
    image_owner_ = std::move(image);
    lv_image_set_src(image_, &dsc_);
    lv_obj_set_pos(image_, (kRightContent - kCoverSize) / 2, 0);
    lv_obj_set_hidden(image_, false);
    update_loader();
}

void MusicScreen::start_audio(const State &state) {
    audio_stop_.store(false);
    const uint32_t gen = audio_generation_.fetch_add(1) + 1;
    audio_track_id_ = state.track_id;
    audio_active_.store(true);
    update_loader();
    auto self = std::static_pointer_cast<MusicScreen>(shared_from_this());
    auto *context = new AudioTaskContext{
        self, gen, state.track_id, member_, state.position, state.volume,
    };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        audio_task, "music_audio", 16384, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(audio_task, "music_audio", 16384, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        audio_active_.store(false);
    }
}

void MusicScreen::stop_audio() {
    audio_stop_.store(true);
    audio_generation_.fetch_add(1);
}

void MusicScreen::audio_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *context = static_cast<AudioTaskContext *>(arg);
        const std::weak_ptr<MusicScreen> weak = context->weak;
        const uint32_t gen = context->generation;
        const std::string member = context->member;
        const double offset = context->offset;
        const int volume = context->volume;
        delete context;
        auto still_running = [weak, gen]() {
            auto self = weak.lock();
            return self && self->audio_generation_.load() == gen &&
                   !self->audio_stop_.load();
        };
        bool opened = false;
        bool failed = false;
        uint8_t *prebuffer = alloc_cover(kAudioPrebufferBytes);
        size_t prebuffer_len = 0;
        const size_t prebuffer_target = prebuffer ? kAudioPrebufferBytes : 0;
        uint8_t pending[4] = {};
        std::size_t pending_len = 0;
        auto open_output = [&]() -> bool {
            if (opened) return true;
            if (audio_output_open(48000, 16, 2, AudioContent::Music) != ESP_OK) return false;
            opened = true;
            audio_output_apply_volume(volume);
            return true;
        };
        auto emit = [&](const uint8_t *data, std::size_t len) -> bool {
            std::size_t i = 0;
            if (pending_len > 0) {
                while (i < len && pending_len < 4) pending[pending_len++] = data[i++];
                if (pending_len == 4) {
                    if (audio_output_write(pending, 4) != ESP_OK) return false;
                    pending_len = 0;
                }
            }
            const std::size_t aligned = ((len - i) / 4) * 4;
            if (aligned > 0) {
                if (audio_output_write(const_cast<uint8_t *>(data + i), aligned) != ESP_OK) {
                    return false;
                }
                i += aligned;
            }
            while (i < len && pending_len < 4) pending[pending_len++] = data[i++];
            return true;
        };
        if (still_running()) {
            char path[160];
            std::snprintf(path, sizeof(path), "/music/audio?offset=%.2f&member=%s",
                          offset, member.c_str());
            station::http_stream_binary(
                path,
                [&](uint8_t *data, std::size_t len) -> bool {
                    if (!still_running()) return false;
                    if (!opened) {
                        if (prebuffer_target > 0) {
                            const size_t need = prebuffer_target - prebuffer_len;
                            const size_t take = std::min(need, len);
                            std::memcpy(prebuffer + prebuffer_len, data, take);
                            prebuffer_len += take;
                            if (prebuffer_len < prebuffer_target) return true;
                            if (!open_output()) {
                                failed = true;
                                return false;
                            }
                            const bool ok = emit(prebuffer, prebuffer_len);
                            prebuffer_len = 0;
                            if (!ok) {
                                failed = true;
                                return false;
                            }
                            return take < len ? emit(data + take, len - take) : true;
                        }
                        if (!open_output()) {
                            failed = true;
                            return false;
                        }
                    }
                    return emit(data, len);
                },
                30);
            if (!opened && !failed && prebuffer_len > 0 && still_running()) {
                if (open_output()) emit(prebuffer, prebuffer_len);
            }
        }
        if (opened) audio_output_close();
        free_cover(prebuffer);
        if (auto self = weak.lock()) {
            self->audio_active_.store(false);
            lv_lock();
            lv_async_call([weak] {
                if (auto self = weak.lock(); self && self->state_timer_) {
                    self->schedule_state();
                }
            });
            lv_unlock();
        }
    };
    run(arg);
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

bool MusicScreen::can_control() const {
    if (!station_ok_ || !have_state_) return false;
    if (roon_mode()) return state_.source == "roon";
    return state_.source == "listening" || state_.source == "schedule";
}

void MusicScreen::send_control(const char *control, int index, bool silent) {
    auto self = std::static_pointer_cast<MusicScreen>(shared_from_this());
    auto *context = new ControlTaskContext{
        self, control ? control : "", mode_name(), theme_, member_, index, silent,
    };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        control_task, "music_ctl", 8192, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(control_task, "music_ctl", 8192, context, 2, nullptr);
#endif
    if (created != pdPASS) delete context;
}

void MusicScreen::control_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before the task exits.
    auto run = [](void *arg) {

        auto *context = static_cast<ControlTaskContext *>(arg);
        const std::weak_ptr<MusicScreen> weak = context->weak;
        const std::string control = context->control;
        const std::string mode = context->mode;
        const std::string theme = context->theme;
        const std::string member = context->member;
        const int index = context->index;
        const bool silent = context->silent;
        delete context;
        std::string body = "{\"control\":\"" + control + "\",\"mode\":\"" + mode +
                           "\",\"theme\":\"" + theme + "\",\"member\":\"" + member + "\"";
        if (index >= 0) body += ",\"index\":" + std::to_string(index);
        body += "}";
        std::string response;
        station::http_call("POST", "/music/control", body.c_str(), &response);
        const std::string state_body = json_object_field(response, "state");
        const std::string error = silent ? std::string() : json_string(response, "error");
        lv_lock();
        lv_async_call([weak, state_body, error] {
            if (auto self = weak.lock(); self && self->state_timer_) {
                // The control response may already carry the new state: apply it
                // immediately, drop any in-flight poll that started before the
                // change, and always start a fresh poll — otherwise the dropped
                // poll would leave state_fetching_ set and the screen would stop
                // updating for good.
                self->state_serial_.fetch_add(1);
                self->state_fetching_.store(false);
                self->control_message_ = error;
                if (!state_body.empty()) {
                    self->finish_state(true, state_body);
                } else if (self->message_label_) {
                    lv_label_set_text(self->message_label_, error.c_str());
                    lv_obj_set_hidden(self->message_label_, error.empty());
                }
                self->schedule_state();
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


void MusicScreen::update_progress() {
    update_loader();
    if (!progress_track_ || !time_row_) return;
    const bool problem = !station_ok_;
    const bool resting = have_state_ && !problem && state_.source == "schedule";
    const bool playing_state = have_state_ && !problem &&
                               (state_.source == "listening" || state_.source == "roon") &&
                               state_.duration > 0.0;
    const bool show = playing_state || resting || problem;
    lv_obj_set_hidden(progress_track_, !show);
    lv_obj_set_hidden(time_row_, !show);
    if (!show) return;
    if (problem || resting) {
        lv_obj_set_width(progress_fill_, 0);
        if (problem) {
            lv_label_set_text(time_current_, "--:--");
            lv_label_set_text(time_duration_, "--:--");
        } else {
            char duration[16];
            media_format_time(duration, sizeof(duration),
                              static_cast<int64_t>(state_.duration));
            lv_label_set_text(time_current_, "0:00");
            lv_label_set_text(time_duration_, duration);
        }
        return;
    }
    const bool playing = state_.state == "playing" || state_.should_play;
    double position = state_.position;
    if (playing && state_at_us_ > 0) {
        position += (esp_timer_get_time() - state_at_us_) / 1000000.0;
    }
    position = std::max(0.0, std::min(state_.duration, position));
    const int width = static_cast<int>(
        (double)kCoverSize * position / state_.duration);
    lv_obj_set_width(progress_fill_, width);
    char current[16];
    char duration[16];
    media_format_time(current, sizeof(current), static_cast<int64_t>(position));
    media_format_time(duration, sizeof(duration), static_cast<int64_t>(state_.duration));
    lv_label_set_text(time_current_, current);
    lv_label_set_text(time_duration_, duration);
}

/* Return to the persona's standby screen (Hygge: the quote, Benben: the
   clock). Listening uses this after three failed polls; both music modes use
   it after seven minutes without playback or a track change. */
void MusicScreen::fallback_to_default() {
    if (fallback_done_) return;
    fallback_done_ = true;
    auto self = std::static_pointer_cast<MusicScreen>(shared_from_this());
    screen_manager.pop();
    if (settings_shelf_benben()) {
        screen_manager.push(std::make_shared<BenbenClockScreen>());
    } else {
        screen_manager.push(std::make_shared<HyggeQuoteScreen>());
    }
}

bool MusicScreen::check_idle_timeout() {
    if (fallback_done_ || idle_activity_us_ <= 0 ||
        screen_manager.current_screen() != this) {
        return false;
    }
    const int64_t quiet_us = esp_timer_get_time() - idle_activity_us_;
    if (quiet_us < music_idle_timeout_us()) return false;
    ESP_LOGI(kTAG, "%s quiet for %lld ms: returning to standby", mode_name(),
             static_cast<long long>(quiet_us / 1000));
    fallback_to_default();
    return true;
}

void MusicScreen::update_loader() {
    if (roon_mode()) {
        if (!roon_loader_.root) return;
    } else if (!loader_.root) {
        return;
    }
    bool loading = false;
    if (entering_ && !state_error_) {
        // The loader belongs to entering Music mode only: until the first
        // state and its cover have landed. Track switches afterwards never
        // bring it back.
        if (!have_state_ || !station_ok_ || cover_fetching_.load()) {
            loading = true;
        } else {
            entering_ = false;
        }
    }
    if (roon_mode()) roon_loader_set_active(roon_loader_, loading);
    else listening_loader_set_active(loader_, loading);
}

void MusicScreen::set_status(const char *text) {
    control_message_.clear();
    if (!message_label_) return;
    lv_label_set_text(message_label_, text ? text : "");
    lv_obj_set_hidden(message_label_, !text || !*text);
}
