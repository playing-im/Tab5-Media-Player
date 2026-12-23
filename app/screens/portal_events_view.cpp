/* SPDX-License-Identifier: MIT */
#include "portal_events_view.hpp"

#include "esp_log.h"
#include "heap_info.hpp"
#include "portal_json.hpp"
#include "portal_palette.hpp"
#include "portal_time.hpp"
#include "portal_ui.hpp"
#include "resources.h"
#include "settings.hpp"
#include "station_client.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cstdio>
#include <cstdlib>

namespace {
constexpr const char *kTAG = "events";
constexpr const char *kDays[7] = { "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN" };
constexpr int kGutterWidth = 96;
constexpr int kColumnWidth = 161;
constexpr int kBandHeights[3] = { 196, 128, 196 };
constexpr int kAllDayHeight = 524;
}  // namespace

void PortalEventsView::build_content() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());

    goal_strip_ = portal_plain(root_);
    lv_obj_set_size(goal_strip_, LV_PCT(100), 64);
    lv_obj_set_pos(goal_strip_, 0, 0);
    lv_obj_set_style_pad_hor(goal_strip_, 24, 0);
    lv_obj_set_style_pad_column(goal_strip_, 12, 0);
    lv_obj_set_flex_flow(goal_strip_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(goal_strip_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    portal_label(goal_strip_, "GOAL", portal_body_font(), p.accent);
    goal_title_ = portal_label(goal_strip_, "", portal_body_font(), p.text);
    // A long goal title must not push the summary off the strip: the title
    // gets a fixed single-line slot with dots, the summary takes the rest.
    lv_obj_set_width(goal_title_, 560);
    lv_obj_set_height(goal_title_, lv_font_get_line_height(portal_body_font()) + 4);
    lv_label_set_long_mode(goal_title_, LV_LABEL_LONG_MODE_DOTS);
    goal_summary_ = portal_label(goal_strip_, "", portal_body_font(), p.muted);
    lv_obj_set_flex_grow(goal_summary_, 1);
    lv_label_set_long_mode(goal_summary_, LV_LABEL_LONG_MODE_DOTS);

    header_row_ = portal_plain(root_);
    lv_obj_set_size(header_row_, LV_PCT(100), 40);
    lv_obj_set_pos(header_row_, 0, 64);
    lv_obj_t *spacer = portal_plain(header_row_);
    lv_obj_set_size(spacer, kGutterWidth, 40);
    lv_obj_t *rule = portal_plain(header_row_);
    lv_obj_set_size(rule, 1, 40);
    lv_obj_set_style_bg_color(rule, lv_color_hex(p.rule), 0);
    lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
    for (int i = 0; i < 7; i++) {
        lv_obj_t *column = portal_plain(header_row_);
        lv_obj_set_size(column, kColumnWidth, 40);
        if (i < 6) {
            lv_obj_set_style_border_color(column, lv_color_hex(p.rule), 0);
            lv_obj_set_style_border_width(column, 1, 0);
            lv_obj_set_style_border_side(column, LV_BORDER_SIDE_RIGHT, 0);
        }
        lv_obj_set_flex_flow(column, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(column, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        day_headers_[i] = portal_label(column, kDays[i], portal_body_font(), p.muted);
    }

    board_ = portal_plain(root_);
    lv_obj_set_pos(board_, 0, 104);
    lv_obj_set_size(board_, LV_PCT(100), 720 - 104);
    lv_obj_set_style_pad_hor(board_, 24, 0);
    lv_obj_set_flex_flow(board_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(board_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    empty_label_ = portal_label(root_, "Loading events...", portal_body_font(), p.muted);
    lv_obj_center(empty_label_);

    rebuild_board();
}

void PortalEventsView::exit_content() {
    generation_.fetch_add(1);
    loading_.store(false);
}

void PortalEventsView::update_week_label() {
    int number = 0;
    if (!week_request_.empty()) {
        number = portal_time::week_number_of(week_request_);
    } else if (snapshot_ && snapshot_->number > 0) {
        number = snapshot_->number;
    }
    char buffer[24];
    if (number > 0) std::snprintf(buffer, sizeof(buffer), "WK %02d", number);
    else std::snprintf(buffer, sizeof(buffer), "WK --");
    set_center_text(buffer);
}

void PortalEventsView::change_week(int delta) {
    int year = 0;
    int week = 0;
    if (!portal_time::parse_week_key(week_request_, year, week)) {
        if (!snapshot_ || snapshot_->number <= 0) return;
        year = snapshot_->year;
        week = snapshot_->number;
    }
    portal_time::step_week(year, week, delta);
    week_request_ = portal_time::week_key(year, week);
    update_week_label();
    show_chrome();
    start_fetch();
}

void PortalEventsView::start_fetch() {
    const uint32_t gen = generation_.fetch_add(1) + 1;
    loading_.store(true);
    auto self = std::static_pointer_cast<PortalEventsView>(shared_from_this());
    const std::string member = settings_shelf_benben() ? "benben" : "hygge";
    auto *context = new FetchContext{ self, gen, week_request_, member };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        fetch_task, "events_fetch", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(fetch_task, "events_fetch", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        loading_.store(false);
    }
}

void PortalEventsView::fetch_task(void *arg) {
    auto run = [](void *arg) {
        auto *context = static_cast<FetchContext *>(arg);
        auto weak = context->weak;
        const uint32_t gen = context->generation;
        const std::string week = context->week;
        const std::string member = context->member;
        delete context;

        auto snapshot = std::make_shared<Snapshot>();
        std::string path = "/events?member=" + member;
        if (!week.empty()) path += "&week=" + week;
        std::string body;
        station::CallStatus status = station::CallStatus::Ok;
        if (station::http_call("GET", path.c_str(), nullptr, &body, &status)) {
            snapshot->ok = portal_json::boolean(body, "ok");
            snapshot->error = portal_json::string(body, "error");
            snapshot->week = portal_json::string(body, "week");
            snapshot->monday = portal_json::string(body, "monday");
            snapshot->today = portal_json::string(body, "today");
            snapshot->number = portal_json::integer(body, "number", 0);
            snapshot->year = portal_json::integer(body, "year", 0);
            snapshot->today_d = portal_json::integer(body, "today_d", -1);
            // `goal` is the only object in the feed with "title"/"summary"
            // keys (cells use "ti"/"s"), so they read straight off the body.
            snapshot->goal_title = portal_json::string(body, "title");
            snapshot->goal_summary = portal_json::string(body, "summary");
            snapshot->dates = portal_json::string_array(body, "dates");
            for (const std::string &row : portal_json::objects(body, "cells")) {
                Cell cell;
                cell.d = portal_json::integer(row, "d", 0);
                cell.b = portal_json::integer(row, "b", 0);
                cell.ad = portal_json::integer(row, "ad", 0);
                cell.type = portal_json::string(row, "t");
                cell.title = portal_json::string(row, "ti");
                cell.summary = portal_json::string(row, "s");
                cell.time = portal_json::string(row, "tm");
                cell.channel = portal_json::string(row, "ch");
                cell.segment = portal_json::string(row, "seg");
                cell.status = portal_json::string(row, "st");
                cell.url = portal_json::string(row, "u");
                snapshot->cells.push_back(std::move(cell));
            }
        } else {
            ESP_LOGW(kTAG, "feed %s failed: %s (int_free=%u)", path.c_str(),
                     station::call_status_name(status), heap_internal_free());
            snapshot->error = "Station unavailable";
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

void PortalEventsView::apply_snapshot(std::shared_ptr<Snapshot> snapshot) {
    snapshot_ = std::move(snapshot);
    if (snapshot_ && snapshot_->number > 0) week_request_.clear();
    update_week_label();
    rebuild_board();
}

void PortalEventsView::draw_cell(lv_obj_t *parent, const Cell *cell, int band, int height) {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    lv_obj_t *obj = portal_plain(parent);
    lv_obj_set_size(obj, kColumnWidth, height);
    if (!cell) {
        lv_obj_set_style_bg_color(obj, lv_color_hex(p.solid), 0);
        lv_obj_set_style_bg_opa(obj, p.empty_opa, 0);
        return;
    }
    cell_values_.push_back(*cell);
    cell_objects_.push_back(obj);
    lv_obj_set_style_bg_color(obj, lv_color_hex(p.solid), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(obj, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(obj, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(obj, 8, 0);
    lv_obj_set_style_pad_row(obj, 4, 0);
    if (const char *icon = portal_icon_for_type(cell->type)) {
        portal_label(obj, icon, &icon_24, p.text);
    }
    if (!cell->title.empty()) {
        lv_obj_t *title = portal_label(obj, cell->title.c_str(), portal_body_font(), p.text);
        lv_obj_set_width(title, kColumnWidth - 16);
        lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_WRAP);
    }
    if (cell->ad) {
        portal_label(obj, "all day", portal_small_font(), p.muted);
    } else {
        std::string meta;
        if (!cell->time.empty()) meta = cell->time;
        if (!cell->channel.empty()) {
            if (!meta.empty()) meta += " · ";
            meta += cell->channel;
        }
        if (!meta.empty()) {
            lv_obj_t *label = portal_label(obj, meta.c_str(), portal_small_font(), p.muted);
            lv_obj_set_width(label, kColumnWidth - 16);
            lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
        }
    }
    (void)band;
}

void PortalEventsView::rebuild_board() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    if (!snapshot_) return;
    lv_obj_clean(board_);
    cell_values_.clear();
    cell_objects_.clear();

    lv_obj_t *gutter = portal_plain(board_);
    lv_obj_set_size(gutter, kGutterWidth, 616);
    lv_obj_set_flex_flow(gutter, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(gutter, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_right(gutter, 12, 0);
    const char *labels[3] = { "AM", "NOON", "PM" };
    for (int band = 0; band < 3; band++) {
        lv_obj_t *label = portal_label(gutter, labels[band], portal_small_font(), p.muted);
        lv_obj_set_height(label, kBandHeights[band]);
    }
    lv_obj_t *rule = portal_plain(board_);
    lv_obj_set_size(rule, 1, 616);
    lv_obj_set_style_bg_color(rule, lv_color_hex(p.rule), 0);
    lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);

    for (int day = 0; day < 7; day++) {
        const Cell *all_day = nullptr;
        for (const Cell &cell : snapshot_->cells) {
            if (cell.d == day && cell.ad) {
                all_day = &cell;
                break;
            }
        }
        lv_obj_t *column = portal_plain(board_);
        lv_obj_set_size(column, kColumnWidth, 616);
        if (day < 6) {
            lv_obj_set_style_border_color(column, lv_color_hex(p.rule), 0);
            lv_obj_set_style_border_width(column, 1, 0);
            lv_obj_set_style_border_side(column, LV_BORDER_SIDE_RIGHT, 0);
        }
        if (snapshot_->today_d == day) {
            lv_obj_set_style_bg_color(column, lv_color_hex(p.today_bg), 0);
            lv_obj_set_style_bg_opa(column, LV_OPA_COVER, 0);
        }
        lv_obj_set_flex_flow(column, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(column, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(column, 4, 0);
        if (all_day) {
            draw_cell(column, all_day, 0, kAllDayHeight);
            continue;
        }
        for (int band = 0; band < 3; band++) {
            const Cell *found = nullptr;
            for (const Cell &cell : snapshot_->cells) {
                if (cell.d == day && cell.b == band) {
                    found = &cell;
                    break;
                }
            }
            draw_cell(column, found, band, kBandHeights[band]);
        }
    }

    lv_label_set_text(goal_title_, snapshot_->goal_title.c_str());
    if (snapshot_->goal_summary.empty() && snapshot_->goal_title.empty()) {
        lv_label_set_text(goal_summary_, "No goal for this month");
    } else {
        lv_label_set_text(goal_summary_, snapshot_->goal_summary.c_str());
    }
    if (!snapshot_->error.empty()) {
        lv_label_set_text(empty_label_, snapshot_->error.c_str());
    } else if (snapshot_->cells.empty()) {
        lv_label_set_text(empty_label_, "Nothing outward-planned this week");
    } else {
        lv_label_set_text(empty_label_, "");
    }
}

bool PortalEventsView::on_tap(const lv_point_t &point) {
    for (size_t i = 0; i < cell_objects_.size() && i < cell_values_.size(); i++) {
        lv_area_t area;
        lv_obj_get_coords(cell_objects_[i], &area);
        if (point.x >= area.x1 && point.x <= area.x2 && point.y >= area.y1 && point.y <= area.y2) {
            const Cell &cell = cell_values_[i];
            std::vector<DetailLine> lines;
            if (!cell.summary.empty()) lines.push_back({ cell.summary, true });
            std::string when = cell.time;
            if (!cell.channel.empty()) {
                if (!when.empty()) when += " · ";
                when += cell.channel;
            }
            if (!when.empty()) lines.push_back({ when, true });
            if (!cell.segment.empty()) lines.push_back({ cell.segment, true });
            if (!cell.url.empty()) lines.push_back({ cell.url, true });
            if (cell.ad) lines.push_back({ "All day", true });
            open_detail(cell.type, cell.title.empty() ? cell.type : cell.title, lines, cell.status);
            return true;
        }
    }
    return false;
}
