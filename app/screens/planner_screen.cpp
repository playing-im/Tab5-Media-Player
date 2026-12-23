/* SPDX-License-Identifier: MIT */
#include "planner_screen.hpp"

#include "eco_screen.hpp"
#include "esp_log.h"
#include "heap_info.hpp"
#include "lvgl.hpp"
#include "media_controls.hpp"
#include "portal_ui.hpp"
#include "resources.h"
#include "screen_manager.hpp"
#include "settings.hpp"
#include "station_client.hpp"
#include "widgets.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr const char *kTAG = "planner";
constexpr int kTopBarHeight = 80;
constexpr int kDayHeaderHeight = 45;
constexpr int kBandHeight = 72;
constexpr int kBandPitch = 75;
constexpr int kBandGap = kBandPitch - kBandHeight;
constexpr int kBodyHeight = kBandPitch * 9;  // 675 px: 6:00-24:00 in bands
constexpr uint32_t kChromeHoldMs = 7000;
constexpr int kGutterWidth = 96;
constexpr int kPadHor = 24;
constexpr int kHalfGap = 3;

constexpr const char *kDays[7] = { "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN" };

struct Palette {
    uint32_t bg = 0x1B1815;
    uint32_t solid = 0x3B3C45;
    uint32_t rule = 0x54585D;
    uint32_t text = 0xF4EDE2;
    uint32_t muted = 0xC4B4A4;
    uint32_t accent = 0x38BDF8;
    uint32_t underline = 0xFCD34D;
    uint32_t today_bg = 0x292524;  // stone-800 (neutral today tint in dark)
    lv_opa_t empty_opa = LV_OPA_20;
};

// Dark is the web planner's own palette; light follows the app's stone
// light theme (stone-300 board, white cards, stone-900 text) so the board
// does not stay dark in light mode.
Palette palette_for(bool benben, bool dark) {
    Palette p;
    if (dark) {
        if (benben) {
            p.solid = 0x3B3C45;
            p.rule = 0x54585D;
            p.accent = 0x38BDF8;
            p.empty_opa = static_cast<lv_opa_t>(255 * 15 / 100);
        } else {
            p.solid = 0x3B3535;
            p.rule = 0x756262;
            p.accent = 0xFBBF24;
            p.empty_opa = static_cast<lv_opa_t>(255 * 45 / 100);
        }
        return p;
    }
    p.bg = 0xD6D3D1;
    p.solid = 0xFFFFFF;
    p.rule = 0xA8A29E;
    p.text = 0x1C1917;
    p.muted = 0x57534E;
    p.underline = 0xF59E0B;
    p.today_bg = 0xA8A29E;  // stone-400 (dark grey today highlight in light)
    p.empty_opa = static_cast<lv_opa_t>(255 * 45 / 100);
    p.accent = benben ? 0x0369A1 : 0xB45309;
    return p;
}

uint32_t status_color(const std::string &status) {
    if (status == "planning") return 0x3B82F6;
    if (status == "active") return 0xF59E0B;
    if (status == "testing") return 0xA855F7;
    if (status == "paused") return 0x94A3B8;
    if (status == "completed") return 0x10B981;
    if (status == "archived") return 0x64748B;
    return 0x94A3B8;
}

