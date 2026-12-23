/* SPDX-License-Identifier: MIT */
#include "hygge_shelf_screen.hpp"

#include "backlog_screen.hpp"

#include "avatar_chooser_screen.hpp"
#include "benben_clock_screen.hpp"
#include "home_screen.hpp"
#include "hygge_quote_screen.hpp"
#include "live_stream_screen.hpp"
#include "music_screen.hpp"
#include "planner_screen.hpp"
#include "quote_cache.hpp"
#include "resources.h"
#include "screen_manager.hpp"
#include "settings.hpp"
#include "station_client.hpp"
#include "ui_font.hpp"
#include "voice/voice_engine.hpp"
#include "wifi_manager.hpp"
#include "esp_log.h"
#include "heap_info.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

constexpr const char *kTAG = "shelf";

static constexpr uint16_t kVideoPosterWidth = 160;
static constexpr uint16_t kVideoPosterHeight = 90;
static constexpr uint16_t kStoryPosterWidth = 220;
static constexpr uint16_t kStoryPosterHeight = 330;
static constexpr uint32_t kAmber = 0xF59E0B;
static constexpr uint32_t kStone200 = 0xE7E5E4;
static constexpr uint32_t kStone300 = 0xD6D3D1;
static constexpr uint32_t kStone600 = 0x57534E;
static constexpr uint32_t kStone900 = 0x1C1917;
static constexpr uint32_t kErrorBubble = 0x44403C;
static constexpr uint32_t kErrorBubbleTimeoutMs = 7000;
static constexpr uint32_t kErrorBubbleFadeMs = 350;
static constexpr uint32_t kHealthPollMs = 2000;
// A health probe normally finishes inside its 2 s timeout; if a probe never
// reports back (task creation or async-queue hiccup), re-arm after this so
// the shelf cannot stop polling for good.
static constexpr uint32_t kHealthStaleMs = 8000;
static constexpr uint32_t kVoiceBlinkMs = 600;
static constexpr uint32_t kVoiceMissMs = 3000;
static constexpr lv_opa_t kVoiceBlinkDim = LV_OPA_40;
static constexpr int kHealthTimeoutS = 2;
static constexpr uint32_t kSky = 0x38BDF8;

namespace {
struct ZonePopoverContext {
    std::weak_ptr<HyggeShelfScreen> weak;
};
}  // namespace

static std::string station_unavailable_message() {
    return "Station unavailable at " + std::string(station::host()) + ":" +
           std::to_string(station::port());
}

static const lv_font_t *body_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_BODY);
    return font ? font : &lv_font_montserrat_24;
}

static lv_obj_t *card_button(lv_obj_t *parent, uint32_t bg, int32_t radius) {
    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_style_bg_color(button, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(button, radius, 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_scrollable(button, false);
    return button;
}

static lv_obj_t *plain_container(lv_obj_t *parent) {
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_scrollable(obj, false);
    return obj;
}

static std::string json_string(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return {};
    std::size_t pos = at + needle.size();
    while (pos < object.size() && object[pos] == ' ') pos++;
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

static int json_int(const std::string &object, const char *key, int fallback) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return fallback;
    return std::atoi(object.c_str() + at + needle.size());
}

static bool json_bool(const std::string &object, const char *key, bool fallback) {
    const std::string needle = std::string("\"") + key + "\":";
    std::size_t at = object.find(needle);
    if (at == std::string::npos) return fallback;
    at += needle.size();
    while (at < object.size() && (object[at] == ' ' || object[at] == '\t' ||
                                  object[at] == '\n' || object[at] == '\r')) {
        at++;
    }
    if (object.compare(at, 4, "true") == 0) return true;
    if (object.compare(at, 5, "false") == 0) return false;
    return fallback;
}

static std::string json_escape(const std::string &value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char c : value) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

static std::string play_error(const std::string &response) {
    const std::string error = json_string(response, "error");
    if (error.empty()) return station_unavailable_message();
    std::string lowered = error;
    for (char &c : lowered) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lowered.find("sign in") != std::string::npos ||
        lowered.find("not a bot") != std::string::npos) {
        return "Video needs YouTube sign-in on the host";
    }
    if (lowered.find("already active") != std::string::npos) return "another item is playing";
    if (lowered.find("format") != std::string::npos) return "No playable format for this video";
    if (lowered.find("off-shelf") != std::string::npos) return "Not on the approved Hygge shelf";
    if (lowered.find("local video file") != std::string::npos) return "Local video file missing";
    if (error.size() > 64) return error.substr(0, 61) + "...";
    return error;
}

static std::vector<std::string> json_objects(const std::string &body, const char *section) {
    std::vector<std::string> objects;
    const std::string needle = std::string("\"") + section + "\":";
    const std::size_t at = body.find(needle);
    if (at == std::string::npos) return objects;
    std::size_t pos = body.find('[', at);
    if (pos == std::string::npos) return objects;
    bool in_string = false;
    bool escaped = false;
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
        if (c == '"') {
            in_string = true;
        } else if (c == '{') {
            if (depth++ == 0) start = pos;
        } else if (c == '}') {
            if (--depth == 0 && start != std::string::npos) {
                objects.push_back(body.substr(start, pos - start + 1));
                start = std::string::npos;
            }
        } else if (c == ']' && depth == 0) {
            break;
        }
    }
    return objects;
}

const HyggeShelfScreen::Palette &HyggeShelfScreen::palette() const {
    static const Palette light_hygge = {
        kStone300, 0xFFFFFF, kStone900, kStone600, kAmber, kStone900, kStone200,
    };
    static const Palette dark_hygge = {
        0x1B1815, 0x2A241E, 0xF4EDE2, 0xBFB2A2, kAmber, 0x1E1B16, kStone200,
    };
    static const Palette light_benben = {
        kStone300, 0xFFFFFF, kStone900, kStone600, kSky, kStone900, kStone200,
    };
    static const Palette dark_benben = {
        0x1B1815, 0x2A241E, 0xF4EDE2, 0xBFB2A2, kSky, 0x1E1B16, kStone200,
    };
    const bool benben = member_ == "benben";
    if (dark_) return benben ? dark_benben : dark_hygge;
    return benben ? light_benben : light_hygge;
}

int HyggeShelfScreen::page_size() const {
    if (in_collection()) return 10;
    return tab_ == 2 ? 5 : 10;
}

const std::vector<HyggeShelfScreen::Item> &HyggeShelfScreen::current_items() const {
    if (in_collection()) return collections_.back().items;
    if (tab_ == 1) return local_;
    if (tab_ == 2) return stories_;
    return videos_;
}

std::vector<HyggeShelfScreen::Item> &HyggeShelfScreen::current_items() {
    if (in_collection()) return collections_.back().items;
    if (tab_ == 1) return local_;
    if (tab_ == 2) return stories_;
    return videos_;
}

int &HyggeShelfScreen::current_page() {
    return in_collection() ? collections_.back().page : pages_[tab_];
}

int HyggeShelfScreen::page_count() const {
    const int size = page_size();
    const int count = static_cast<int>(current_items().size());
    return count > 0 ? (count + size - 1) / size : 1;
}

