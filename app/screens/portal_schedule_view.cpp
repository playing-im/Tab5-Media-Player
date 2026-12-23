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

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace {
constexpr const char *kTAG = "schedule";
constexpr const char *kDays[7] = { "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN" };
constexpr int kDayHeaderHeight = 45;
constexpr int kTableHeaderHeight = 44;
constexpr int kRowsTop = kDayHeaderHeight + kTableHeaderHeight;
constexpr int kViewportHeight = 720 - kRowsTop;
constexpr int kRowHeight = 92;
constexpr int kPadHor = 24;
constexpr int kGutterWidth = 96;
constexpr int kTimeWidth = 230;
constexpr int kIconSlot = 36;
constexpr int kStatusWidth = 160;
}  // namespace

int PortalScheduleView::minutes_of(const std::string &hhmm) {
    if (hhmm.size() < 4) return -1;
    const int colon = static_cast<int>(hhmm.find(':'));
    if (colon <= 0) return -1;
    return std::atoi(hhmm.c_str()) * 60 + std::atoi(hhmm.c_str() + colon + 1);
}

void PortalScheduleView::build_content() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());

    // Day header: identical geometry to the Planner board's day header row
    // ([gutter 96][1 px rule][7 equal day columns]) — weekday only, today
    // tinted, the selected day underlined.
    day_header_ = portal_plain(root_);
    lv_obj_set_size(day_header_, LV_PCT(100), kDayHeaderHeight);
    lv_obj_set_pos(day_header_, 0, 0);
    lv_obj_set_style_pad_hor(day_header_, kPadHor, 0);
    lv_obj_set_flex_flow(day_header_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(day_header_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_t *spacer = portal_plain(day_header_);
    lv_obj_set_size(spacer, kGutterWidth, 1);
    lv_obj_t *day_rule = portal_plain(day_header_);
    lv_obj_set_size(day_rule, 1, kDayHeaderHeight);
    lv_obj_set_style_bg_color(day_rule, lv_color_hex(p.rule), 0);
    lv_obj_set_style_bg_opa(day_rule, LV_OPA_COVER, 0);
    for (int i = 0; i < 7; i++) {
        lv_obj_t *cell = portal_plain(day_header_);
        lv_obj_set_size(cell, 0, kDayHeaderHeight);
        lv_obj_set_flex_grow(cell, 1);
        lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        day_cells_[i] = cell;
        day_labels_[i] = portal_label(cell, kDays[i], portal_body_font(), p.muted);
        lv_obj_t *underline = portal_plain(cell);
        lv_obj_set_ignore_layout(underline, true);
        lv_obj_set_size(underline, 40, 3);
        lv_obj_set_style_radius(underline, 2, 0);
        lv_obj_set_style_bg_color(underline, lv_color_hex(p.accent), 0);
        lv_obj_set_style_bg_opa(underline, LV_OPA_TRANSP, 0);
        lv_obj_align(underline, LV_ALIGN_BOTTOM_MID, 0, 0);
        day_underlines_[i] = underline;
        if (i < 6) {
            lv_obj_t *rule = portal_plain(day_header_);
            lv_obj_set_size(rule, 1, kDayHeaderHeight);
            lv_obj_set_style_bg_color(rule, lv_color_hex(p.rule), 0);
            lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
        }
    }

    // Icon-only column header: clock = time, list = task, check = status.
    header_ = portal_plain(root_);
    lv_obj_set_size(header_, LV_PCT(100), kTableHeaderHeight);
    lv_obj_set_pos(header_, 0, kDayHeaderHeight);
    lv_obj_set_style_pad_hor(header_, kPadHor, 0);
    lv_obj_set_style_pad_column(header_, 12, 0);
    lv_obj_set_style_border_color(header_, lv_color_hex(p.solid), 0);
    lv_obj_set_style_border_width(header_, 1, 0);
    lv_obj_set_style_border_side(header_, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_flex_flow(header_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_t *time_head = portal_label(header_, TABLER_CLOCK, &icon_24, p.muted);
    lv_obj_set_width(time_head, kTimeWidth);
    lv_obj_t *icon_spacer = portal_plain(header_);
    lv_obj_set_size(icon_spacer, kIconSlot, 1);
    lv_obj_t *task_head = portal_label(header_, TABLER_LIST_DETAILS, &icon_24, p.muted);
    lv_obj_set_flex_grow(task_head, 1);
    lv_obj_t *status_head = portal_label(header_, TABLER_CIRCLE_CHECK, &icon_24, p.muted);
    lv_obj_set_width(status_head, kStatusWidth);
    lv_obj_set_style_text_align(status_head, LV_TEXT_ALIGN_RIGHT, 0);

    rows_clip_ = portal_plain(root_);
    lv_obj_set_size(rows_clip_, LV_PCT(100), kViewportHeight);
    lv_obj_set_pos(rows_clip_, 0, kRowsTop);

    rows_container_ = portal_plain(rows_clip_);
    lv_obj_set_size(rows_container_, LV_PCT(100), 0);
    lv_obj_set_pos(rows_container_, 0, 0);
    lv_obj_set_style_pad_hor(rows_container_, kPadHor, 0);
    lv_obj_set_flex_flow(rows_container_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(rows_container_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);

    scroll_thumb_ = portal_plain(root_);
    lv_obj_set_size(scroll_thumb_, 4, 40);
    lv_obj_set_style_radius(scroll_thumb_, 2, 0);
    lv_obj_set_style_bg_color(scroll_thumb_, lv_color_hex(p.muted), 0);
    lv_obj_set_style_bg_opa(scroll_thumb_, LV_OPA_40, 0);
    lv_obj_set_pos(scroll_thumb_, 1270, kRowsTop);
    lv_obj_set_hidden(scroll_thumb_, true);

    empty_label_ = portal_label(root_, "Loading schedule...", portal_body_font(), p.muted);
    lv_obj_center(empty_label_);
}

void PortalScheduleView::enter_content() {
    reset_scroll();
    start_fetch();
}

void PortalScheduleView::exit_content() {
    generation_.fetch_add(1);
    loading_.store(false);
}

void PortalScheduleView::select_day(int index) {
    if (index < 0 || index > 6 || index == day_index_) return;
    day_index_ = index;
    scroll_offset_ = 0;
    update_day_header();
    rebuild();
}

void PortalScheduleView::change_day(int delta) {
    if (day_index_ < 0) day_index_ = snapshot_ && snapshot_->today_d >= 0 ? snapshot_->today_d : 0;
    int next = day_index_ + delta;
    if (next < 0) {
        day_index_ = 6;
        scroll_offset_ = 0;
        change_week(-1);
        return;
    }
    if (next > 6) {
        day_index_ = 0;
        scroll_offset_ = 0;
        change_week(1);
        return;
    }
    day_index_ = next;
    scroll_offset_ = 0;
    update_day_header();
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
    scroll_offset_ = 0;
    update_week_label();
    show_chrome();
    start_fetch();
}

void PortalScheduleView::update_week_label() {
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
    const int before_day = day_index_;
    if (snapshot_ && snapshot_->ok && snapshot_->number > 0) {
        week_request_.clear();
        if (day_index_ < 0) {
            day_index_ = snapshot_->today_d >= 0 ? snapshot_->today_d : 0;
        }
    }
    if (day_index_ != before_day) scroll_offset_ = 0;
    update_week_label();
    update_day_header();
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

void PortalScheduleView::update_day_header() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    for (int i = 0; i < 7; i++) {
        if (!day_cells_[i] || !day_labels_[i]) continue;
        const bool today = snapshot_ && snapshot_->today_d == i;
        const bool selected = i == day_index_;
        lv_obj_set_style_bg_color(day_cells_[i],
                                  lv_color_hex(today ? p.today_bg : p.solid), 0);
        lv_obj_set_style_bg_opa(day_cells_[i],
                                (today || selected) ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(day_labels_[i],
                                    lv_color_hex(today ? p.accent
                                                       : (selected ? p.text : p.muted)),
                                    0);
        if (day_underlines_[i]) {
            lv_obj_set_style_bg_opa(day_underlines_[i],
                                    selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
    }
}

void PortalScheduleView::reset_scroll() {
    scroll_offset_ = 0;
    if (rows_container_) lv_obj_set_y(rows_container_, 0);
    update_scrollbar();
}

void PortalScheduleView::apply_scroll(int offset) {
    if (offset > 0) offset = 0;
    if (offset < scroll_min_) offset = scroll_min_;
    scroll_offset_ = offset;
    if (rows_container_) lv_obj_set_y(rows_container_, scroll_offset_);
    update_scrollbar();
}

void PortalScheduleView::update_scrollbar() {
    if (!scroll_thumb_) return;
    if (content_height_ <= kViewportHeight) {
        lv_obj_set_hidden(scroll_thumb_, true);
        return;
    }
    lv_obj_set_hidden(scroll_thumb_, false);
    int thumb_h = kViewportHeight * kViewportHeight / content_height_;
    if (thumb_h < 40) thumb_h = 40;
    if (thumb_h > kViewportHeight) thumb_h = kViewportHeight;
    const int range = content_height_ - kViewportHeight;
    const int travel = kViewportHeight - thumb_h;
    const int pos = range > 0 ? static_cast<int>((long)(-scroll_offset_) * travel / range) : 0;
    lv_obj_set_size(scroll_thumb_, 4, thumb_h);
    lv_obj_set_pos(scroll_thumb_, 1270, kRowsTop + pos);
}

bool PortalScheduleView::begin_vertical_drag(const lv_point_t &press, const lv_point_t &point) {
    if (scroll_min_ >= 0) return false;
    const int32_t dy = point.y - press.y;
    // At the top a downward drag is the shelf-back swipe, not a scroll.
    if (dy > 0 && scroll_offset_ >= 0) return false;
    drag_last_y_ = press.y;
    return true;
}

void PortalScheduleView::on_vertical_drag(const lv_point_t &point) {
    const int delta = point.y - drag_last_y_;
    drag_last_y_ = point.y;
    apply_scroll(scroll_offset_ + delta);
}

void PortalScheduleView::rebuild() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    if (!snapshot_) {
        lv_label_set_text(empty_label_, "Loading schedule...");
        return;
    }
    update_week_label();
    update_day_header();

    lv_obj_clean(rows_container_);
    visible_rows_.clear();
    row_objects_.clear();

    std::vector<Row> current_rows;
    std::vector<Row> other_rows;
    for (const Row &row : snapshot_->rows) {
        if (row.d != day_index_) continue;
        if (is_current(row)) current_rows.push_back(row);
        else other_rows.push_back(row);
    }
    // Multiple tasks running at once are a special case: group them together
    // at the top, then keep the rest in feed order.
    visible_rows_.insert(visible_rows_.end(), current_rows.begin(), current_rows.end());
    visible_rows_.insert(visible_rows_.end(), other_rows.begin(), other_rows.end());

    content_height_ = static_cast<int>(visible_rows_.size()) * kRowHeight;
    scroll_min_ = std::min(0, kViewportHeight - content_height_);
    if (scroll_offset_ < scroll_min_) scroll_offset_ = scroll_min_;
    if (scroll_offset_ > 0) scroll_offset_ = 0;
    lv_obj_set_size(rows_container_, LV_PCT(100), content_height_);
    lv_obj_set_y(rows_container_, scroll_offset_);

    for (const Row &row : visible_rows_) {
        const bool current = is_current(row);
        const bool done = row.completed != 0;

        lv_obj_t *container = portal_plain(rows_container_);
        lv_obj_set_size(container, LV_PCT(100), kRowHeight);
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
            lv_obj_t *bar = portal_plain(container);
            lv_obj_set_ignore_layout(bar, true);
            lv_obj_set_size(bar, 4, kRowHeight);
            lv_obj_set_pos(bar, 0, 0);
            lv_obj_set_style_bg_color(bar, lv_color_hex(p.accent), 0);
            lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        }
        if (done) lv_obj_set_style_opa(container, LV_OPA_50, 0);
        row_objects_.push_back(container);

        std::string time_text = row.start + " – " + row.end;
        lv_obj_t *time_label = portal_label(container, time_text.c_str(), portal_body_font(),
                                            current ? p.accent : p.muted);
        lv_obj_set_width(time_label, kTimeWidth);

        if (const char *icon = portal_icon_for_type(row.type)) {
            lv_obj_t *icon_label = portal_label(container, icon, &icon_24, p.text);
            lv_obj_set_width(icon_label, kIconSlot);
            lv_obj_set_style_text_align(icon_label, LV_TEXT_ALIGN_CENTER, 0);
        } else {
            lv_obj_t *icon_spacer = portal_plain(container);
            lv_obj_set_size(icon_spacer, kIconSlot, 1);
        }

        lv_obj_t *title = portal_label(container, row.title.c_str(), portal_body_font(), p.text);
        lv_obj_set_flex_grow(title, 1);
        lv_obj_set_height(title, lv_font_get_line_height(portal_body_font()) + 4);
        lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
        if (done) lv_obj_set_style_text_decor(title, LV_TEXT_DECOR_STRIKETHROUGH, 0);

        // Status column: no NOW pill (the row highlight already says running).
        lv_obj_t *status_box = portal_plain(container);
        lv_obj_set_width(status_box, kStatusWidth);
        lv_obj_set_flex_flow(status_box, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(status_box, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(status_box, 8, 0);
        if (done) {
            portal_label(status_box, TABLER_CIRCLE_CHECK, &icon_24, p.muted);
            portal_label(status_box, "done", portal_body_font(), p.muted);
        } else if (!row.status.empty()) {
            lv_obj_t *dot = portal_plain(status_box);
            lv_obj_set_size(dot, 10, 10);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(dot, lv_color_hex(portal_status_color(row.status)), 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
            portal_label(status_box, row.status.c_str(), portal_body_font(), p.muted);
        } else {
            portal_label(status_box, "○ planned", portal_body_font(), p.muted);
        }
    }
    update_scrollbar();

    if (!snapshot_->error.empty()) {
        lv_label_set_text(empty_label_, snapshot_->error.c_str());
    } else if (visible_rows_.empty()) {
        lv_label_set_text(empty_label_, "No tasks scheduled");
    } else {
        lv_label_set_text(empty_label_, "");
    }
}

bool PortalScheduleView::on_tap(const lv_point_t &point) {
    for (int i = 0; i < 7; i++) {
        if (!day_cells_[i]) continue;
        lv_area_t area;
        lv_obj_get_coords(day_cells_[i], &area);
        if (point.x >= area.x1 && point.x <= area.x2 && point.y >= area.y1 &&
            point.y <= area.y2) {
            select_day(i);
            return true;
        }
    }
    if (rows_clip_) {
        lv_area_t clip;
        lv_obj_get_coords(rows_clip_, &clip);
        if (point.y < clip.y1 || point.y > clip.y2) return false;
    }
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