const char *icon_for_type(const std::string &type) {
    struct Entry {
        const char *name;
        const char *icon;
    };
    static const Entry kIcons[] = {
        { "breakfast", PLAN_BREAKFAST }, { "coding", PLAN_CODING },
        { "coffee", PLAN_COFFEE },       { "collab", PLAN_COLLAB },
        { "demo", PLAN_DEMO },           { "drawing", PLAN_DRAWING },
        { "filming", PLAN_FILMING },     { "keeping", PLAN_KEEPING },
        { "listening", PLAN_LISTENING }, { "live", PLAN_LIVE },
        { "lunch", PLAN_LUNCH },         { "pitch", PLAN_PITCH },
        { "planning", PLAN_PLANNING },   { "playing", PLAN_PLAYING },
        { "promote", PLAN_PROMOTE },     { "reading", PLAN_READING },
        { "recruit", PLAN_RECRUIT },     { "release", PLAN_RELEASE },
        { "review", PLAN_REVIEW },       { "sharing", PLAN_SHARING },
        { "speaking", PLAN_SPEAKING },   { "swimming", PLAN_SWIMMING },
        { "thinking", PLAN_THINKING },   { "trying", PLAN_TRYING },
        { "walking", PLAN_WALKING },     { "watching", PLAN_WATCHING },
        { "winning", PLAN_WINNING },     { "writing", PLAN_WRITING },
        { "yoga", PLAN_YOGA },
    };
    for (const auto &entry : kIcons) {
        if (type == entry.name) return entry.icon;
    }
    return nullptr;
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

std::vector<std::string> json_objects(const std::string &body, const char *section) {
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

std::vector<std::string> json_string_array(const std::string &body, const char *section) {
    std::vector<std::string> out;
    const std::string needle = std::string("\"") + section + "\":";
    const std::size_t at = body.find(needle);
    if (at == std::string::npos) return out;
    std::size_t pos = body.find('[', at);
    if (pos == std::string::npos) return out;
    pos++;
    while (pos < body.size()) {
        while (pos < body.size() && body[pos] != '"' && body[pos] != ']') pos++;
        if (pos >= body.size() || body[pos] == ']') break;
        pos++;
        std::string value;
        while (pos < body.size() && body[pos] != '"') {
            if (body[pos] == '\\' && pos + 1 < body.size()) pos++;
            value.push_back(body[pos++]);
        }
        pos++;
        out.push_back(value);
    }
    return out;
}

const lv_font_t *body_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_BODY);
    return font ? font : &lv_font_montserrat_24;
}

// ── ISO week arithmetic (year + week → previous / next) ────────────────

int days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<int>(doe) - 719468;
}

int iso_weekday(int year, int month, int day) {
    // Monday = 0 .. Sunday = 6; 1970-01-01 was a Thursday (3).
    const int z = days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    return ((z + 3) % 7 + 7) % 7;
}

bool is_leap_year(int y) {
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

int weeks_in_year(int y) {
    const int jan1 = iso_weekday(y, 1, 1);
    if (jan1 == 3) return 53;  // Thursday
    if (jan1 == 2 && is_leap_year(y)) return 53;  // Wednesday in a leap year
    return 52;
}

void step_week(int &year, int &week, int delta) {
    if (delta > 0) {
        for (int i = 0; i < delta; i++) {
            if (week >= weeks_in_year(year)) {
                year++;
                week = 1;
            } else {
                week++;
            }
        }
    } else {
        for (int i = 0; i < -delta; i++) {
            if (week <= 1) {
                year--;
                week = weeks_in_year(year);
            } else {
                week--;
            }
        }
    }
}

std::string week_key(int year, int week) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%04d-W%02d", year, week);
    return buffer;
}

int week_number_of(const std::string &key) {
    const std::size_t w = key.find('W');
    if (w == std::string::npos) return std::atoi(key.c_str());
    return std::atoi(key.c_str() + w + 1);
}

bool parse_week_key(const std::string &key, int &year, int &week) {
    if (key.size() < 7) return false;
    year = std::atoi(key.c_str());
    week = week_number_of(key);
    return year > 2000 && week >= 1 && week <= 53;
}

lv_obj_t *plain(lv_obj_t *parent) {
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_clickable(obj, false);
    lv_obj_set_scrollable(obj, false);
    return obj;
}

lv_obj_t *make_label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color) {
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_clickable(label, false);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, text);
    return label;
}

}  // namespace

std::mutex PlannerScreen::cache_mutex_;
std::shared_ptr<PlannerScreen::Snapshot> PlannerScreen::cache_snapshot_;

