/* SPDX-License-Identifier: MIT */
#include "music_screen.hpp"

#include "audio/audio_output.hpp"
#include "lvgl.hpp"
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
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr int kCardGap = 10;
constexpr int kCardHeight = 92;

struct Palette {
    uint32_t bg, card, text, muted, accent, border, track;
};

const Palette &palette() {
    static const Palette light = {
        0xF3EFE7, 0xFFFFFF, 0x1E1B16, 0x6B6257, 0xF59E0B, 0xDDD3C4, 0xE2D9CC,
    };
    static const Palette dark = {
        0x1B1815, 0x2A241E, 0xF4EDE2, 0xBFB2A2, 0xF59E0B, 0x3D342B, 0x3A322A,
    };
    return settings_shelf_dark() ? dark : light;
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

void MusicScreen::build() {
    const Palette &p = palette();
    lv_obj_set_style_bg_color(root_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(p.text), 0);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_scrollable(root_, false);

    // Left pane: playlist cards.
    list_panel_ = lv_obj_create(root_);
    lv_obj_remove_style_all(list_panel_);
    lv_obj_set_size(list_panel_, kListWidth, kHeight);
    lv_obj_set_pos(list_panel_, 0, 0);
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

    lv_obj_t *header = lv_obj_create(list_panel_);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, kListWidth - 48, 48);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(header, 8, 0);
    lv_obj_set_scrollable(header, false);
    lv_obj_set_clickable(header, false);
    lv_obj_t *back = media_icon_button(header, 48, &icon_36, TABLER_CHEVRON_LEFT,
                                       lv_color_hex(p.text));
    lv_obj_add_event_fn(back, LV_EVENT_CLICKED, [this](lv_event_t *) {
        screen_manager.pop();
    });
    header_label_ = lv_label_create(header);
    lv_obj_set_style_text_font(header_label_, title_font(), 0);
    lv_obj_set_style_text_color(header_label_, lv_color_hex(p.text), 0);
    lv_label_set_text(header_label_, "Playlist");
    lv_obj_set_clickable(header_label_, false);

    list_ = lv_obj_create(list_panel_);
    lv_obj_remove_style_all(list_);
    lv_obj_set_size(list_, kListWidth - 48, kHeight - 16 - 20 - 48 - 12);
    lv_obj_set_flex_flow(list_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(list_, kCardGap, 0);
    lv_obj_set_scroll_dir(list_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list_, LV_SCROLLBAR_MODE_OFF);

    // Right pane: cover top, progress + info + controls middle, meta bottom.
    lv_obj_t *panel = lv_obj_create(root_);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, kRightWidth, kHeight);
    lv_obj_set_pos(panel, kListWidth, 0);
    lv_obj_set_style_pad_hor(panel, kRightPad, 0);
    lv_obj_set_style_pad_top(panel, 24, 0);
    lv_obj_set_style_pad_bottom(panel, 28, 0);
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
    gesture_ = lv_obj_create(cover_slot_);
    lv_obj_set_size(gesture_, kCoverSize, kCoverSize);
    lv_obj_set_pos(gesture_, (kRightContent - kCoverSize) / 2, 0);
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
            send_control(dy < 0 ? "volumeup" : "volumedown");
            return;
        }
        if (std::abs(dx) < 80 || std::abs(dx) <= std::abs(dy)) return;
        swiped_ = true;
        send_control(dx > 0 ? "next" : "previous");
    });
    lv_obj_add_event_fn(gesture_, LV_EVENT_CLICKED, [this](lv_event_t *) {
        if (swiped_) return;
        send_control("playpause");
    });

    progress_block_ = lv_obj_create(panel);
    lv_obj_remove_style_all(progress_block_);
    lv_obj_set_size(progress_block_, kRightContent, 56);
    lv_obj_set_flex_flow(progress_block_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(progress_block_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(progress_block_, 12, 0);
    lv_obj_set_scrollable(progress_block_, false);
    lv_obj_set_clickable(progress_block_, false);
    progress_track_ = lv_obj_create(progress_block_);
    lv_obj_remove_style_all(progress_track_);
    lv_obj_set_size(progress_track_, kRightContent, 8);
    lv_obj_set_style_radius(progress_track_, 4, 0);
    lv_obj_set_style_bg_color(progress_track_, lv_color_hex(p.track), 0);
    lv_obj_set_style_bg_opa(progress_track_, LV_OPA_COVER, 0);
    lv_obj_set_clickable(progress_track_, false);
    lv_obj_set_scrollable(progress_track_, false);
    progress_fill_ = lv_obj_create(progress_track_);
    lv_obj_remove_style_all(progress_fill_);
    lv_obj_set_size(progress_fill_, 0, 8);
    lv_obj_set_pos(progress_fill_, 0, 0);
    lv_obj_set_style_radius(progress_fill_, 4, 0);
    lv_obj_set_style_bg_color(progress_fill_, lv_color_hex(p.accent), 0);
    lv_obj_set_style_bg_opa(progress_fill_, LV_OPA_COVER, 0);
    lv_obj_set_clickable(progress_fill_, false);
    lv_obj_set_scrollable(progress_fill_, false);
    lv_obj_t *time_row = lv_obj_create(progress_block_);
    lv_obj_remove_style_all(time_row);
    lv_obj_set_size(time_row, kRightContent, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(time_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(time_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(time_row, false);
    lv_obj_set_clickable(time_row, false);
    time_current_ = lv_label_create(time_row);
    lv_obj_set_style_text_font(time_current_, body_font(), 0);
    lv_obj_set_style_text_color(time_current_, lv_color_hex(p.muted), 0);
    lv_label_set_text(time_current_, "0:00");
    lv_obj_set_clickable(time_current_, false);
    time_duration_ = lv_label_create(time_row);
    lv_obj_set_style_text_font(time_duration_, body_font(), 0);
    lv_obj_set_style_text_color(time_duration_, lv_color_hex(p.muted), 0);
    lv_label_set_text(time_duration_, "0:00");
    lv_obj_set_clickable(time_duration_, false);
    lv_obj_set_hidden(progress_block_, true);

    lv_obj_t *info = lv_obj_create(panel);
    lv_obj_remove_style_all(info);
    lv_obj_set_size(info, kRightContent, 100);
    lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(info, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(info, 8, 0);
    lv_obj_set_scrollable(info, false);
    lv_obj_set_clickable(info, false);
    title_label_ = lv_label_create(info);
    lv_obj_set_size(title_label_, kRightContent, LV_SIZE_CONTENT);
    lv_label_set_long_mode(title_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(title_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(title_label_, title_font(), 0);
    lv_obj_set_style_text_color(title_label_, lv_color_hex(p.text), 0);
    lv_label_set_text(title_label_, "");
    lv_obj_set_clickable(title_label_, false);
    artist_label_ = lv_label_create(info);
    lv_obj_set_size(artist_label_, kRightContent, LV_SIZE_CONTENT);
    lv_label_set_long_mode(artist_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(artist_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(artist_label_, body_font(), 0);
    lv_obj_set_style_text_color(artist_label_, lv_color_hex(p.muted), 0);
    lv_label_set_text(artist_label_, "");
    lv_obj_set_clickable(artist_label_, false);

    lv_obj_t *controls = lv_obj_create(panel);
    lv_obj_remove_style_all(controls);
    lv_obj_set_size(controls, kRightContent, 104);
    lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(controls, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(controls, 32, 0);
    lv_obj_set_scrollable(controls, false);
    lv_obj_set_clickable(controls, false);
    lv_obj_t *prev = media_icon_button(controls, 76, &icon_48, TABLER_PLAYER_TRACK_PREV,
                                       lv_color_hex(p.text));
    lv_obj_add_event_fn(prev, LV_EVENT_CLICKED, [this](lv_event_t *) {
        send_control("previous");
    });
    lv_obj_t *play = media_icon_button(controls, 104, &icon_72, TABLER_PLAYER_PLAY,
                                       lv_color_hex(p.text), &play_icon_);
    lv_obj_add_event_fn(play, LV_EVENT_CLICKED, [this](lv_event_t *) {
        send_control("playpause");
    });
    lv_obj_t *next = media_icon_button(controls, 76, &icon_48, TABLER_PLAYER_TRACK_NEXT,
                                       lv_color_hex(p.text));
    lv_obj_add_event_fn(next, LV_EVENT_CLICKED, [this](lv_event_t *) {
        send_control("next");
    });

    lv_obj_t *aux = lv_obj_create(panel);
    lv_obj_remove_style_all(aux);
    lv_obj_set_size(aux, kRightContent, 64);
    lv_obj_set_flex_flow(aux, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(aux, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(aux, false);
    lv_obj_set_clickable(aux, false);
    lv_obj_t *meta = lv_obj_create(aux);
    lv_obj_remove_style_all(meta);
    lv_obj_set_size(meta, 440, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(meta, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(meta, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(meta, 2, 0);
    lv_obj_set_scrollable(meta, false);
    lv_obj_set_clickable(meta, false);
    source_label_ = lv_label_create(meta);
    lv_obj_set_width(source_label_, 440);
    lv_label_set_long_mode(source_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(source_label_, body_font(), 0);
    lv_obj_set_style_text_color(source_label_, lv_color_hex(p.muted), 0);
    lv_label_set_text(source_label_, "Music");
    lv_obj_set_clickable(source_label_, false);
    window_label_ = lv_label_create(meta);
    lv_obj_set_width(window_label_, 440);
    lv_label_set_long_mode(window_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(window_label_, body_font(), 0);
    lv_obj_set_style_text_color(window_label_, lv_color_hex(p.muted), 0);
    lv_label_set_text(window_label_, "");
    lv_obj_set_clickable(window_label_, false);
    lv_obj_set_hidden(window_label_, true);
    message_label_ = lv_label_create(meta);
    lv_obj_set_width(message_label_, 440);
    lv_label_set_long_mode(message_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(message_label_, body_font(), 0);
    lv_obj_set_style_text_color(message_label_, lv_color_hex(p.accent), 0);
    lv_label_set_text(message_label_, "Loading music...");
    lv_obj_set_clickable(message_label_, false);

    lv_obj_t *volume_row = lv_obj_create(aux);
    lv_obj_remove_style_all(volume_row);
    lv_obj_set_size(volume_row, 220, 56);
    lv_obj_set_flex_flow(volume_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(volume_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(volume_row, false);
    lv_obj_set_clickable(volume_row, false);
    lv_obj_t *down = media_icon_button(volume_row, 52, &icon_36, TABLER_VOLUME_2,
                                       lv_color_hex(p.muted));
    lv_obj_add_event_fn(down, LV_EVENT_CLICKED, [this](lv_event_t *) {
        send_control("volumedown");
    });
    volume_label_ = lv_label_create(volume_row);
    lv_obj_set_width(volume_label_, 104);
    lv_obj_set_style_text_align(volume_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(volume_label_, body_font(), 0);
    lv_obj_set_style_text_color(volume_label_, lv_color_hex(p.muted), 0);
    lv_label_set_text(volume_label_, "60");
    lv_obj_set_clickable(volume_label_, false);
    lv_obj_t *up = media_icon_button(volume_row, 52, &icon_36, TABLER_VOLUME,
                                     lv_color_hex(p.muted));
    lv_obj_add_event_fn(up, LV_EVENT_CLICKED, [this](lv_event_t *) {
        send_control("volumeup");
    });
}

void MusicScreen::onEnter() {
    theme_ = settings_shelf_dark() ? "dark" : "light";
    saved_volume_ = audio_output_volume();
    if (!state_timer_) {
        state_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<MusicScreen *>(lv_timer_get_user_data(timer));
            self->schedule_state();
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
    schedule_state();
}

void MusicScreen::onExit() {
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
    stop_audio();
    audio_output_apply_volume(saved_volume_);
}

void MusicScreen::schedule_state() {
    if (state_fetching_.load()) return;
    state_fetching_.store(true);
    auto self = std::static_pointer_cast<MusicScreen>(shared_from_this());
    auto *context = new StateTaskContext{ self, generation_.load(), theme_ };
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
    auto *context = static_cast<StateTaskContext *>(arg);
    const std::weak_ptr<MusicScreen> weak = context->weak;
    const uint32_t gen = context->generation;
    const std::string theme = context->theme;
    delete context;
    const std::string path = "/music/state?mode=listening&theme=" + theme;
    std::string body;
    const bool ok = station::http_call("GET", path.c_str(), nullptr, &body);
    lv_lock();
    lv_async_call([weak, gen, ok, body] {
        if (auto self = weak.lock(); self && self->generation_.load() == gen) {
            self->state_fetching_.store(false);
            self->finish_state(ok, body);
        }
    });
    lv_unlock();
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void MusicScreen::finish_state(bool ok, const std::string &body) {
    if (!ok) {
        set_status("Station unavailable");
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
        set_status(state.message.empty() ? "Music unavailable" : state.message.c_str());
        return;
    }
    apply_state(state);
}

void MusicScreen::apply_state(const State &state) {
    state_ = state;
    have_state_ = true;
    state_at_us_ = esp_timer_get_time();

    if (source_label_) {
        const std::string label = state.source_label.empty() ? "Music" : state.source_label;
        lv_label_set_text(source_label_, label.c_str());
    }
    if (title_label_) lv_label_set_text(title_label_, state.title.c_str());
    if (artist_label_) lv_label_set_text(artist_label_, state.artist.c_str());
    if (header_label_) {
        lv_label_set_text(header_label_, "Playlist");
    }
    const std::string message = state.message;
    if (message_label_) {
        lv_label_set_text(message_label_, message.c_str());
        lv_obj_set_hidden(message_label_, message.empty());
    }
    if (window_label_) {
        std::string window_text;
        if (message.empty() && !state.window_playlist.empty() && state.source == "schedule") {
            window_text = state.window_playlist;
            if (state.window_track_count > 0) {
                window_text += " · " + std::to_string(state.window_track_count) + " tracks";
            }
        }
        lv_label_set_text(window_label_, window_text.c_str());
        lv_obj_set_hidden(window_label_, window_text.empty());
    }

    update_play_icon();
    update_volume_label();
    audio_output_apply_volume(state.volume);

    const bool paused = state.state == "paused" && !state.cover_paused_key.empty();
    const std::string desired = paused ? state.cover_paused_key : state.cover_key;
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

    if (state.source == "listening" && state.should_play) {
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
        lv_obj_set_style_bg_color(card, lv_color_hex(p.bg), 0);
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
        lv_obj_set_style_bg_color(icon_box, lv_color_hex(p.card), 0);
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
        lv_obj_set_style_text_font(icon, &icon_28, 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(p.muted), 0);
        lv_label_set_text(icon, TABLER_MUSIC);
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
        lv_obj_set_width(title, text_width);
        lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(title, body_font(), 0);
        lv_obj_set_style_text_color(title, lv_color_hex(p.text), 0);
        lv_label_set_text(title, track.title.c_str());
        lv_obj_set_clickable(title, false);
        lv_obj_t *artist = lv_label_create(text_col);
        lv_obj_set_width(artist, text_width);
        lv_label_set_long_mode(artist, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(artist, body_font(), 0);
        lv_obj_set_style_text_color(artist, lv_color_hex(p.muted), 0);
        lv_label_set_text(artist, track.artist.c_str());
        lv_obj_set_clickable(artist, false);
        lv_obj_add_event_fn(card, LV_EVENT_CLICKED, [this, i](lv_event_t *) {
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
            cards_[i], lv_color_hex(active ? p.accent : p.border), 0);
        if (i < card_icons_.size()) {
            lv_obj_set_style_text_color(
                card_icons_[i], lv_color_hex(active ? p.accent : p.muted), 0);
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
}

void MusicScreen::start_audio(const State &state) {
    audio_stop_.store(false);
    const uint32_t gen = audio_generation_.fetch_add(1) + 1;
    audio_track_id_ = state.track_id;
    audio_active_.store(true);
    auto self = std::static_pointer_cast<MusicScreen>(shared_from_this());
    auto *context = new AudioTaskContext{
        self, gen, state.track_id, state.position, state.volume,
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
    auto *context = static_cast<AudioTaskContext *>(arg);
    const std::weak_ptr<MusicScreen> weak = context->weak;
    const uint32_t gen = context->generation;
    const double offset = context->offset;
    const int volume = context->volume;
    delete context;
    auto still_running = [weak, gen]() {
        auto self = weak.lock();
        return self && self->audio_generation_.load() == gen &&
               !self->audio_stop_.load();
    };
    bool opened = false;
    if (still_running()) {
        const esp_err_t err = audio_output_open(48000, 16, 2, AudioContent::Music);
        if (err == ESP_OK) {
            opened = true;
            audio_output_apply_volume(volume);
            char path[96];
            std::snprintf(path, sizeof(path), "/music/audio?offset=%.2f", offset);
            uint8_t pending[4] = {};
            std::size_t pending_len = 0;
            station::http_stream_binary(
                path,
                [still_running, &pending, &pending_len](uint8_t *data, std::size_t len) {
                    if (!still_running()) return false;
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
                        if (audio_output_write(data + i, aligned) != ESP_OK) return false;
                        i += aligned;
                    }
                    while (i < len && pending_len < 4) pending[pending_len++] = data[i++];
                    return true;
                },
                30);
            audio_output_close();
            opened = false;
        }
    }
    if (opened) audio_output_close();
    if (auto self = weak.lock()) self->audio_active_.store(false);
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void MusicScreen::send_control(const char *control, int index) {
    auto self = std::static_pointer_cast<MusicScreen>(shared_from_this());
    auto *context = new ControlTaskContext{
        self, control ? control : "", "listening", theme_, index,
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
    auto *context = static_cast<ControlTaskContext *>(arg);
    const std::weak_ptr<MusicScreen> weak = context->weak;
    const std::string control = context->control;
    const std::string mode = context->mode;
    const std::string theme = context->theme;
    const int index = context->index;
    delete context;
    std::string body = "{\"control\":\"" + control + "\",\"mode\":\"" + mode +
                       "\",\"theme\":\"" + theme + "\"";
    if (index >= 0) body += ",\"index\":" + std::to_string(index);
    body += "}";
    std::string response;
    station::http_call("POST", "/music/control", body.c_str(), &response);
    lv_lock();
    lv_async_call([weak] {
        if (auto self = weak.lock(); self && self->state_timer_) self->schedule_state();
    });
    lv_unlock();
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void MusicScreen::update_progress() {
    if (!progress_block_) return;
    const bool show = have_state_ &&
                      (state_.source == "listening" || state_.source == "roon") &&
                      state_.duration > 0.0;
    lv_obj_set_hidden(progress_block_, !show);
    if (!show) return;
    const bool playing = state_.state == "playing" || state_.should_play;
    double position = state_.position;
    if (playing && state_at_us_ > 0) {
        position += (esp_timer_get_time() - state_at_us_) / 1000000.0;
    }
    position = std::max(0.0, std::min(state_.duration, position));
    const int width = static_cast<int>(
        (double)kRightContent * position / state_.duration);
    lv_obj_set_width(progress_fill_, width);
    char current[16];
    char duration[16];
    media_format_time(current, sizeof(current), static_cast<int64_t>(position));
    media_format_time(duration, sizeof(duration), static_cast<int64_t>(state_.duration));
    lv_label_set_text(time_current_, current);
    lv_label_set_text(time_duration_, duration);
}

void MusicScreen::update_play_icon() {
    if (!play_icon_) return;
    const bool playing = have_state_ && (state_.should_play || state_.state == "playing");
    lv_label_set_text(play_icon_, playing ? TABLER_PLAYER_PAUSE : TABLER_PLAYER_PLAY);
}

void MusicScreen::update_volume_label() {
    if (!volume_label_) return;
    char text[16];
    std::snprintf(text, sizeof(text), "%d", state_.volume);
    lv_label_set_text(volume_label_, text);
}

void MusicScreen::set_status(const char *text) {
    if (!message_label_) return;
    lv_label_set_text(message_label_, text ? text : "");
    lv_obj_set_hidden(message_label_, !text || !*text);
    if (window_label_) lv_obj_set_hidden(window_label_, true);
}