void HyggeShelfScreen::build() {
    dark_ = settings_shelf_dark();
    member_ = settings_shelf_benben() ? "benben" : "hygge";
    requested_member_ = member_;
    const Palette &p = palette();
    lv_obj_set_style_bg_color(root_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(root_, 18, 0);
    lv_obj_set_flex_flow(root_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(root_, 32, 0);
    lv_obj_set_scrollable(root_, false);

    toolbar_ = plain_container(root_);
    lv_obj_set_size(toolbar_, LV_PCT(100), 56);

    // Centered layer spans the whole toolbar independently of the tab and
    // action groups, so paging arrows and status sit on the screen's centre.
    lv_obj_t *center_slot = plain_container(toolbar_);
    lv_obj_set_size(center_slot, LV_PCT(100), 56);
    lv_obj_align(center_slot, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_clickable(center_slot, false);
    lv_obj_set_flex_flow(center_slot, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(center_slot, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    status_label_ = lv_label_create(center_slot);
    lv_obj_set_width(status_label_, LV_PCT(100));
    lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(status_label_, body_font(), 0);
    lv_label_set_long_mode(status_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_center(status_label_);
    lv_obj_set_hidden(status_label_, true);

    page_box_ = plain_container(center_slot);
    lv_obj_set_size(page_box_, LV_SIZE_CONTENT, 56);
    lv_obj_set_flex_flow(page_box_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(page_box_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(page_box_, 4, 0);
    auto make_page_button = [&](const char *icon, int delta, lv_obj_t **icon_out) {
        lv_obj_t *button = card_button(page_box_, p.card, 23);
        lv_obj_set_size(button, 46, 46);
        lv_obj_t *label = lv_label_create(button);
        lv_label_set_text(label, icon);
        // The tabler circle-arrow draws its own ring, so in light mode the
        // icon is one size up: the ring then lands on the card's edge and
        // no white rim shows outside it.
        lv_obj_set_style_text_font(label, dark_ ? &icon_36 : &icon_58, 0);
        lv_obj_center(label);
        lv_obj_add_event_fn(button, LV_EVENT_CLICKED, [this, delta](lv_event_t *) {
            change_page(delta);
        });
        *icon_out = label;
        return button;
    };
    page_prev_ = make_page_button(TABLER_CIRCLE_ARROW_LEFT, -1, &page_prev_icon_);
    page_label_ = lv_label_create(page_box_);
    lv_obj_set_width(page_label_, 74);
    lv_obj_set_style_text_align(page_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(page_label_, body_font(), 0);
    page_next_ = make_page_button(TABLER_CIRCLE_ARROW_RIGHT, 1, &page_next_icon_);

    tabs_ = plain_container(toolbar_);
    lv_obj_set_size(tabs_, LV_SIZE_CONTENT, 56);
    lv_obj_align(tabs_, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_pad_top(tabs_, 0, 0);
    lv_obj_set_style_pad_bottom(tabs_, 0, 0);
    lv_obj_set_flex_flow(tabs_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tabs_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(tabs_, 10, 0);

    auto make_top_button = [&](int index, const char *icon, bool show_count) {
        lv_obj_t *button = card_button(tabs_, p.card, 16);
        lv_obj_set_size(button, show_count ? 106 : 72, 56);
        lv_obj_set_flex_flow(button, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(button, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(button, 7, 0);
        lv_obj_t *icon_label = lv_label_create(button);
        lv_label_set_text(icon_label, icon);
        lv_obj_set_style_text_font(icon_label, &icon_36, 0);
        lv_obj_t *count_label = lv_label_create(button);
        lv_label_set_text(count_label, "0");
        lv_obj_set_style_text_font(count_label, body_font(), 0);
        lv_obj_set_hidden(count_label, !show_count);
        lv_obj_add_event_fn(button, LV_EVENT_CLICKED, [this, index](lv_event_t *) {
            if (index == 0) open_music_menu();
            else if (index == 1) open_video_menu();
            else select_tab(2);
        });
        tab_buttons_[index] = button;
        tab_icons_[index] = icon_label;
        tab_counts_[index] = count_label;
    };
    // Entries: Music (Labs / Roon), Video (YouTube / Infuse), Reading.
    make_top_button(0, TABLER_MUSIC, true);
    make_top_button(1, TABLER_MOVIE, true);
    make_top_button(2, TABLER_BOOK, true);

    playlist_header_ = card_button(toolbar_, p.card, 28);
    lv_obj_set_size(playlist_header_, LV_SIZE_CONTENT, 56);
    lv_obj_align(playlist_header_, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_flex_flow(playlist_header_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(playlist_header_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(playlist_header_, 12, 0);
    lv_obj_set_style_pad_column(playlist_header_, 8, 0);
    lv_obj_set_ext_click_area(playlist_header_, 6);
    lv_obj_add_event_fn(playlist_header_, LV_EVENT_CLICKED, [this](lv_event_t *) {
        close_collection();
    });
    playlist_back_icon_ = lv_label_create(playlist_header_);
    lv_obj_set_clickable(playlist_back_icon_, false);
    lv_label_set_text(playlist_back_icon_, TABLER_CHEVRON_LEFT);
    lv_obj_set_style_text_font(playlist_back_icon_, &icon_36, 0);
    playlist_title_label_ = lv_label_create(playlist_header_);
    lv_obj_set_clickable(playlist_title_label_, false);
    lv_obj_set_width(playlist_title_label_, 330);
    lv_label_set_long_mode(playlist_title_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(playlist_title_label_, body_font(), 0);
    lv_obj_set_hidden(playlist_header_, true);

    lv_obj_t *right_group = plain_container(toolbar_);
    lv_obj_set_size(right_group, LV_SIZE_CONTENT, 56);
    lv_obj_align(right_group, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_pad_top(right_group, 0, 0);
    lv_obj_set_style_pad_bottom(right_group, 0, 0);
    lv_obj_set_flex_flow(right_group, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right_group, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(right_group, 10, 0);

    error_bubble_ = lv_obj_create(right_group);
    lv_obj_remove_style_all(error_bubble_);
    lv_obj_set_size(error_bubble_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(error_bubble_, lv_color_hex(kErrorBubble), 0);
    lv_obj_set_style_bg_opa(error_bubble_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(error_bubble_, 22, 0);
    lv_obj_set_style_pad_hor(error_bubble_, 16, 0);
    lv_obj_set_style_pad_ver(error_bubble_, 9, 0);
    lv_obj_set_scrollable(error_bubble_, false);
    lv_obj_set_clickable(error_bubble_, false);
    error_label_ = lv_label_create(error_bubble_);
    lv_obj_set_size(error_label_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(error_label_, 720, 0);
    lv_label_set_long_mode(error_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(error_label_, body_font(), 0);
    lv_obj_set_style_text_color(error_label_, lv_color_hex(p.error), 0);
    lv_obj_set_hidden(error_bubble_, true);

    avatar_ = card_button(right_group, p.card, 16);
    lv_obj_set_size(avatar_, 56, 56);
    lv_obj_set_style_border_width(avatar_, 0, 0);
    lv_obj_set_style_pad_all(avatar_, 0, 0);
    lv_obj_set_style_bg_color(avatar_, lv_color_hex(p.card), 0);
    lv_obj_set_style_bg_opa(avatar_, LV_OPA_COVER, 0);
    avatar_image_ = lv_image_create(avatar_);
    lv_obj_set_size(avatar_image_, 56, 56);
    lv_obj_set_clickable(avatar_image_, false);
    lv_obj_center(avatar_image_);
    // A ring around the avatar marks a wake word that matched no command.
    // It is a separate object because the avatar image covers the button's
    // own border.
    voice_miss_ring_ = lv_obj_create(avatar_);
    lv_obj_remove_style_all(voice_miss_ring_);
    lv_obj_set_size(voice_miss_ring_, 64, 64);
    lv_obj_set_style_radius(voice_miss_ring_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(voice_miss_ring_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(voice_miss_ring_, 3, 0);
    lv_obj_set_style_border_color(voice_miss_ring_, lv_color_hex(kAmber), 0);
    lv_obj_set_style_border_opa(voice_miss_ring_, LV_OPA_COVER, 0);
    lv_obj_set_clickable(voice_miss_ring_, false);
    lv_obj_center(voice_miss_ring_);
    lv_obj_add_flag(voice_miss_ring_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_fn(avatar_, LV_EVENT_CLICKED, [this](lv_event_t *) {
        open_persona_menu();
    });

    list_ = plain_container(root_);
    lv_obj_set_width(list_, LV_PCT(100));
    lv_obj_set_flex_grow(list_, 1);
    lv_obj_set_flex_flow(list_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(list_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(list_, 14, 0);

    loader_ = watching_loader_create(root_, p.bg, p.text, p.muted);
    watching_loader_set_accent(loader_, p.accent);
    lv_obj_set_floating(loader_.root, true);
    lv_obj_align(loader_.root, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_hidden(loader_.root, true);
    watching_loader_set_active(loader_, false);
    apply_theme();
}

void HyggeShelfScreen::apply_theme() {
    const Palette &p = palette();
    lv_obj_set_style_bg_color(root_, lv_color_hex(p.bg), 0);
    if (toolbar_) lv_obj_set_style_bg_opa(toolbar_, LV_OPA_TRANSP, 0);
    if (list_) {
        lv_obj_set_style_bg_color(list_, lv_color_hex(p.bg), 0);
        lv_obj_set_style_bg_opa(list_, LV_OPA_COVER, 0);
    }
    if (avatar_) {
        lv_obj_set_style_bg_color(avatar_, lv_color_hex(p.card), 0);
        lv_obj_set_style_bg_opa(avatar_, LV_OPA_COVER, 0);
    }
    if (avatar_image_) {
        const bool benben = member_ == "benben";
        if (benben) {
            lv_image_set_src(avatar_image_,
                             dark_ ? &benben_avatar_dark : &benben_avatar_light);
        } else {
            lv_image_set_src(avatar_image_,
                             dark_ ? &haji_avatar_dark : &haji_avatar_light);
        }
    }
    if (page_prev_) lv_obj_set_style_bg_color(page_prev_, lv_color_hex(p.card), 0);
    if (page_next_) lv_obj_set_style_bg_color(page_next_, lv_color_hex(p.card), 0);
    if (page_prev_icon_) {
        lv_obj_set_style_text_font(page_prev_icon_, dark_ ? &icon_36 : &icon_58, 0);
    }
    if (page_next_icon_) {
        lv_obj_set_style_text_font(page_next_icon_, dark_ ? &icon_36 : &icon_58, 0);
    }
    if (page_label_) lv_obj_set_style_text_color(page_label_, lv_color_hex(p.text), 0);
    if (playlist_header_) {
        lv_obj_set_style_bg_color(playlist_header_, lv_color_hex(p.card), 0);
        lv_obj_set_style_bg_opa(playlist_header_, LV_OPA_COVER, 0);
    }
    if (playlist_back_icon_) {
        lv_obj_set_style_text_color(playlist_back_icon_, lv_color_hex(p.text), 0);
    }
    if (playlist_title_label_) {
        lv_obj_set_style_text_color(playlist_title_label_, lv_color_hex(p.text), 0);
    }
    if (loader_.root) {
        watching_loader_apply_theme(loader_, p.bg, p.text, p.muted);
        watching_loader_set_accent(loader_, p.accent);
    }
    if (status_label_) {
        lv_obj_set_style_text_color(status_label_, lv_color_hex(p.muted), 0);
    }
    if (error_bubble_) lv_obj_set_style_bg_color(error_bubble_, lv_color_hex(kErrorBubble), 0);
    if (error_label_) lv_obj_set_style_text_color(error_label_, lv_color_hex(p.error), 0);
}

void HyggeShelfScreen::toggle_theme() {
    dark_ = !dark_;
    settings_set_shelf_dark(dark_);
    settings_commit();
    apply_theme();
    rebuild_list();
    schedule_quote_prefetch();
}

void HyggeShelfScreen::onEnter() {
    if (!loaded_ && !loading_) start_loading();
    if (!health_timer_) {
        health_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<HyggeShelfScreen *>(lv_timer_get_user_data(timer));
            self->schedule_health_check();
        }, kHealthPollMs, this);
        schedule_health_check();
    }
    if (!voice_timer_) {
        voice_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<HyggeShelfScreen *>(lv_timer_get_user_data(timer));
            self->update_voice_blink();
        }, kVoiceBlinkMs, this);
    }
    rebuild_list();
    schedule_quote_prefetch();
}

void HyggeShelfScreen::update_voice_blink() {
    if (!avatar_image_) return;
    const VoiceEngineStatus status = voice_engine_status();
    if (status.miss_count != voice_miss_count_) {
        voice_miss_count_ = status.miss_count;
        start_voice_miss();
    }
    const bool listening = std::strcmp(status.state, "listen") == 0;
    if (listening != voice_listening_) {
        voice_listening_ = listening;
        voice_blink_on_ = false;
        lv_obj_set_style_image_opa(avatar_image_, LV_OPA_COVER, 0);
    }
    if (listening) {
        voice_blink_on_ = !voice_blink_on_;
        lv_obj_set_style_image_opa(avatar_image_,
                                   voice_blink_on_ ? LV_OPA_COVER : kVoiceBlinkDim, 0);
    }
    if (!voice_miss_active_) return;
    const uint32_t now = lv_tick_get();
    if (now >= voice_miss_until_ms_) {
        voice_miss_active_ = false;
        voice_miss_blink_on_ = false;
        if (voice_miss_ring_) lv_obj_add_flag(voice_miss_ring_, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    voice_miss_blink_on_ = !voice_miss_blink_on_;
    if (voice_miss_ring_) {
        lv_obj_set_style_border_opa(voice_miss_ring_,
                                     voice_miss_blink_on_ ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

void HyggeShelfScreen::start_voice_miss() {
    if (!avatar_) return;
    // A wake word that produced no command: mark the avatar with the member
    // accent (Hygge amber, Benben sky blue) for three seconds.
    const Palette &p = palette();
    voice_miss_active_ = true;
    voice_miss_blink_on_ = true;
    voice_miss_until_ms_ = lv_tick_get() + kVoiceMissMs;
    if (voice_miss_ring_) {
        lv_obj_set_style_border_color(voice_miss_ring_, lv_color_hex(p.accent), 0);
        lv_obj_set_style_border_opa(voice_miss_ring_, LV_OPA_COVER, 0);
        lv_obj_clear_flag(voice_miss_ring_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(voice_miss_ring_);
    }
}

void HyggeShelfScreen::onAppear() {
    if (!loaded_ && !loading_) {
        start_loading();
    } else if (loaded_) {
        status_.clear();
    }
    rebuild_list();
    if (health_timer_) schedule_health_check();
}

void HyggeShelfScreen::open_settings() {
    screen_manager.push(std::make_shared<HomeScreen>(true));
}

void HyggeShelfScreen::onExit() {
    if (health_timer_) {
        lv_timer_delete(health_timer_);
        health_timer_ = nullptr;
    }
    if (voice_timer_) {
        lv_timer_delete(voice_timer_);
        voice_timer_ = nullptr;
    }
    voice_listening_ = false;
    voice_blink_on_ = false;
    if (avatar_image_) lv_obj_set_style_image_opa(avatar_image_, LV_OPA_COVER, 0);
    if (retry_timer_) {
        lv_timer_delete(retry_timer_);
        retry_timer_ = nullptr;
    }
    if (reveal_timer_) {
        lv_timer_delete(reveal_timer_);
        reveal_timer_ = nullptr;
    }
    if (error_hide_timer_) {
        lv_timer_delete(error_hide_timer_);
        error_hide_timer_ = nullptr;
    }
    if (error_bubble_) lv_anim_delete(error_bubble_, nullptr);
}

bool HyggeShelfScreen::http_call(const char *method, const char *path, const char *body,
                                 std::string *response, int timeout_s,
                                 station::CallStatus *status) {
    if (status) *status = station::CallStatus::Unreachable;
#ifdef ESP_PLATFORM
    // Same guard as station::http_call: socket() before the Wi-Fi manager's
    // bring_up() creates the tcpip thread aborts with "Invalid mbox".
    if (wifi::manager().status().state == wifi::State::Off) return false;
#endif
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return false;
    timeval timeout = { timeout_s > 0 ? timeout_s : 4, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (!station::connect_with_timeout(fd, station::host(), station::port(), timeout_s,
                                       status)) {
        close(fd);
        return false;
    }
    const std::string payload = body ? body : "";
    std::string request = std::string(method) + " " + path + " HTTP/1.0\r\nHost: " +
                          station::host() + "\r\nConnection: close\r\n";
    if (body) {
        request += "Content-Type: application/json\r\nContent-Length: " +
                   std::to_string(payload.size()) + "\r\n";
    }
    request += "\r\n" + payload;
    std::size_t sent = 0;
    while (sent < request.size()) {
        const ssize_t n = send(fd, request.data() + sent, request.size() - sent, 0);
        if (n <= 0) {
            close(fd);
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    std::string raw;
    char buffer[2048];
    while (raw.size() < 300 * 1024) {
        const ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) break;
        raw.append(buffer, static_cast<std::size_t>(n));
    }
    close(fd);
    const std::size_t split = raw.find("\r\n\r\n");
    if (split == std::string::npos) {
        if (status) *status = station::CallStatus::HttpError;
        return false;
    }
    const std::string headers = raw.substr(0, split);
    *response = raw.substr(split + 4);
    const bool ok = headers.find(" 200 ") != std::string::npos ||
                    headers.find(" 202 ") != std::string::npos;
    if (!ok && status) *status = station::CallStatus::HttpError;
    return ok;
}

void HyggeShelfScreen::attach_poster(Item &item, uint16_t width, uint16_t height) {
    std::string response;
    const std::string path = "/poster?id=" + item.id + "&w=" + std::to_string(width) +
                             "&h=" + std::to_string(height);
    if (!http_call("GET", path.c_str(), nullptr, &response)) return;
    const std::size_t expected = static_cast<std::size_t>(width) * height * 2;
    if (response.size() != expected) return;
    auto poster = std::make_shared<Poster>();
    poster->width = width;
    poster->height = height;
    poster->pixels.resize(expected);
    std::memcpy(poster->pixels.data(), response.data(), expected);
    poster->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    poster->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    poster->dsc.header.w = width;
    poster->dsc.header.h = height;
    poster->dsc.header.stride = width * 2;
    poster->dsc.data = poster->pixels.data();
    poster->dsc.data_size = expected;
    item.poster = std::move(poster);
}

int HyggeShelfScreen::fetch_music_queue_count(const std::string &member,
                                              const char *mode) {
    std::string music_body;
    const std::string music_path =
        "/music/state?mode=" + std::string(mode) + "&theme=dark&member=" + member;
    if (!http_call("GET", music_path.c_str(), nullptr, &music_body, 6)) return -1;
    if (!json_bool(music_body, "ok", false)) return -1;
    const std::string source = json_string(music_body, "source");
    if (std::strcmp(mode, "roon") == 0) {
        if (source != "roon") return 0;
    } else if (source == "roon") {
        return 0;
    }
    return static_cast<int>(json_objects(music_body, "queue").size());
}

std::shared_ptr<HyggeShelfScreen::LoadedShelf> HyggeShelfScreen::fetch_shelf(
    const std::string &member) {
    auto shelf = std::make_shared<LoadedShelf>();
    shelf->member = member;
    std::string body;
    const std::string path = "/manifest?member=" + member;
    if (!http_call("GET", path.c_str(), nullptr, &body)) {
        shelf->status = "Starting...";
        return shelf;
    }
    const int labs = fetch_music_queue_count(member, "listening");
    const int roon = fetch_music_queue_count(member, "roon");
    shelf->labs_count = labs > 0 ? labs : 0;
    shelf->roon_count = roon > 0 ? roon : 0;
    for (const std::string &row : json_objects(body, "videos")) {
        Item item;
        item.id = json_string(row, "id");
        item.title = json_string(row, "title");
        item.kind = json_string(row, "kind");
        if (item.kind.empty()) item.kind = "video";
        item.item_count = json_int(row, "item_count", 0);
        item.collection = item.kind == "playlist" || item.kind == "series" ||
                          item.kind == "season";
        const std::string author = json_string(row, "author");
        item.subtitle = author;
        if (item.title.empty()) item.title = "Untitled";
        if (item.collection) {
            if (item.subtitle.empty()) item.subtitle = "YouTube";
            if (item.kind == "playlist") item.subtitle += " · Playlist";
            else if (item.kind == "series") item.subtitle += " · Series";
        } else if (item.subtitle.empty()) {
            item.subtitle = "Hygge";
        }
        if (!item.id.empty()) shelf->videos.push_back(std::move(item));
    }
    for (const std::string &row : json_objects(body, "local")) {
        Item item;
        item.id = json_string(row, "id");
        item.title = json_string(row, "title");
        item.kind = json_string(row, "kind");
        if (item.kind.empty()) item.kind = "movie";
        item.item_count = json_int(row, "item_count", 0);
        item.season_count = json_int(row, "season_count", 0);
        item.collection = item.kind == "series" || item.kind == "season" ||
                          item.kind == "playlist";
        const std::string author = json_string(row, "author");
        if (item.kind == "series") {
            if (item.season_count > 0 || item.item_count > 0) {
                item.subtitle = std::to_string(item.season_count) +
                                (item.season_count == 1 ? " season" : " seasons") + " · " +
                                std::to_string(item.item_count) +
                                (item.item_count == 1 ? " episode" : " episodes");
            } else {
                item.subtitle = author.empty() ? "Infuse" : author;
            }
        } else if (item.kind == "season") {
            item.subtitle = item.item_count > 0
                                ? std::to_string(item.item_count) + " episodes"
                                : (author.empty() ? "Season" : author);
        } else if (item.kind == "episode") {
            item.subtitle = author.empty() ? "Episode" : author;
        } else {
            item.subtitle = author.empty() ? "Infuse" : author;
        }
        if (item.title.empty()) item.title = "Untitled";
        if (!item.id.empty()) shelf->local.push_back(std::move(item));
    }
    for (const std::string &row : json_objects(body, "stories")) {
        Item item;
        item.id = json_string(row, "id");
        item.title = json_string(row, "title");
        item.kind = "audio_story";
        if (item.title.empty()) item.title = "Untitled";
        const int pages = json_int(row, "page_count", 0);
        item.subtitle = std::to_string(pages) + " pages";
        item.story = true;
        if (!item.id.empty()) shelf->stories.push_back(std::move(item));
    }
    if (shelf->videos.empty() && shelf->local.empty() && shelf->stories.empty()) {
        shelf->status = "Shelf is empty";
        return shelf;
    }
    for (Item &item : shelf->videos) attach_poster(item, kVideoPosterWidth, kVideoPosterHeight);
    for (Item &item : shelf->local) attach_poster(item, kVideoPosterWidth, kVideoPosterHeight);
    for (Item &item : shelf->stories) attach_poster(item, kStoryPosterWidth, kStoryPosterHeight);
    shelf->ok = true;
    return shelf;
}

void HyggeShelfScreen::load_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *context = static_cast<LoadTaskContext *>(arg);
        const std::weak_ptr<HyggeShelfScreen> weak = context->weak;
        const std::string member = context->member;
        delete context;
        auto result = fetch_shelf(member);
        lv_lock();
        lv_async_call([weak, result] {
            if (auto self = weak.lock()) self->finish_loading(result);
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

void HyggeShelfScreen::health_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *context = static_cast<HealthTaskContext *>(arg);
        const std::weak_ptr<HyggeShelfScreen> weak = context->weak;
        delete context;
        std::string response;
        station::CallStatus status = station::CallStatus::Ok;
        const bool answered =
            http_call("GET", "/health", nullptr, &response, kHealthTimeoutS, &status);
        const bool healthy =
            answered && (response.find("\"ok\": true") != std::string::npos ||
                         response.find("\"ok\":true") != std::string::npos);
        lv_lock();
        lv_async_call([weak, healthy, status] {
            if (auto self = weak.lock()) self->finish_health_check(healthy, status);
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

void HyggeShelfScreen::schedule_quote_prefetch() {
    const std::string theme = settings_shelf_dark() ? "dark" : "light";
    if (quote_cache_has(0, theme) || quote_prefetching_) return;
    quote_prefetching_ = true;
    auto self = std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    auto *context = new QuotePrefetchContext{ self, theme };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        quote_prefetch_task, "quote_prefetch", 12288, context, 1, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(quote_prefetch_task, "quote_prefetch", 12288, context, 1, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        quote_prefetching_ = false;
    }
}

void HyggeShelfScreen::quote_prefetch_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *context = static_cast<QuotePrefetchContext *>(arg);
        const std::weak_ptr<HyggeShelfScreen> weak = context->weak;
        const std::string theme = context->theme;
        delete context;
        constexpr size_t kQuoteBytes = static_cast<size_t>(1280) * 720 * 2;
        uint8_t *buffer = nullptr;
#ifdef ESP_PLATFORM
        buffer = static_cast<uint8_t *>(
            heap_caps_malloc(kQuoteBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
        buffer = static_cast<uint8_t *>(std::malloc(kQuoteBytes));
#endif
        if (buffer) {
            const std::string path = "/quote?offset=0&theme=" + theme;
            size_t written = 0;
            if (station::http_get_binary(path.c_str(), buffer, kQuoteBytes, &written) &&
                written == kQuoteBytes) {
                QuoteCacheSlot slot;
                std::string body;
                const std::string layout_path = "/quote/layout?offset=0&theme=" + theme;
                if (http_call("GET", layout_path.c_str(), nullptr, &body)) {
                    const std::size_t slot_at = body.find("\"slot\"");
                    if (slot_at != std::string::npos) {
                        const std::string part = body.substr(slot_at);
                        auto value_of = [&part](const char *key, int fallback) -> int {
                            const std::string needle = std::string("\"") + key + "\":";
                            const std::size_t at = part.find(needle);
                            if (at == std::string::npos) return fallback;
                            return std::atoi(part.c_str() + at + needle.size());
                        };
                        const int x = value_of("x", -1);
                        const int y = value_of("y", -1);
                        const int w = value_of("w", 0);
                        const int h = value_of("h", 0);
                        if (x >= 0 && y >= 0 && w > 0 && h > 0) {
                            slot.x = x;
                            slot.y = y;
                            slot.w = w;
                            slot.h = h;
                            slot.valid = true;
                        }
                    }
                }
                quote_cache_save(0, theme, buffer, kQuoteBytes, slot);
            }
#ifdef ESP_PLATFORM
            heap_caps_free(buffer);
#else
            std::free(buffer);
#endif
        }
        lv_lock();
        lv_async_call([weak] {
            if (auto self = weak.lock()) self->quote_prefetching_ = false;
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

void HyggeShelfScreen::schedule_health_check() {
    if (health_checking_) {
        if (lv_tick_elaps(health_check_started_ms_) < kHealthStaleMs) return;
        health_checking_ = false;
    }
    health_checking_ = true;
    health_check_started_ms_ = lv_tick_get();
    auto self = std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    auto *context = new HealthTaskContext{ self };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        health_task, "shelf_health", 12288, context, 1, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(health_task, "shelf_health", 12288, context, 1, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        health_checking_ = false;
    }
}

void HyggeShelfScreen::finish_health_check(bool healthy, station::CallStatus status) {
    health_checking_ = false;
    if (!health_timer_) return;
    if (healthy) {
        if (health_failures_ > 0) {
            ESP_LOGI(kTAG, "health: ok again after %d failed probe(s)", health_failures_);
            health_failures_ = 0;
        }
        schedule_quote_prefetch();
        bool changed = false;
        if (!health_error_.empty()) {
            health_error_.clear();
            changed = true;
        }
        if (status_.rfind("Station unavailable", 0) == 0) {
            status_.clear();
            changed = true;
        }
        if (!loaded_ && !loading_) start_loading();
        if (changed || error_bubble_shown_) rebuild_toolbar();
        return;
    }
    // One missed probe is not proof the station is down: the host can be busy
    // with a video resolve or the Wi-Fi can hiccup for a moment. Two
    // consecutive failures are, and only then does the shelf say so.
    // Without a network there is nothing to say about the station: at boot
    // the Wi-Fi is still associating, and a dropped link is not the station
    // going away. Such a probe is logged, but it does not count against the
    // station and it does not raise the bubble.
    if (wifi::manager().status().state != wifi::State::Connected) {
        ESP_LOGW(kTAG, "health probe failed: %s (no network yet, int_free=%u)",
                 station::call_status_name(status), heap_internal_free());
        return;
    }
    ESP_LOGW(kTAG, "health probe failed: %s (int_free=%u int_largest=%u psram_free=%u)",
             station::call_status_name(status), heap_internal_free(),
             heap_internal_largest(), heap_psram_free());
    if (++health_failures_ < 2) return;
    const std::string message = station_unavailable_message();
    const bool changed = shown_error_ != message || !error_bubble_shown_;
    health_error_ = message;
    if (!loaded_) {
        loading_ = false;
        if (retry_timer_) {
            lv_timer_delete(retry_timer_);
            retry_timer_ = nullptr;
        }
        if (loader_.root) {
            lv_obj_set_hidden(loader_.root, true);
            watching_loader_set_active(loader_, false);
        }
    }
    if (changed || !error_bubble_shown_) rebuild_toolbar();
}

void HyggeShelfScreen::start_loading() {
    if (loading_) return;
    loading_ = true;
    loaded_ = false;
    status_.clear();
    if (reveal_timer_) {
        lv_timer_delete(reveal_timer_);
        reveal_timer_ = nullptr;
    }
    if (loader_.root) {
        lv_obj_set_hidden(loader_.root, false);
        watching_loader_set_caption(loader_, "Starting...");
        if (loader_.active) watching_loader_set_active(loader_, false);
        watching_loader_set_active(loader_, true);
    }
    if (!retry_timer_) {
        retry_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<HyggeShelfScreen *>(lv_timer_get_user_data(timer));
            if (self->loaded_) {
                lv_timer_pause(timer);
                return;
            }
            self->start_loading();
        }, 2500, this);
    }
    auto self = std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    auto *context = new LoadTaskContext{ self, requested_member_ };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        load_task, "shelf_load", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created = xTaskCreate(load_task, "shelf_load", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        loading_ = false;
        status_ = "Could not start the shelf loader";
        if (loader_.root) watching_loader_set_caption(loader_, status_.c_str());
    }
}

void HyggeShelfScreen::finish_loading(std::shared_ptr<LoadedShelf> result) {
    loading_ = false;
    if (!result || !result->ok) {
        status_ = result && !result->status.empty() ? result->status : "Could not load the shelf";
        if (loader_.root) watching_loader_set_caption(loader_, status_.c_str());
        return;
    }
    member_ = result->member.empty() ? member_ : result->member;
    requested_member_ = member_;
    videos_ = std::move(result->videos);
    local_ = std::move(result->local);
    stories_ = std::move(result->stories);
    labs_count_ = result->labs_count;
    roon_count_ = result->roon_count;
    collections_.clear();
    pages_[0] = pages_[1] = pages_[2] = 0;
    if (!videos_.empty()) tab_ = 0;
    else if (!local_.empty()) tab_ = 1;
    else if (!stories_.empty()) tab_ = 2;
    else tab_ = 0;
    status_.clear();
    loaded_ = true;
    if (retry_timer_) {
        lv_timer_delete(retry_timer_);
        retry_timer_ = nullptr;
    }
    if (loader_.root) {
        watching_loader_complete(loader_);
        if (reveal_timer_) lv_timer_delete(reveal_timer_);
        reveal_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<HyggeShelfScreen *>(lv_timer_get_user_data(timer));
            self->reveal_timer_ = nullptr;
            if (self->loader_.root) lv_obj_set_hidden(self->loader_.root, true);
            self->rebuild_list();
            lv_timer_delete(timer);
        }, 300, this);
        return;
    }
    rebuild_list();
}

void HyggeShelfScreen::select_tab(int tab) {
    if (in_collection() || tab < 0 || tab > 2 || tab == tab_) return;
    tab_ = tab;
    rebuild_list();
}

void HyggeShelfScreen::change_page(int delta) {
    const int count = page_count();
    int &page = current_page();
    const int next = page + delta;
    if (next < 0 || next >= count) return;
    page = next;
    rebuild_list();
}

void HyggeShelfScreen::fade_out_error_bubble() {
    if (!error_bubble_ || !error_bubble_shown_) return;
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, error_bubble_);
    lv_anim_set_values(&anim, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_duration(&anim, kErrorBubbleFadeMs);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&anim, [](void *obj, int32_t value) {
        lv_obj_set_style_opa(static_cast<lv_obj_t *>(obj), static_cast<lv_opa_t>(value), 0);
    });
    lv_anim_set_user_data(&anim, this);
    lv_anim_set_completed_cb(&anim, [](lv_anim_t *anim) {
        auto *self = static_cast<HyggeShelfScreen *>(lv_anim_get_user_data(anim));
        if (!self) return;
        auto weak = std::static_pointer_cast<HyggeShelfScreen>(self->shared_from_this());
        lv_async_call([weak] {
            auto screen = weak;
            if (!screen) return;
            screen->error_bubble_shown_ = false;
            screen->shown_error_.clear();
            screen->status_.clear();
            screen->rebuild_toolbar();
        });
    });
    lv_anim_start(&anim);
}

void HyggeShelfScreen::rebuild_toolbar() {
    const Palette &p = palette();
    if (tabs_) lv_obj_set_hidden(tabs_, in_collection());
    if (playlist_header_) {
        lv_obj_set_hidden(playlist_header_, !in_collection());
        if (playlist_title_label_ && in_collection()) {
            lv_label_set_text(playlist_title_label_, collections_.back().title.c_str());
        }
    }
    const int counts[3] = {
        labs_count_ + roon_count_,
        static_cast<int>(videos_.size() + local_.size()),
        static_cast<int>(stories_.size()),
    };
    for (int i = 0; i < 3; i++) {
        const bool active = (i == 1 && tab_ < 2) || (i == 2 && tab_ == 2);
        if (tab_buttons_[i]) {
            lv_obj_set_style_bg_color(tab_buttons_[i],
                                      lv_color_hex(active ? p.accent : p.card), 0);
        }
        if (tab_icons_[i]) {
            lv_obj_set_style_text_color(tab_icons_[i],
                                        lv_color_hex(active ? p.accent_text : p.accent), 0);
        }
        if (tab_counts_[i]) {
            lv_obj_set_hidden(tab_counts_[i], false);
            lv_label_set_text(tab_counts_[i], std::to_string(counts[i]).c_str());
            lv_obj_set_style_text_color(tab_counts_[i],
                                        lv_color_hex(active ? p.accent_text : p.muted), 0);
        }
    }
    const bool health_error = !health_error_.empty();
    const std::string bubble_status = health_error ? health_error_ : status_;
    const bool has_status = !status_.empty() || health_error;
    const bool loading = !health_error && !status_.empty() &&
                         (status_.rfind("Loading", 0) == 0 ||
                          status_.rfind("Starting", 0) == 0);
    const bool has_error = health_error || (has_status && !loading);
    if (status_label_) {
        const std::string center_text = (has_status && !has_error) ? status_ : std::string();
        lv_label_set_text(status_label_, center_text.c_str());
        lv_obj_set_hidden(status_label_, center_text.empty());
        lv_obj_set_style_text_color(status_label_, lv_color_hex(p.muted), 0);
    }
    if (error_label_ && error_bubble_) {
        if (!has_error) {
            if (error_hide_timer_) {
                lv_timer_delete(error_hide_timer_);
                error_hide_timer_ = nullptr;
            }
            if (error_bubble_shown_) lv_anim_delete(error_bubble_, nullptr);
            error_bubble_shown_ = false;
            shown_error_.clear();
            lv_obj_set_style_opa(error_bubble_, LV_OPA_COVER, 0);
            lv_obj_set_hidden(error_bubble_, true);
        } else {
            lv_label_set_text(error_label_, bubble_status.c_str());
            lv_obj_set_style_text_color(error_label_, lv_color_hex(p.error), 0);
            int32_t available = 760;
            if (toolbar_) {
                lv_obj_update_layout(toolbar_);
                lv_area_t bar;
                lv_obj_get_coords(toolbar_, &bar);
                int32_t left_edge = bar.x1;
                lv_obj_t *header = in_collection() ? playlist_header_ : tabs_;
                if (header && !lv_obj_has_flag(header, LV_OBJ_FLAG_HIDDEN)) {
                    lv_area_t left;
                    lv_obj_get_coords(header, &left);
                    left_edge = left.x2;
                }
                const int32_t bubble_right = bar.x2 - 56 - 10;
                available = bubble_right - left_edge - 12;
                if (available < 160) available = 160;
            }
            lv_obj_set_style_max_width(error_bubble_, available, 0);
            lv_obj_set_style_max_width(error_label_, available - 32, 0);
            if (health_error && error_hide_timer_) {
                lv_timer_delete(error_hide_timer_);
                error_hide_timer_ = nullptr;
            }
            if (!error_bubble_shown_ || shown_error_ != bubble_status) {
                if (error_hide_timer_) {
                    lv_timer_delete(error_hide_timer_);
                    error_hide_timer_ = nullptr;
                }
                if (error_bubble_shown_) lv_anim_delete(error_bubble_, nullptr);
                error_bubble_shown_ = true;
                shown_error_ = bubble_status;
                lv_obj_set_style_opa(error_bubble_, LV_OPA_COVER, 0);
                lv_obj_set_hidden(error_bubble_, false);
                if (!health_error) {
                    error_hide_timer_ = lv_timer_create([](lv_timer_t *timer) {
                        auto *self = static_cast<HyggeShelfScreen *>(lv_timer_get_user_data(timer));
                        self->error_hide_timer_ = nullptr;
                        lv_timer_delete(timer);
                        self->fade_out_error_bubble();
                    }, kErrorBubbleTimeoutMs, this);
                }
            } else {
                lv_obj_set_hidden(error_bubble_, false);
            }
        }
    }
    const int count = page_count();
    int &page = current_page();
    if (page >= count) page = count - 1;
    if (page < 0) page = 0;
    if (page_box_) lv_obj_set_hidden(page_box_, has_status || count <= 1);
    if (page_label_) {
        const std::string text = std::to_string(page + 1) + " / " +
                                 std::to_string(count);
        lv_label_set_text(page_label_, text.c_str());
    }
    const bool has_prev = page > 0;
    const bool has_next = page + 1 < count;
    if (page_prev_icon_) {
        lv_obj_set_style_text_color(page_prev_icon_,
                                    lv_color_hex(has_prev ? p.text : p.muted), 0);
        lv_obj_set_style_opa(page_prev_, has_prev ? LV_OPA_COVER : LV_OPA_40, 0);
    }
    if (page_next_icon_) {
        lv_obj_set_style_text_color(page_next_icon_,
                                    lv_color_hex(has_next ? p.text : p.muted), 0);
        lv_obj_set_style_opa(page_next_, has_next ? LV_OPA_COVER : LV_OPA_40, 0);
    }
}

void HyggeShelfScreen::rebuild_list() {
    if (!list_) return;
    apply_theme();
    rebuild_toolbar();
    lv_obj_clean(list_);
    const Palette &p = palette();
    lv_obj_set_flex_flow(list_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(list_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(list_, 14, 0);
    lv_obj_set_style_pad_row(list_, 0, 0);

    const auto &items = current_items();
    if (items.empty()) {
        lv_obj_t *empty = lv_label_create(list_);
        lv_obj_set_width(empty, LV_PCT(100));
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(empty, body_font(), 0);
        lv_obj_set_style_text_color(empty, lv_color_hex(p.muted), 0);
        lv_label_set_text(empty, loaded_ ? "No approved items" : status_.c_str());
        return;
    }

    const int size = page_size();
    const int start = current_page() * size;
    const int end = std::min<int>(start + size, items.size());
    const int32_t line_height = lv_font_get_line_height(body_font());

    if (tab_ == 2 && !in_collection()) {
        for (int i = start; i < end; i++) {
            const Item &item = items[static_cast<std::size_t>(i)];
            lv_obj_t *card = card_button(list_, p.card, 20);
            lv_obj_set_size(card, 240, 462);
            lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                                  LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_all(card, 8, 0);
            lv_obj_set_style_pad_row(card, 8, 0);
            if (item.poster) {
                lv_obj_t *thumb = lv_image_create(card);
                lv_image_set_src(thumb, &item.poster->dsc);
            }
            lv_obj_t *text_col = plain_container(card);
            lv_obj_set_width(text_col, LV_PCT(100));
            lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(text_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                                  LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_row(text_col, 2, 0);
            lv_obj_set_clickable(text_col, false);
            lv_obj_set_event_bubble(text_col, true);
            lv_obj_t *name = lv_label_create(text_col);
            lv_obj_set_size(name, LV_PCT(100), line_height);
            lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
            lv_label_set_text(name, item.title.c_str());
            lv_obj_set_style_text_font(name, body_font(), 0);
            lv_obj_set_style_text_color(name, lv_color_hex(p.text), 0);
            lv_obj_t *sub = lv_label_create(text_col);
            lv_obj_set_size(sub, LV_PCT(100), line_height);
            lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_DOTS);
            lv_label_set_text(sub, item.subtitle.c_str());
            lv_obj_set_style_text_font(sub, body_font(), 0);
            lv_obj_set_style_text_color(sub, lv_color_hex(p.muted), 0);
            lv_obj_add_event_fn(card, LV_EVENT_CLICKED, [this, item](lv_event_t *) {
                play(item);
            });
        }
        return;
    }

    const int remaining = end - start;
    const int left_count = (remaining + 1) / 2;
    for (int column = 0; column < 2; column++) {
        lv_obj_t *col = plain_container(list_);
        lv_obj_set_height(col, LV_PCT(100));
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(col, 8, 0);
        const int col_start = start + (column == 0 ? 0 : left_count);
        const int col_end = column == 0 ? start + left_count : end;
        for (int row_index = 0; row_index < 5; row_index++) {
            const int index = col_start + row_index;
            if (index >= col_end) break;
            const Item &item = items[static_cast<std::size_t>(index)];
            lv_obj_t *row = card_button(col, p.card, 18);
            lv_obj_set_size(row, LV_PCT(100), 112);
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                                  LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_hor(row, 12, 0);
            lv_obj_set_style_pad_ver(row, 8, 0);
            lv_obj_set_style_pad_column(row, 14, 0);
            if (item.poster) {
                lv_obj_t *thumb_wrap = plain_container(row);
                lv_obj_set_size(thumb_wrap, kVideoPosterWidth, kVideoPosterHeight);
                lv_obj_set_clickable(thumb_wrap, false);
                lv_obj_set_event_bubble(thumb_wrap, true);
                lv_obj_t *thumb = lv_image_create(thumb_wrap);
                lv_image_set_src(thumb, &item.poster->dsc);
                lv_obj_center(thumb);
                if (item.collection) {
                    lv_obj_t *badge = lv_obj_create(thumb_wrap);
                    lv_obj_set_size(badge, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
                    lv_obj_align(badge, LV_ALIGN_BOTTOM_RIGHT, -4, -4);
                    lv_obj_set_style_bg_color(badge, lv_color_hex(p.accent), 0);
                    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
                    lv_obj_set_style_border_width(badge, 0, 0);
                    lv_obj_set_style_radius(badge, 10, 0);
                    lv_obj_set_style_pad_hor(badge, 6, 0);
                    lv_obj_set_style_pad_ver(badge, 2, 0);
                    lv_obj_set_style_pad_column(badge, 3, 0);
                    lv_obj_set_scrollable(badge, false);
                    lv_obj_set_clickable(badge, false);
                    lv_obj_set_event_bubble(badge, true);
                    lv_obj_set_flex_flow(badge, LV_FLEX_FLOW_ROW);
                    lv_obj_set_flex_align(badge, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                                          LV_FLEX_ALIGN_CENTER);
                    const bool series_like =
                        item.kind == "series" || item.kind == "season";
                    lv_obj_t *play_icon = lv_label_create(badge);
                    lv_label_set_text(play_icon,
                                      series_like ? TABLER_DEVICE_TV : TABLER_PLAYLIST);
                    lv_obj_set_style_text_font(play_icon, &icon_28, 0);
                    lv_obj_set_style_text_color(play_icon, lv_color_hex(p.accent_text), 0);
                    if (!series_like) {
                        lv_obj_t *count = lv_label_create(badge);
                        lv_label_set_text(count, std::to_string(item.item_count).c_str());
                        lv_obj_set_style_text_font(count, body_font(), 0);
                        lv_obj_set_style_text_color(count, lv_color_hex(p.accent_text), 0);
                    }
                }
            }
            lv_obj_t *text_col = plain_container(row);
            lv_obj_set_height(text_col, LV_PCT(100));
            lv_obj_set_flex_grow(text_col, 1);
            lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(text_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                                  LV_FLEX_ALIGN_CENTER);
            lv_obj_set_style_pad_row(text_col, 4, 0);
            lv_obj_set_clickable(text_col, false);
            lv_obj_set_event_bubble(text_col, true);
            lv_obj_t *name = lv_label_create(text_col);
            lv_obj_set_size(name, LV_PCT(100), line_height);
            lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
            lv_label_set_text(name, item.title.c_str());
            lv_obj_set_style_text_font(name, body_font(), 0);
            lv_obj_set_style_text_color(name, lv_color_hex(p.text), 0);
            lv_obj_t *sub = lv_label_create(text_col);
            lv_obj_set_size(sub, LV_PCT(100), line_height);
            lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_style_text_font(sub, body_font(), 0);
            lv_obj_set_style_text_color(sub, lv_color_hex(p.muted), 0);
            lv_label_set_text(sub, item.subtitle.c_str());
            lv_obj_add_event_fn(row, LV_EVENT_CLICKED, [this, item](lv_event_t *) {
                if (item.collection) open_collection(item);
                else play(item);
            });
        }
    }
}

void HyggeShelfScreen::select_member(const std::string &member) {
    if (member != "benben" && member != "hygge") return;
    if (loading_) return;
    const bool changed = member_ != member;
    member_ = requested_member_ = member;
    settings_set_shelf_benben(member == "benben");
    settings_commit();
    if (!changed) {
        rebuild_list();
        return;
    }
    collections_.clear();
    status_.clear();
    apply_theme();
    start_loading();
}

static lv_obj_t *persona_divider_create(lv_obj_t *parent, bool dashed) {
    lv_obj_t *line = lv_obj_create(parent);
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, LV_PCT(100), 1);
    lv_obj_set_style_margin_ver(line, 8, 0);
    lv_obj_set_style_pad_hor(line, 24, 0);
    lv_obj_set_flex_flow(line, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(
        line,
        dashed ? LV_FLEX_ALIGN_SPACE_BETWEEN : LV_FLEX_ALIGN_START,
        LV_FLEX_ALIGN_CENTER,
        LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(line, false);
    lv_obj_set_clickable(line, false);
    if (!dashed) {
        lv_obj_t *solid = lv_obj_create(line);
        lv_obj_remove_style_all(solid);
        lv_obj_set_height(solid, 1);
        lv_obj_set_flex_grow(solid, 1);
        lv_obj_set_style_bg_color(solid, lv_color_hex(0x808080), 0);
        lv_obj_set_style_bg_opa(solid, LV_OPA_40, 0);
        lv_obj_set_clickable(solid, false);
        return line;
    }
    for (int i = 0; i < 44; i++) {
        lv_obj_t *dash = lv_obj_create(line);
        lv_obj_remove_style_all(dash);
        lv_obj_set_size(dash, 4, 1);
        lv_obj_set_style_bg_color(dash, lv_color_hex(0x808080), 0);
        lv_obj_set_style_bg_opa(dash, LV_OPA_40, 0);
        lv_obj_set_clickable(dash, false);
    }
    return line;
}

void HyggeShelfScreen::open_persona_menu() {
    const Palette &p = palette();
    std::weak_ptr<HyggeShelfScreen> weak = std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    lv_obj_t *pop = lv_popover_open(avatar_);
    lv_obj_set_style_bg_color(pop, lv_color_hex(p.card), 0);
    lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
    lv_obj_t *header = lv_obj_create(pop);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, LV_PCT(100), 72);
    lv_obj_set_style_pad_hor(header, 24, 0);
    lv_obj_set_style_pad_column(header, 12, 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(header, false);
    lv_obj_set_clickable(header, false);
    lv_obj_t *avatar_slot = lv_obj_create(header);
    lv_obj_remove_style_all(avatar_slot);
    lv_obj_set_size(avatar_slot, 48, 48);
    lv_obj_set_scrollable(avatar_slot, false);
    lv_obj_set_clickable(avatar_slot, false);
    const bool benben_member = member_ == "benben";
    const void *avatar_src = benben_member
                                 ? (dark_ ? &benben_avatar_dark : &benben_avatar_light)
                                 : (dark_ ? &haji_avatar_dark : &haji_avatar_light);
    lv_obj_t *avatar_icon = lv_image_create(avatar_slot);
    lv_image_set_src(avatar_icon, avatar_src);
    lv_obj_set_clickable(avatar_icon, false);
    lv_obj_center(avatar_icon);
    lv_obj_t *heading = lv_label_create(header);
    lv_obj_set_clickable(heading, false);
    lv_label_set_text(heading, benben_member ? "Benben" : "Hygge");
    lv_obj_set_style_text_font(heading, body_font(), 0);
    lv_obj_set_style_text_color(heading, lv_color_hex(p.text), 0);
    // Avatar header sits above a solid rule; the Portal→Zone break is dashed.
    persona_divider_create(pop, false);
    auto style_row = [&p](lv_obj_t *row) {
        for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
            lv_obj_set_style_text_color(lv_obj_get_child(row, i), lv_color_hex(p.text), 0);
        }
    };

    lv_obj_t *row = nullptr;
    if (member_ == "benben") {
        row = lv_popover_row_create(pop, TABLER_CLOCK, &icon_36, "Clock",
                                    [weak](lv_event_t *) {
            if (auto self = weak.lock()) self->open_clock();
        });
        style_row(row);
        // The Portal sits under Clock: one screen with the five home tabs
        // (Planner, Schedule, Events, Diary, Video).
        row = lv_popover_row_create(pop, TABLER_LAYOUT_GRID, &icon_36, "Portal",
                                    [weak](lv_event_t *) {
            if (auto self = weak.lock()) self->open_planner();
        });
    } else {
        row = lv_popover_row_create(pop, TABLER_QUOTE, &icon_36, "Quote",
                                    [weak](lv_event_t *) {
            if (auto self = weak.lock()) self->open_quote();
        });
        style_row(row);
        // Hygge's own Portal (the same screen; the feeds read Hygge's portal
        // and the palette is Hygge's amber one).
        row = lv_popover_row_create(pop, TABLER_LAYOUT_GRID, &icon_36, "Portal",
                                    [weak](lv_event_t *) {
            if (auto self = weak.lock()) self->open_planner();
        });
    }
    style_row(row);
    // Backlog is Benben's: the project backlog grooming queue from
    // bearlabs.net is not part of Hygge's persona menu.
    if (member_ == "benben") {
        row = lv_popover_row_create(pop, TABLER_LIST_DETAILS, &icon_36, "Backlog",
                                    [weak](lv_event_t *) {
            if (auto self = weak.lock()) self->open_backlog();
        });
        style_row(row);
    }
    persona_divider_create(pop, true);
    // Both personas can pick the external Roon zone for Tab5.
    row = lv_popover_row_create(pop, TABLER_CAST, &icon_36, "Zone",
                                [weak](lv_event_t *) {
        if (auto self = weak.lock()) self->open_roon_zone_picker();
    });
    style_row(row);

    row = lv_popover_row_create(pop, dark_ ? TABLER_SUN : TABLER_MOON, &icon_36,
                                "Theme",
                                [weak](lv_event_t *) {
        if (auto self = weak.lock()) self->toggle_theme();
    });
    style_row(row);

    row = lv_popover_row_create(pop, TABLER_ADJUSTMENTS_HORIZONTAL, &icon_36, "Settings",
                                [weak](lv_event_t *) {
        if (auto self = weak.lock()) self->open_settings();
    });
    style_row(row);

    row = lv_popover_row_create(pop, TABLER_X, &icon_36, "Exit",
                                [weak](lv_event_t *) {
        if (auto self = weak.lock()) self->open_avatar_chooser();
    });
    style_row(row);

    // Open upward over the avatar button rather than hanging below it.
    lv_obj_update_layout(pop);
    lv_obj_t *scrim = lv_obj_get_parent(pop);
    lv_area_t target, frame;
    lv_obj_get_coords(avatar_, &target);
    lv_obj_get_coords(scrim, &frame);
    const int32_t width = lv_obj_get_width(pop);
    int32_t x = target.x2 + 1 - width - frame.x1;
    int32_t y = target.y1 - frame.y1;
    const int32_t max_x = lv_area_get_width(&frame) - 16 - width;
    if (x < 16) x = 16;
    if (x > max_x) x = max_x;
    if (y < 16) y = 16;
    lv_obj_set_pos(pop, x, y);
}

void HyggeShelfScreen::open_music_menu() {
    if (!tab_buttons_[0]) return;
    const Palette &p = palette();
    std::weak_ptr<HyggeShelfScreen> weak =
        std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    lv_obj_t *pop = lv_popover_open(tab_buttons_[0]);
    lv_obj_set_style_bg_color(pop, lv_color_hex(p.card), 0);
    lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
    lv_popover_heading_create(pop, "Music");
    auto style_row = [&p](lv_obj_t *row) {
        for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
            lv_obj_set_style_text_color(lv_obj_get_child(row, i),
                                        lv_color_hex(i < 2 ? p.text : p.accent), 0);
        }
    };
    const std::string labs = "Labs · " + std::to_string(labs_count_);
    lv_obj_t *row = lv_popover_row_create(
        pop, TABLER_MUSIC, &icon_36, labs.c_str(),
        [weak](lv_event_t *) {
            if (auto self = weak.lock()) self->open_music();
        });
    style_row(row);
    const std::string roon = "Roon · " + std::to_string(roon_count_);
    row = lv_popover_row_create(
        pop, TABLER_CAST, &icon_36, roon.c_str(),
        [weak](lv_event_t *) {
            if (auto self = weak.lock()) self->open_roon();
        });
    style_row(row);
}

void HyggeShelfScreen::open_video_menu() {
    if (!tab_buttons_[1]) return;
    const Palette &p = palette();
    std::weak_ptr<HyggeShelfScreen> weak =
        std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    lv_obj_t *pop = lv_popover_open(tab_buttons_[1]);
    lv_obj_set_style_bg_color(pop, lv_color_hex(p.card), 0);
    lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
    lv_popover_heading_create(pop, "Video");
    auto style_row = [&p](lv_obj_t *row) {
        for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
            lv_obj_set_style_text_color(lv_obj_get_child(row, i),
                                        lv_color_hex(i < 2 ? p.text : p.accent), 0);
        }
    };
    const std::string youtube =
        "YouTube · " + std::to_string(videos_.size());
    lv_obj_t *row = lv_popover_row_create(
        pop, TABLER_MOVIE, &icon_36, youtube.c_str(),
        [weak](lv_event_t *) {
            if (auto self = weak.lock()) self->select_tab(0);
        });
    style_row(row);
    lv_popover_row_set_checked(row, tab_ == 0);
    const std::string infuse = "Infuse · " + std::to_string(local_.size());
    row = lv_popover_row_create(
        pop, TABLER_INFUSE, &icon_36, infuse.c_str(),
        [weak](lv_event_t *) {
            if (auto self = weak.lock()) self->select_tab(1);
        });
    style_row(row);
    lv_popover_row_set_checked(row, tab_ == 1);
}

void HyggeShelfScreen::open_roon_zone_picker() {
    if (zone_pop_) {
        lv_obj_t *old = zone_pop_;
        zone_pop_ = nullptr;
        lv_popover_close(old);
    }
    const Palette &p = palette();
    const uint32_t generation = ++zone_fetch_generation_;
    lv_obj_t *pop = lv_popover_open(avatar_);
    zone_pop_ = pop;
    lv_obj_set_style_bg_color(pop, lv_color_hex(p.card), 0);
    lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
    auto *pop_context = new ZonePopoverContext{
        std::static_pointer_cast<HyggeShelfScreen>(shared_from_this()),
    };
    lv_obj_add_event_cb(pop, [](lv_event_t *event) {
        auto *context = static_cast<ZonePopoverContext *>(lv_event_get_user_data(event));
        if (!context) return;
        if (auto self = context->weak.lock()) {
            auto *target = static_cast<lv_obj_t *>(lv_event_get_current_target(event));
            if (self->zone_pop_ == target) self->zone_pop_ = nullptr;
        }
        delete context;
    }, LV_EVENT_DELETE, pop_context);
    lv_popover_heading_create(pop, "Zone");
    lv_obj_t *loading = lv_popover_heading_create(pop, "Loading zones...");
    lv_obj_set_style_text_color(loading, lv_color_hex(p.muted), 0);
    schedule_roon_zones(generation);
}

void HyggeShelfScreen::schedule_roon_zones(uint32_t generation) {
    auto self = std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    // The zone belongs to the avatar whose menu opened the picker: each
    // avatar has its own zone (the host keeps them apart).
    auto *context = new RoonZonesTaskContext{ self, member_, generation };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        roon_zones_task, "roon_zones", 12288, context, 1, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(roon_zones_task, "roon_zones", 12288, context, 1, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        finish_roon_zones(false, "", generation);
    }
}

void HyggeShelfScreen::roon_zones_task(void *arg) {
    auto run = [](void *arg) {
        auto *context = static_cast<RoonZonesTaskContext *>(arg);
        const std::weak_ptr<HyggeShelfScreen> weak = context->weak;
        const uint32_t generation = context->generation;
        const std::string member = context->member;
        delete context;
        std::string body;
        station::CallStatus status = station::CallStatus::Ok;
        const std::string path = "/music/zones?member=" + member;
        const bool ok = http_call("GET", path.c_str(), nullptr, &body, 8, &status);
        if (!ok) {
            ESP_LOGW(kTAG, "roon zones failed: %s", station::call_status_name(status));
        }
        lv_lock();
        lv_async_call([weak, ok, body, generation] {
            if (auto self = weak.lock()) self->finish_roon_zones(ok, body, generation);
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

void HyggeShelfScreen::finish_roon_zones(bool ok, const std::string &body,
                                         uint32_t generation) {
    if (generation != zone_fetch_generation_ || !zone_pop_) return;
    const Palette &p = palette();
    lv_obj_clean(zone_pop_);
    lv_popover_heading_create(zone_pop_, "Zone");
    auto add_note = [&](const std::string &text) {
        lv_obj_t *note = lv_popover_heading_create(zone_pop_, text.c_str());
        lv_obj_set_style_text_color(note, lv_color_hex(p.muted), 0);
    };
    if (!ok) {
        add_note("Station unavailable");
        return;
    }
    if (!json_bool(body, "ok", false)) {
        const std::string error = json_string(body, "error");
        add_note(error.empty() ? "Roon zones unavailable" : error);
        return;
    }
    std::vector<ZoneOption> zones;
    for (const std::string &row : json_objects(body, "zones")) {
        ZoneOption option;
        option.zone_id = json_string(row, "zone_id");
        option.display_name = json_string(row, "display_name");
        option.selected = json_bool(row, "selected", false);
        if (option.display_name.empty()) option.display_name = option.zone_id;
        if (!option.zone_id.empty()) zones.push_back(std::move(option));
    }
    const std::string error = json_string(body, "error");
    if (!error.empty()) add_note(error);
    if (zones.empty()) {
        add_note("No Roon zones");
        return;
    }
    std::weak_ptr<HyggeShelfScreen> weak =
        std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    for (const ZoneOption &zone : zones) {
        lv_obj_t *row = lv_popover_row_create(
            zone_pop_, TABLER_CAST, &icon_36, zone.display_name.c_str(),
            [weak, zone_id = zone.zone_id](lv_event_t *) {
                if (auto self = weak.lock()) self->select_roon_zone(zone_id);
            });
        for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
            lv_obj_t *child = lv_obj_get_child(row, i);
            lv_obj_set_style_text_color(child, lv_color_hex(i < 2 ? p.text : p.accent), 0);
        }
        lv_popover_row_set_checked(row, zone.selected);
    }
}

void HyggeShelfScreen::select_roon_zone(const std::string &zone_id) {
    if (zone_id.empty()) return;
    auto self = std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    auto *context = new RoonZoneSelectTaskContext{
        self, member_, zone_id, dark_ ? "dark" : "light",
    };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        roon_zone_select_task, "roon_zone", 12288, context, 1, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(roon_zone_select_task, "roon_zone", 12288, context, 1, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        status_ = "Could not switch Roon zone";
        rebuild_toolbar();
    }
}

void HyggeShelfScreen::roon_zone_select_task(void *arg) {
    auto run = [](void *arg) {
        auto *context = static_cast<RoonZoneSelectTaskContext *>(arg);
        const std::weak_ptr<HyggeShelfScreen> weak = context->weak;
        const std::string member = context->member;
        const std::string zone_id = context->zone_id;
        const std::string theme = context->theme;
        delete context;
        const std::string payload =
            "{\"zone_id\":\"" + json_escape(zone_id) + "\",\"theme\":\"" +
            json_escape(theme) + "\",\"member\":\"" + json_escape(member) +
            "\"}";
        std::string response;
        const bool ok = http_call("POST", "/music/zone", payload.c_str(), &response);
        lv_lock();
        lv_async_call([weak, ok, response] {
            if (auto self = weak.lock()) self->finish_roon_zone_select(ok, response);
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

void HyggeShelfScreen::finish_roon_zone_select(bool ok, const std::string &body) {
    const bool accepted = ok && json_bool(body, "ok", false);
    const std::string name = json_string(body, "selected_zone_name");
    const std::string error = json_string(body, "error");
    if (accepted && !name.empty()) {
        status_ = "Zone · " + name;
    } else {
        status_ = error.empty() ? "Could not switch Roon zone" : error;
    }
    rebuild_toolbar();
    if (accepted) schedule_music_counts_refresh();
}

void HyggeShelfScreen::schedule_music_counts_refresh() {
    auto self = std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    const uint32_t generation = ++music_counts_generation_;
    auto *context = new MusicCountsTaskContext{ self, member_, generation };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        music_counts_task, "music_counts", 12288, context, 1, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(music_counts_task, "music_counts", 12288, context, 1, nullptr);
#endif
    if (created != pdPASS) delete context;
}

void HyggeShelfScreen::music_counts_task(void *arg) {
    auto run = [](void *arg) {
        auto *context = static_cast<MusicCountsTaskContext *>(arg);
        const std::weak_ptr<HyggeShelfScreen> weak = context->weak;
        const std::string member = context->member;
        const uint32_t generation = context->generation;
        delete context;
        const int labs = fetch_music_queue_count(member, "listening");
        const int roon = fetch_music_queue_count(member, "roon");
        lv_lock();
        lv_async_call([weak, member, generation, labs, roon] {
            if (auto self = weak.lock()) {
                self->finish_music_counts_refresh(member, generation, labs, roon);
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

void HyggeShelfScreen::finish_music_counts_refresh(const std::string &member,
                                                   uint32_t generation,
                                                   int labs_count, int roon_count) {
    if (member != member_ || generation != music_counts_generation_) return;
    if (labs_count >= 0) labs_count_ = labs_count;
    if (roon_count >= 0) roon_count_ = roon_count;
    rebuild_toolbar();
}

void HyggeShelfScreen::open_clock() {
    screen_manager.push(std::make_shared<BenbenClockScreen>());
}

void HyggeShelfScreen::open_planner() {
    open_portal_tab(PortalTab::Planner);
}

void HyggeShelfScreen::open_backlog() {
    if (member_ != "benben") return;
    std::weak_ptr<HyggeShelfScreen> weak =
        std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    auto screen = std::make_shared<BacklogScreen>();
    screen->set_on_avatar_click([weak] {
        if (auto self = weak.lock()) {
            screen_manager.pop();
            self->open_persona_menu();
        }
    });
    screen_manager.push(screen);
}

void HyggeShelfScreen::open_portal_tab(PortalTab tab) {
    std::weak_ptr<HyggeShelfScreen> weak = std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    // T1: one Portal screen with the five tabs (Planner first by default).
    screen_manager.push(std::make_shared<PortalScreen>(tab, [weak] {
        if (auto self = weak.lock()) {
            // Tapping the portal's avatar returns to the shelf and opens its
            // persona menu (the same popover the shelf's avatar opens).
            screen_manager.pop();
            self->open_persona_menu();
        }
    }));
}

void HyggeShelfScreen::open_music() {
    screen_manager.push(std::make_shared<MusicScreen>(MusicScreen::Mode::Listening));
}

void HyggeShelfScreen::open_roon() {
    screen_manager.push(std::make_shared<MusicScreen>(MusicScreen::Mode::Roon));
}

void HyggeShelfScreen::open_quote() {
    tab_ = 0;
    collections_.clear();
    rebuild_list();
    screen_manager.push(std::make_shared<HyggeQuoteScreen>());
}

void HyggeShelfScreen::open_avatar_chooser() {
    std::weak_ptr<HyggeShelfScreen> weak = std::static_pointer_cast<HyggeShelfScreen>(shared_from_this());
    screen_manager.push(std::make_shared<AvatarChooserScreen>(
        [weak](const std::string &member) {
            if (auto self = weak.lock()) self->select_member(member);
        }));
}

void HyggeShelfScreen::open_video_tab() {
    collections_.clear();
    tab_ = 0;
    rebuild_list();
}

void HyggeShelfScreen::open_local_tab() {
    collections_.clear();
    tab_ = 1;
    rebuild_list();
}

void HyggeShelfScreen::open_reading_tab() {
    collections_.clear();
    tab_ = 2;
    rebuild_list();
}

void HyggeShelfScreen::open_collection(const Item &item) {
    std::string response;
    const std::string path = "/playlist?id=" + item.id;
    if (!http_call("GET", path.c_str(), nullptr, &response)) {
        status_ = "Could not load list";
        rebuild_list();
        return;
    }
    std::vector<Item> items;
    for (const std::string &row : json_objects(response, "items")) {
        Item child;
        child.id = json_string(row, "id");
        child.title = json_string(row, "title");
        child.kind = json_string(row, "kind");
        if (child.kind.empty()) child.kind = "video";
        child.item_count = json_int(row, "item_count", 0);
        child.season_count = json_int(row, "season_count", 0);
        child.collection = child.kind == "playlist" || child.kind == "series" ||
                           child.kind == "season";
        const std::string author = json_string(row, "author");
        if (child.kind == "season") {
            child.subtitle = child.item_count > 0
                                 ? std::to_string(child.item_count) + " episodes"
                                 : (author.empty() ? "Season" : author);
        } else if (child.kind == "series") {
            if (child.season_count > 0 || child.item_count > 0) {
                child.subtitle = std::to_string(child.season_count) +
                                 (child.season_count == 1 ? " season" : " seasons") + " · " +
                                 std::to_string(child.item_count) +
                                 (child.item_count == 1 ? " episode" : " episodes");
            } else {
                child.subtitle = author.empty() ? "Infuse" : author;
            }
        } else if (child.kind == "episode") {
            child.subtitle = author.empty() ? "Episode" : author;
        } else if (child.kind == "playlist") {
            child.subtitle = (author.empty() ? "YouTube" : author) + " · Playlist";
        } else {
            child.subtitle = author.empty() ? "YouTube" : author;
        }
        if (child.title.empty()) child.title = "Untitled";
        if (!child.id.empty()) items.push_back(std::move(child));
    }
    if (items.empty()) {
        status_ = "List is empty";
        rebuild_list();
        return;
    }
    for (Item &child : items) attach_poster(child, kVideoPosterWidth, kVideoPosterHeight);
    CollectionFrame frame;
    frame.id = item.id;
    frame.title = item.title;
    frame.items = std::move(items);
    frame.page = 0;
    collections_.push_back(std::move(frame));
    status_.clear();
    rebuild_list();
}

void HyggeShelfScreen::close_collection() {
    if (collections_.empty()) return;
    collections_.pop_back();
    status_.clear();
    rebuild_list();
}

void HyggeShelfScreen::play(const Item &item) {
    const wifi::Status wifi = wifi::manager().status();
    if (wifi.state != wifi::State::Connected || wifi.ip.empty()) {
        status_ = "Connect Wi-Fi in Settings first";
        rebuild_list();
        return;
    }
    const std::string payload = "{\"id\":\"" + item.id + "\",\"device_ip\":\"" + wifi.ip + "\"}";
    std::string response;
    if (!http_call("POST", "/play", payload.c_str(), &response)) {
        status_ = play_error(response);
        rebuild_list();
        return;
    }
    status_.clear();
    std::string player_title = item.title;
    if (item.kind == "episode") {
        std::string series;
        if (collections_.size() >= 2) series = collections_.front().title;
        else if (!collections_.empty()) series = collections_.front().title;
        std::string parts;
        auto add_part = [&parts](const std::string &value) {
            if (value.empty()) return;
            if (!parts.empty()) parts += " · ";
            parts += value;
        };
        add_part(series);
        add_part(item.subtitle);
        add_part(item.title);
        if (!parts.empty()) player_title = parts;
    }
    screen_manager.push(std::make_shared<LiveStreamScreen>(player_title, item.story, palette().accent));
}
