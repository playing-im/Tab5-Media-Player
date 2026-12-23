/* SPDX-License-Identifier: MIT */
#include "portal_schedule_view.hpp"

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
constexpr const char *kTAG = "schedule";
constexpr const char *kDays[7] = { "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN" };
constexpr int kRowHeight = 92;
}  // namespace

int PortalScheduleView::minutes_of(const std::string &hhmm) {
    if (hhmm.size() < 4) return -1;
    const int colon = static_cast<int>(hhmm.find(':'));
    if (colon <= 0) return -1;
    return std::atoi(hhmm.c_str()) * 60 + std::atoi(hhmm.c_str() + colon + 1);
}

void PortalScheduleView::build_content() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());

    week_strip_ = portal_plain(root_);
    lv_obj_set_size(week_strip_, LV_PCT(100), 76);
    lv_obj_set_pos(week_strip_, 0, 0);
    lv_obj_set_style_pad_hor(week_strip_, 24, 0);
    lv_obj_set_style_pad_column(week_strip_, 8, 0);
    lv_obj_set_flex_flow(week_strip_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(week_strip_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    for (int i = 0; i < 7; i++) {
        lv_obj_t *chip = portal_plain(week_strip_);
        lv_obj_set_flex_grow(chip, 1);
        lv_obj_set_height(chip, 60);
        lv_obj_set_style_radius(chip, 8, 0);
        lv_obj_set_style_border_width(chip, 1, 0);
        lv_obj_set_style_border_color(chip, lv_color_hex(p.rule), 0);
        lv_obj_set_flex_flow(chip, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(chip, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_clickable(chip, true);
        lv_obj_add_event_fn(chip, LV_EVENT_CLICKED, [this, i](lv_event_t *) { select_day(i); });
        day_chips_[i] = chip;
        day_chip_weekday_[i] = portal_label(chip, kDays[i], portal_body_font(), p.muted);
        lv_obj_set_style_text_font(day_chip_weekday_[i], portal_small_font(), 0);
        day_chip_date_[i] = portal_label(chip, "--", portal_body_font(), p.text);
    }

    header_ = portal_plain(root_);
    lv_obj_set_size(header_, LV_PCT(100), 40);
    lv_obj_set_pos(header_, 0, 80);
    lv_obj_set_style_pad_hor(header_, 24, 0);
    lv_obj_set_style_border_color(header_, lv_color_hex(p.solid), 0);
    lv_obj_set_style_border_width(header_, 1, 0);
    lv_obj_set_style_border_side(header_, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_flex_flow(header_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_t *time_head = portal_label(header_, "TIME", portal_body_font(), p.muted);
    lv_obj_set_width(time_head, 230);
    portal_label(header_, "TASK", portal_body_font(), p.muted);
    lv_obj_t *status_head = portal_label(header_, "STATUS", portal_body_font(), p.muted);
    lv_obj_set_width(status_head, 160);
    lv_obj_set_style_text_align(status_head, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_flex_grow(status_head, 1);

    rows_container_ = portal_plain(root_);
    lv_obj_set_pos(rows_container_, 0, 124);
    lv_obj_set_size(rows_container_, LV_PCT(100), 720 - 124);
    lv_obj_set_style_pad_hor(rows_container_, 24, 0);
    lv_obj_set_flex_flow(rows_container_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(rows_container_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    empty_label_ = portal_label(root_, "Loading schedule...", portal_body_font(), p.muted);
    lv_obj_center(empty_label_);
}

void PortalScheduleView::enter_content() {
    start_fetch();
}

void PortalScheduleView::exit_content() {
    generation_.fetch_add(1);
    loading_.store(false);
}

void PortalScheduleView::select_day(int index) {
    if (index < 0 || index > 6 || index == day_index_) return;
    day_index_ = index;
    update_center();
    rebuild();
    show_chrome();
}

void PortalScheduleView::change_day(int delta) {
    if (day_index_ < 0) day_index_ = snapshot_ && snapshot_->today_d >= 0 ? snapshot_->today_d : 0;
    int next = day_index_ + delta;
    if (next < 0) {
        day_index_ = 6;
        change_week(-1);
        return;
    }
    if (next > 6) {
        day_index_ = 0;
        change_week(1);
        return;
    }
    day_index_ = next;
    update_center();
    rebuild();
}

void PortalScheduleView::change_week(int delta) {
    int year = 0;
    int week = 0;
    if (!portal_time::parse_week_key(week_request_, year, week)) {
        if (!snapshot_ || snapshot_->number <= 0) return;
        year = snapshot_->year;
        week = snapshot_->number;
    }
    portal_time::step_week(year, week, delta);
    week_request_ = portal_time::week_key(year, week);
    show_chrome();
    start_fetch();
}

void PortalScheduleView::update_center() {
    if (snapshot_ && day_index_ >= 0 && day_index_ < static_cast<int>(snapshot_->dates.size())) {
        set_center_text(snapshot_->dates[day_index_]);
    } else {
        set_center_text(" ");
    }
}

void PortalScheduleView::start_fetch() {
    const uint32_t gen = generation_.fetch_add(1) + 1;
    loading_.store(true);
    auto self = std::static_pointer_cast<PortalScheduleView>(shared_from_this());
    const std::string member = settings_shelf_benben() ? "benben" : "hygge";
    auto *context = new FetchContext{ self, gen, week_request_, member };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        fetch_task, "schedule_fetch", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(fetch_task, "schedule_fetch", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        loading_.store(false);
    }
}

void PortalScheduleView::fetch_task(void *arg) {
    auto run = [](void *arg) {
        auto *context = static_cast<FetchContext *>(arg);
        auto weak = context->weak;
        const uint32_t gen = context->generation;
        const std::string week = context->week;
        const std::string member = context->member;
        delete context;

        auto snapshot = std::make_shared<Snapshot>();
        std::string path = "/schedule?member=" + member;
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
            snapshot->minute = portal_json::integer(body, "minute", -1);
            snapshot->dates = portal_json::string_array(body, "dates");
            for (const std::string &row : portal_json::objects(body, "rows")) {
                Row item;
                item.d = portal_json::integer(row, "d", 0);
                item.date = portal_json::string(row, "date");
                item.start = portal_json::string(row, "s");
                item.end = portal_json::string(row, "e");
                item.type = portal_json::string(row, "t");
                item.title = portal_json::string(row, "ti");
                item.slug = portal_json::string(row, "p");
                item.url = portal_json::string(row, "u");
                item.status = portal_json::string(row, "st");
                item.completed = portal_json::integer(row, "c", 0);
                snapshot->rows.push_back(std::move(item));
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

void PortalScheduleView::apply_snapshot(std::shared_ptr<Snapshot> snapshot) {
    snapshot_ = std::move(snapshot);
    if (snapshot_ && snapshot_->ok && snapshot_->number > 0) {
        week_request_.clear();
        if (day_index_ < 0) {
            day_index_ = snapshot_->today_d >= 0 ? snapshot_->today_d : 0;
        }
    }
    update_center();
    rebuild();
}

bool PortalScheduleView::is_current(const Row &row) const {
    if (!snapshot_ || snapshot_->minute < 0) return false;
    if (row.date != snapshot_->today) return false;
    const int start = minutes_of(row.start);
    const int end = minutes_of(row.end);
    if (start < 0 || end <= start) return false;
    return snapshot_->minute >= start && snapshot_->minute < end;
}

void PortalScheduleView::rebuild() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    if (!snapshot_) {
        lv_label_set_text(empty_label_, "Loading schedule...");
        return;
    }
    update_center();
    for (int i = 0; i < 7; i++) {
        if (day_chip_weekday_[i]) {
            lv_label_set_text(day_chip_weekday_[i], kDays[i]);
            lv_obj_set_style_text_color(day_chip_weekday_[i],
                                        lv_color_hex(snapshot_->today_d == i ? p.accent : p.muted), 0);
        }
        if (day_chip_date_[i] && i < static_cast<int>(snapshot_->dates.size())) {
            const std::string &date = snapshot_->dates[i];
            lv_label_set_text(day_chip_date_[i], date.substr(date.size() > 2 ? date.size() - 2 : 0).c_str());
        }
        if (day_chips_[i]) {
            const bool selected = i == day_index_;
            const bool today = snapshot_->today_d == i;
            lv_obj_set_style_bg_color(day_chips_[i],
                                      lv_color_hex(today ? p.today_bg : (selected ? p.solid : p.bg)), 0);
            lv_obj_set_style_bg_opa(day_chips_[i], today || selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_color(day_chips_[i],
                                          lv_color_hex(selected ? p.accent : p.rule), 0);
        }
    }

    lv_obj_clean(rows_container_);
    visible_rows_.clear();
    row_objects_.clear();
    for (const Row &row : snapshot_->rows) {
        if (row.d == day_index_) visible_rows_.push_back(row);
    }
    // A busy day (e.g. 8 rows) must fit the 596 px table: compact the rows
    // to fit instead of clipping the last ones off the panel.
    int row_height = kRowHeight;
    if (!visible_rows_.empty()) {
        const int fit = (720 - 124) / static_cast<int>(visible_rows_.size());
        if (fit < row_height) row_height = fit < 62 ? 62 : fit;
    }
    for (const Row &row : visible_rows_) {
        const bool current = is_current(row);
        const bool done = row.completed != 0;

        lv_obj_t *container = portal_plain(rows_container_);
        lv_obj_set_size(container, LV_PCT(100), row_height);
        lv_obj_set_style_border_color(container, lv_color_hex(p.solid), 0);
        lv_obj_set_style_border_width(container, 1, 0);
        lv_obj_set_style_border_side(container, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_flex_flow(container, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(container, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(container, 12, 0);
        if (current) {
            lv_obj_set_style_bg_color(container, lv_color_hex(p.today_bg), 0);
            lv_obj_set_style_bg_opa(container, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(container, lv_color_hex(p.accent), 0);
            lv_obj_set_style_border_width(container, 4, 0);
            lv_obj_set_style_border_side(
                container,
                static_cast<lv_border_side_t>(LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_BOTTOM), 0);
        }
        if (done) lv_obj_set_style_opa(container, LV_OPA_50, 0);
        row_objects_.push_back(container);

        std::string time_text = row.start + " – " + row.end;
        lv_obj_t *time_label = portal_label(container, time_text.c_str(), portal_body_font(),
                                            current ? p.accent : p.muted);
        lv_obj_set_width(time_label, 230);

        if (const char *icon = portal_icon_for_type(row.type)) {
            lv_obj_t *icon_label = portal_label(container, icon, &icon_24, p.text);
            lv_obj_set_width(icon_label, 36);
        }

        lv_obj_t *title = portal_label(container, row.title.c_str(), portal_body_font(), p.text);
        lv_obj_set_flex_grow(title, 1);
        lv_obj_set_height(title, lv_font_get_line_height(portal_body_font()) + 4);
        lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
        if (done) lv_obj_set_style_text_decor(title, LV_TEXT_DECOR_STRIKETHROUGH, 0);

        if (current) {
            lv_obj_t *now = portal_label(container, "NOW", portal_body_font(), p.accent);
            lv_obj_set_style_border_color(now, lv_color_hex(p.accent), 0);
            lv_obj_set_style_border_width(now, 1, 0);
            lv_obj_set_style_radius(now, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_pad_hor(now, 12, 0);
            lv_obj_set_style_pad_ver(now, 4, 0);
        } else if (done) {
            portal_label(container, "✓ done", portal_body_font(), p.muted);
        } else if (!row.status.empty()) {
            lv_obj_t *dot = portal_plain(container);
            lv_obj_set_size(dot, 10, 10);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(dot, lv_color_hex(portal_status_color(row.status)), 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
            portal_label(container, row.status.c_str(), portal_body_font(), p.muted);
        } else {
            portal_label(container, "○ planned", portal_body_font(), p.muted);
        }
    }

    if (!snapshot_->error.empty()) {
        lv_label_set_text(empty_label_, snapshot_->error.c_str());
    } else if (visible_rows_.empty()) {
        lv_label_set_text(empty_label_, "No tasks scheduled");
    } else {
        lv_label_set_text(empty_label_, "");
    }
}

bool PortalScheduleView::on_tap(const lv_point_t &point) {
    for (size_t i = 0; i < row_objects_.size() && i < visible_rows_.size(); i++) {
        lv_area_t area;
        lv_obj_get_coords(row_objects_[i], &area);
        if (point.x >= area.x1 && point.x <= area.x2 && point.y >= area.y1 && point.y <= area.y2) {
            const Row &row = visible_rows_[i];
            std::vector<DetailLine> lines;
            lines.push_back({ row.start + " – " + row.end + "  ·  " + row.date, true });
            if (!row.slug.empty()) lines.push_back({ row.slug, true });
            if (!row.url.empty()) lines.push_back({ row.url, true });
            lines.push_back({ row.completed ? "Completed" : "Not completed", true });
            if (is_current(row)) lines.push_back({ "Running now", false });
            open_detail(row.type, row.title, lines, row.status);
            return true;
        }
    }
    return false;
}