void PlannerScreen::build() {
    const bool benben = settings_shelf_benben();
    const Palette p = palette_for(benben, settings_shelf_dark());
    lv_obj_set_style_bg_color(root_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(p.text), 0);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_scrollable(root_, false);

    // The gesture layer sits under the top bar (the back button and the week
    // arrows stay on top of it) and above the board: the board objects are
    // not clickable, so every press on the grid lands here. A tap swaps
    // weekday/date (or opens the tapped block's sheet), a horizontal swipe
    // steps the week and a downward swipe returns to the Videos shelf.
    gesture_ = lv_obj_create(root_);
    lv_obj_set_size(gesture_, LV_PCT(100), LV_PCT(100));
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
            swiped_ = true;
            if (dy > 0) {
                close_detail();
                screen_manager.pop();
            }
            return;
        }
        if (std::abs(dx) < 100 || std::abs(dx) <= std::abs(dy)) return;
        swiped_ = true;
        close_detail();
        // Swipe right -> next week, swipe left -> previous week.
        change_week(dx > 0 ? 1 : -1);
    });
    lv_obj_add_event_fn(gesture_, LV_EVENT_CLICKED, [this](lv_event_t *event) {
        if (swiped_) return;
        lv_point_t point = press_;
        lv_indev_t *indev = lv_event_get_indev(event);
        if (indev) lv_indev_get_point(indev, &point);
        int cell = -1;
        if (hit_test(point, &cell) && snapshot_ && cell >= 0 &&
            cell < static_cast<int>(snapshot_->cells.size())) {
            open_detail(snapshot_->cells[cell]);
            return;
        }
        // Tap reveals the top row for 7 s; tapping the board again (not the
        // top row) dismisses it right away.
        if (chrome_visible_) {
            hide_chrome();
        } else {
            show_chrome();
        }
        toggle_dates();
    });

    // Top bar: separate back chevron and Portal section-menu icon left (the
    // current tab's glyph), the week arrows with the WK number centred (the
    // same 72 px media_icon_button arrows the image viewer and the video
    // controls draw), the avatar slot is the wake avatar overlay at the top
    // right.
    const lv_color_t arrow_color =
        settings_shelf_dark() ? lv_color_white() : lv_color_hex(p.text);
    bar_ = lv_container_create(root_);
    lv_obj_set_size(bar_, LV_PCT(100), kTopBarHeight);
    lv_obj_set_pos(bar_, 0, 0);
    lv_obj_set_style_bg_color(bar_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(bar_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(bar_, lv_color_hex(p.rule), 0);
    lv_obj_set_style_border_width(bar_, 1, 0);
    lv_obj_set_style_border_side(bar_, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_pad_all(bar_, 0, 0);
    lv_obj_set_clickable(bar_, true);
    lv_obj_add_event_fn(bar_, LV_EVENT_CLICKED, [this](lv_event_t *) { show_chrome(); });
    portal_bar_build(bar_, TABLER_LAYOUT_GRID, arrow_color, [] { screen_manager.pop(); },
                     [this](lv_obj_t *anchor) {
                         if (on_menu_) on_menu_(anchor);
                     });

    week_group_ = plain(root_);
    lv_obj_set_size(week_group_, LV_SIZE_CONTENT, 72);
    lv_obj_align(week_group_, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_flex_flow(week_group_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(week_group_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(week_group_, 14, 0);
    lv_obj_set_clickable(week_group_, true);
    lv_obj_add_event_fn(week_group_, LV_EVENT_CLICKED, [this](lv_event_t *) { show_chrome(); });

    // The week arrows follow the theme: white icons on the dark bar, the
    // palette's ink on the light bar (the same as the WK label / back button).
    lv_obj_t *prev = media_icon_button(week_group_, 72, &icon_48, TABLER_CIRCLE_ARROW_LEFT,
                                       arrow_color);
    lv_obj_add_event_fn(prev, LV_EVENT_CLICKED, [this](lv_event_t *) { change_week(-1); });
    week_label_ = make_label(week_group_, "WK --", body_font(), p.text);
    lv_obj_set_width(week_label_, 128);
    lv_obj_set_style_text_align(week_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *next = media_icon_button(week_group_, 72, &icon_48, TABLER_CIRCLE_ARROW_RIGHT,
                                       arrow_color);
    lv_obj_add_event_fn(next, LV_EVENT_CLICKED, [this](lv_event_t *) { change_week(1); });

    if (on_avatar_click_) wake_avatar_.set_on_click(on_avatar_click_);
    wake_avatar_.create(root_);
    // Centre the 64 px avatar box on the 80 px top bar's midline (the back
    // button's 72 px button is centred there too): top = (80 - 64) / 2 = 8.
    wake_avatar_.set_margins(18, (kTopBarHeight - 64) / 2);
    wake_avatar_.refresh_theme(settings_shelf_dark(), benben);
    {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        if (cache_snapshot_) {
            snapshot_ = cache_snapshot_;
            if (snapshot_->number > 0) {
                week_request_ = week_key(snapshot_->year, snapshot_->number);
            }
        }
    }
    update_week_label();
    rebuild_board();
    hide_chrome();
}

void PlannerScreen::onEnter() {
    eco_screen::hold_awake(true);
    chrome_held_ = false;
    const bool benben = settings_shelf_benben();
    wake_avatar_.refresh_theme(settings_shelf_dark(), benben);
    // Entering the Planner tab (including returning from another portal tab)
    // always starts with hidden chrome, like the other Portal tabs.
    hide_chrome();
    if (!chrome_timer_) {
        chrome_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<PlannerScreen *>(lv_timer_get_user_data(timer));
            if (self->chrome_visible_ && !self->chrome_held_ &&
                lv_tick_get() >= self->chrome_until_ms_) {
                self->hide_chrome();
            }
        }, 200, this);
    }
    start_fetch();
}

void PlannerScreen::onExit() {
    eco_screen::hold_awake(false);
    chrome_held_ = false;
    generation_.fetch_add(1);
    loading_.store(false);
    if (chrome_timer_) {
        lv_timer_delete(chrome_timer_);
        chrome_timer_ = nullptr;
    }
    close_detail();
    wake_avatar_.destroy();
}

void PlannerScreen::show_chrome() {
    if (!bar_ || !week_group_) return;
    lv_obj_set_hidden(bar_, false);
    lv_obj_set_hidden(week_group_, false);
    chrome_visible_ = true;
    chrome_until_ms_ = lv_tick_get() + kChromeHoldMs;
    wake_avatar_.flash(kChromeHoldMs);
    if (on_chrome_) on_chrome_(true);
}

void PlannerScreen::hide_chrome() {
    if (bar_) lv_obj_set_hidden(bar_, true);
    if (week_group_) lv_obj_set_hidden(week_group_, true);
    chrome_visible_ = false;
    wake_avatar_.clear_flash();
    if (on_chrome_) on_chrome_(false);
}

void PlannerScreen::set_chrome_held(bool held) {
    chrome_held_ = held;
    if (!held && chrome_visible_) chrome_until_ms_ = lv_tick_get() + kChromeHoldMs;
}

void PlannerScreen::update_week_label() {
    if (!week_label_) return;
    int number = 0;
    if (!week_request_.empty()) {
        number = week_number_of(week_request_);
    } else if (snapshot_ && snapshot_->number > 0) {
        number = snapshot_->number;
    }
    char buffer[24];
    if (number > 0) std::snprintf(buffer, sizeof(buffer), "WK %02d", number);
    else std::snprintf(buffer, sizeof(buffer), "WK --");
    lv_label_set_text(week_label_, buffer);
}

void PlannerScreen::update_day_labels() {
    const Palette p = palette_for(settings_shelf_benben(), settings_shelf_dark());
    for (int i = 0; i < 7; i++) {
        lv_obj_t *label = day_label_[i];
        if (!label) continue;
        std::string text = kDays[i];
        if (show_dates_ && snapshot_ && i < static_cast<int>(snapshot_->dates.size())) {
            text = snapshot_->dates[i];
        }
        lv_label_set_text(label, text.c_str());
        const bool focused = snapshot_ && snapshot_->today_d == i;
        lv_obj_set_style_text_color(label, lv_color_hex(focused ? p.accent : p.muted), 0);
    }
}

void PlannerScreen::toggle_dates() {
    show_dates_ = !show_dates_;
    update_day_labels();
}

void PlannerScreen::change_week(int delta) {
    // Step from the pending request when there is one, so two quick taps do
    // not both compute from the week still on screen.
    int year = 0;
    int week = 0;
    if (!parse_week_key(week_request_, year, week)) {
        if (!snapshot_ || snapshot_->number <= 0) return;
        year = snapshot_->year;
        week = snapshot_->number;
    }
    step_week(year, week, delta);
    week_request_ = week_key(year, week);
    update_week_label();
    show_chrome();
    start_fetch();
}

void PlannerScreen::start_fetch() {
    // Bumping the generation makes any in-flight fetch stale; the newest
    // fetch owns loading_ and applies its snapshot.
    const uint32_t gen = generation_.fetch_add(1) + 1;
    loading_.store(true);
    auto self = std::static_pointer_cast<PlannerScreen>(shared_from_this());
    const std::string member = settings_shelf_benben() ? "benben" : "hygge";
    auto *context = new FetchContext{ self, gen, week_request_, member };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        fetch_task, "planner_fetch", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(fetch_task, "planner_fetch", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        loading_.store(false);
    }
}

void PlannerScreen::fetch_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *context = static_cast<FetchContext *>(arg);
        auto weak = context->weak;
        const uint32_t gen = context->generation;
        const std::string week = context->week;
        const std::string member = context->member;
        delete context;

        auto snapshot = std::make_shared<Snapshot>();
        std::string path = "/planning?member=" + member;
        if (!week.empty()) path += "&week=" + week;
        std::string body;
        station::CallStatus status = station::CallStatus::Ok;
        if (station::http_call("GET", path.c_str(), nullptr, &body, &status)) {
            snapshot->ok = json_bool(body, "ok");
            snapshot->error = json_string(body, "error");
            snapshot->week = json_string(body, "week");
            snapshot->monday = json_string(body, "monday");
            snapshot->today = json_string(body, "today");
            snapshot->number = json_int(body, "number", 0);
            snapshot->year = json_int(body, "year", 0);
            snapshot->today_d = json_int(body, "today_d", -1);
            snapshot->hour = json_int(body, "hour", -1);
            snapshot->dates = json_string_array(body, "dates");
            for (const std::string &row : json_objects(body, "cells")) {
                Cell cell;
                cell.d = json_int(row, "d", 0);
                cell.h = json_int(row, "h", 0);
                cell.g = json_int(row, "g", 0);
                cell.s = json_int(row, "s", cell.h);
                cell.e = json_int(row, "e", cell.h + 1);
                cell.type = json_string(row, "t");
                cell.title = json_string(row, "ti");
                cell.slug = json_string(row, "p");
                cell.url = json_string(row, "u");
                cell.status = json_string(row, "st");
                snapshot->cells.push_back(std::move(cell));
            }
        } else {
            // The screen says "Station unavailable" either way; the log says
            // why (refused = nothing is listening, timeout = host or network
            // unreachable, http-error = the station answered with an error).
            ESP_LOGW(kTAG, "feed %s failed: %s (int_free=%u)", path.c_str(),
                     station::call_status_name(status), heap_internal_free());
            snapshot->error = "Station unavailable";
        }
        if (snapshot->ok) {
            ESP_LOGI(kTAG, "feed %s: week=%s cells=%u today_d=%d", path.c_str(),
                     snapshot->week.c_str(), (unsigned)snapshot->cells.size(), snapshot->today_d);
        } else {
            ESP_LOGW(kTAG, "feed %s failed: %s", path.c_str(),
                     snapshot->error.empty() ? "station unreachable" : snapshot->error.c_str());
        }
        lv_lock();
        lv_async_call([weak, snapshot, gen] {
            if (auto self = weak.lock(); self && self->generation_.load() == gen) {
                self->loading_.store(false);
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

void PlannerScreen::apply_snapshot(std::shared_ptr<Snapshot> snapshot) {
    snapshot_ = std::move(snapshot);
    if (snapshot_ && snapshot_->number > 0) {
        week_request_.clear();
    }
    if (snapshot_ && snapshot_->ok) {
        std::lock_guard<std::mutex> lock(cache_mutex_);
        cache_snapshot_ = snapshot_;
    }
    update_week_label();
    update_day_labels();
    rebuild_board();
}

void PlannerScreen::rebuild_board() {
    const Palette p = palette_for(settings_shelf_benben(), settings_shelf_dark());
    if (board_) {
        lv_obj_delete(board_);
        board_ = nullptr;
    }
    hits_.clear();
    for (int i = 0; i < 7; i++) day_label_[i] = nullptr;

    board_ = plain(root_);
    lv_obj_set_pos(board_, 0, 0);
    lv_obj_set_size(board_, LV_PCT(100), kDayHeaderHeight + kBodyHeight);
    lv_obj_set_style_pad_hor(board_, kPadHor, 0);
    lv_obj_set_flex_flow(board_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(board_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    auto add_rule = [&](lv_obj_t *parent, int32_t height) {
        lv_obj_t *rule = plain(parent);
        lv_obj_set_size(rule, 1, height);
        lv_obj_set_style_bg_color(rule, lv_color_hex(p.rule), 0);
        lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
        return rule;
    };
    const int today_d = snapshot_ ? snapshot_->today_d : -1;
    const int now_hour = snapshot_ ? snapshot_->hour : -1;
    const int now_band = (now_hour >= 6 && now_hour < 24) ? (now_hour - 6) / 2 : -1;

    // Day header row: [gutter spacer 96][rule 1][7 labels].
    lv_obj_t *header = plain(board_);
    lv_obj_set_size(header, LV_PCT(100), kDayHeaderHeight);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_spacer_create(header, kGutterWidth, 1, 0);
    add_rule(header, kDayHeaderHeight);
    for (int i = 0; i < 7; i++) {
        lv_obj_t *label = make_label(header, kDays[i], body_font(), p.muted);
        lv_obj_set_size(label, 0, kDayHeaderHeight);
        lv_obj_set_flex_grow(label, 1);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_top(label, 8, 0);
        if (i == today_d) {
            lv_obj_set_style_bg_color(label, lv_color_hex(p.today_bg), 0);
            lv_obj_set_style_bg_opa(label, LV_OPA_COVER, 0);
        }
        day_label_[i] = label;
        if (i < 6) add_rule(header, kDayHeaderHeight);
    }

    // Body row: [gutter 96][rule 1][7 columns].
    lv_obj_t *body = plain(board_);
    lv_obj_set_size(body, LV_PCT(100), kBodyHeight);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *gutter = plain(body);
    lv_obj_set_size(gutter, kGutterWidth, kBodyHeight);
    lv_obj_set_flex_flow(gutter, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(gutter, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    for (int b = 0; b < 9; b++) {
        char text[8];
        const int hour = 6 + b * 2;
        std::snprintf(text, sizeof(text), "%d:00", hour);
        lv_obj_t *label = make_label(gutter, text, body_font(), p.muted);
        lv_obj_set_size(label, LV_PCT(100), kBandPitch);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_style_pad_right(label, 12, 0);
        lv_obj_set_style_pad_top(label, 4, 0);
    }

    add_rule(body, kBodyHeight);

    // Hour lookup: index into snapshot_->cells for each (day, hour).
    int by_hour[7][24];
    for (auto &row : by_hour) {
        for (int &slot : row) slot = -1;
    }
    static const std::vector<Cell> kNoCells;
    const std::vector<Cell> &cells = snapshot_ ? snapshot_->cells : kNoCells;
    for (std::size_t i = 0; i < cells.size(); i++) {
        const Cell &cell = cells[i];
        if (cell.d < 0 || cell.d > 6 || cell.h < 6 || cell.h > 23) continue;
        by_hour[cell.d][cell.h] = static_cast<int>(i);
    }

    // Common pattern: the same activity fills the same band on 3+ days -> an
    // amber underline under the block (the web board's own rule).
    bool common[7][9] = {};
    for (int d = 0; d < 7; d++) {
        for (int b = 0; b < 9; b++) {
            const int i0 = by_hour[d][6 + b * 2];
            const int i1 = by_hour[d][7 + b * 2];
            if (i0 < 0 || i1 < 0) continue;
            const Cell &c0 = cells[i0];
            const Cell &c1 = cells[i1];
            if (c0.g != c1.g) continue;
            int matches = 0;
            for (int other = 0; other < 7; other++) {
                const int j0 = by_hour[other][6 + b * 2];
                const int j1 = by_hour[other][7 + b * 2];
                if (j0 < 0 || j1 < 0) continue;
                if (cells[j0].g == cells[j1].g && cells[j0].type == c0.type &&
                    cells[j0].slug == c0.slug) {
                    matches++;
                }
            }
            common[d][b] = matches >= 3;
        }
    }

    struct BlockRef {
        lv_obj_t *obj;
        int cell;
    };
    std::vector<BlockRef> blocks;

    auto add_icon = [&](lv_obj_t *parent, const Cell &cell) {
        const char *icon = icon_for_type(cell.type);
        if (!icon) return;
        lv_obj_t *label = make_label(parent, icon, &icon_24, p.text);
        lv_obj_center(label);
    };
    auto add_status_dot = [&](lv_obj_t *parent, const Cell &cell) {
        if (cell.status.empty()) return;
        lv_obj_t *dot = plain(parent);
        lv_obj_set_size(dot, 8, 8);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(status_color(cell.status)), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_align(dot, LV_ALIGN_TOP_RIGHT, -6, 6);
    };

    for (int d = 0; d < 7; d++) {
        lv_obj_t *column = plain(body);
        lv_obj_set_size(column, 0, kBodyHeight);
        lv_obj_set_flex_grow(column, 1);
        lv_obj_set_flex_flow(column, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(column, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_START);
        const bool today_column = d == today_d;
        if (today_column) {
            lv_obj_set_style_bg_color(column, lv_color_hex(p.today_bg), 0);
            lv_obj_set_style_bg_opa(column, LV_OPA_COVER, 0);
        }

        for (int b = 0; b < 9; b++) {
            const int i0 = by_hour[d][6 + b * 2];
            const int i1 = by_hour[d][7 + b * 2];
            const bool current_band = today_column && b == now_band;
            lv_obj_t *band = plain(column);
            lv_obj_set_size(band, LV_PCT(100), kBandHeight);
            lv_obj_set_style_margin_bottom(band, kBandGap, 0);

            if (i0 < 0 && i1 < 0) {
                lv_obj_set_style_bg_color(band, lv_color_hex(p.solid), 0);
                lv_obj_set_style_bg_opa(band, p.empty_opa, 0);
                continue;
            }
            const bool merged = i0 >= 0 && i1 >= 0 && cells[i0].g == cells[i1].g;
            if (merged) {
                const Cell &cell = cells[i0];
                lv_obj_set_style_bg_color(band, lv_color_hex(p.solid), 0);
                lv_obj_set_style_bg_opa(band, LV_OPA_COVER, 0);
                lv_obj_set_style_border_width(band, 0, 0);
                add_icon(band, cell);
                add_status_dot(band, cell);
                if (current_band) {
                    // The block running now: an accent outline.
                    lv_obj_set_style_border_width(band, 2, 0);
                    lv_obj_set_style_border_color(band, lv_color_hex(p.accent), 0);
                    lv_obj_set_style_border_opa(band, LV_OPA_COVER, 0);
                }
                if (common[d][b]) {
                    lv_obj_t *line = plain(band);
                    lv_obj_set_size(line, LV_PCT(100), 2);
                    lv_obj_align(line, LV_ALIGN_BOTTOM_MID, 0, 0);
                    lv_obj_set_style_bg_color(line, lv_color_hex(p.underline), 0);
                    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
                }
                blocks.push_back({ band, i0 });
                continue;
            }
            // Two half-cells (Option A): left hour then right hour, the seam
            // on the hour line. A free hour is the translucent empty band.
            lv_obj_set_flex_flow(band, LV_FLEX_FLOW_ROW);
            lv_obj_set_style_pad_column(band, kHalfGap, 0);
            const int indices[2] = { i0, i1 };
            for (int half = 0; half < 2; half++) {
                const int idx = indices[half];
                lv_obj_t *cell_box = plain(band);
                lv_obj_set_height(cell_box, LV_PCT(100));
                lv_obj_set_width(cell_box, 0);
                lv_obj_set_flex_grow(cell_box, 1);
                if (idx < 0) {
                    lv_obj_set_style_bg_color(cell_box, lv_color_hex(p.solid), 0);
                    lv_obj_set_style_bg_opa(cell_box, p.empty_opa, 0);
                    continue;
                }
                const Cell &cell = cells[idx];
                lv_obj_set_style_bg_color(cell_box, lv_color_hex(p.solid), 0);
                lv_obj_set_style_bg_opa(cell_box, LV_OPA_COVER, 0);
                add_icon(cell_box, cell);
                add_status_dot(cell_box, cell);
                if (current_band && 6 + b * 2 + half == now_hour) {
                    lv_obj_set_style_border_width(cell_box, 2, 0);
                    lv_obj_set_style_border_color(cell_box, lv_color_hex(p.accent), 0);
                    lv_obj_set_style_border_opa(cell_box, LV_OPA_COVER, 0);
                }
                blocks.push_back({ cell_box, idx });
            }
        }
        if (d < 6) add_rule(body, kBodyHeight);
    }

    if (snapshot_ && !snapshot_->ok) {
        const std::string message =
            snapshot_->error.empty() ? "Planner unavailable" : snapshot_->error;
        lv_obj_t *label = make_label(board_, message.c_str(), body_font(), p.muted);
        lv_obj_set_ignore_layout(label, true);
        lv_obj_center(label);
    }

    lv_obj_update_layout(root_);
    // The board is rebuilt on every snapshot; keep the chrome and the avatar
    // above it so the top bar reads cleanly when it appears.
    if (bar_) lv_obj_move_foreground(bar_);
    if (week_group_) lv_obj_move_foreground(week_group_);
    wake_avatar_.raise();
    for (const BlockRef &ref : blocks) {
        lv_area_t area = {};
        lv_obj_get_coords(ref.obj, &area);
        hits_.push_back({ area.x1, area.y1, area.x2, area.y2, ref.cell });
    }
    update_day_labels();
}

bool PlannerScreen::hit_test(const lv_point_t &point, int *cell_out) const {
    // Walk backwards: the later-drawn block wins when areas touch.
    for (std::size_t i = hits_.size(); i > 0; i--) {
        const HitTarget &hit = hits_[i - 1];
        if (point.x >= hit.x1 && point.x <= hit.x2 && point.y >= hit.y1 &&
            point.y <= hit.y2) {
            if (cell_out) *cell_out = hit.cell;
            return true;
        }
    }
    return false;
}

void PlannerScreen::open_detail(const Cell &cell) {
    close_detail();
    const Palette p = palette_for(settings_shelf_benben(), settings_shelf_dark());
    detail_ = lv_obj_create(root_);
    lv_obj_remove_style_all(detail_);
    lv_obj_set_size(detail_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(detail_, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(detail_, LV_OPA_60, 0);
    lv_obj_set_clickable(detail_, true);
    lv_obj_set_scrollable(detail_, false);
    lv_obj_add_event_fn(detail_, LV_EVENT_CLICKED, [this](lv_event_t *) { close_detail(); });

    lv_obj_t *card = plain(detail_);
    lv_obj_set_size(card, 760, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_hex(p.solid), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_set_style_pad_all(card, 28, 0);
    lv_obj_set_style_pad_row(card, 14, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_center(card);

    // Type row: the activity icon and the type word, with the status dot.
    lv_obj_t *type_row = plain(card);
    lv_obj_set_size(type_row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(type_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(type_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(type_row, 12, 0);
    if (const char *icon = icon_for_type(cell.type)) {
        make_label(type_row, icon, &icon_24, p.text);
    }
    std::string type_text = cell.type.empty() ? "activity" : cell.type;
    make_label(type_row, type_text.c_str(), body_font(), p.muted);
    if (!cell.status.empty()) {
        lv_obj_t *dot = plain(type_row);
        lv_obj_set_size(dot, 10, 10);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(status_color(cell.status)), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        make_label(type_row, cell.status.c_str(), body_font(), p.muted);
    }

    // Title (from the schedule task when the slot had none).
    std::string title = cell.title;
    if (title.empty()) title = cell.slug.empty() ? cell.type : cell.slug;
    if (!title.empty()) {
        lv_obj_t *label = make_label(card, title.c_str(), body_font(), p.text);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
    }

    char time_text[32];
    std::snprintf(time_text, sizeof(time_text), "%02d:00 - %02d:00", cell.s, cell.e);
    make_label(card, time_text, body_font(), p.muted);

    if (!cell.slug.empty()) {
        std::string slug_text = cell.slug;
        if (!cell.url.empty()) slug_text += "  " + cell.url;
        lv_obj_t *label = make_label(card, slug_text.c_str(), body_font(), p.muted);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
    }
}

void PlannerScreen::close_detail() {
    if (detail_) {
        lv_obj_delete(detail_);
        detail_ = nullptr;
    }
}
