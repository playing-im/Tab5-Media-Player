/* SPDX-License-Identifier: MIT */
#include "backlog_screen.hpp"

#include "esp_log.h"
#include "heap_info.hpp"
#include "portal_json.hpp"
#include "portal_palette.hpp"
#include "portal_ui.hpp"
#include "resources.h"
#include "settings.hpp"
#include "station_client.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {
constexpr const char *kTAG = "backlog";
constexpr int kPadHor = 24;
constexpr int kHeaderHeight = 64;
constexpr int kRowsTop = kHeaderHeight;
constexpr int kViewportHeight = 720 - kRowsTop;
constexpr int kRowHeight = 78;
constexpr int kRankWidth = 64;
constexpr int kStatusWidth = 170;
constexpr int kDateWidth = 160;
}  // namespace

void BacklogScreen::build_content() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    // Project names are longer than the Planner's WK NN label.
    if (center_label_) lv_obj_set_width(center_label_, 320);

    header_ = portal_plain(root_);
    lv_obj_set_size(header_, LV_PCT(100), kHeaderHeight);
    lv_obj_set_pos(header_, 0, 0);
    lv_obj_set_style_pad_hor(header_, kPadHor, 0);
    lv_obj_set_style_pad_column(header_, 12, 0);
    lv_obj_set_style_border_color(header_, lv_color_hex(p.solid), 0);
    lv_obj_set_style_border_width(header_, 1, 0);
    lv_obj_set_style_border_side(header_, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_flex_flow(header_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header_, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    header_title_ = portal_label(header_, "Backlog", portal_body_font(), p.text);
    header_meta_ = portal_label(header_, "", portal_small_font(), p.muted);
    lv_obj_set_flex_grow(header_meta_, 1);
    lv_obj_set_style_text_align(header_meta_, LV_TEXT_ALIGN_RIGHT, 0);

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

    footer_ = portal_label(root_, "Tap a row for detail · swipe ←/→ project · swipe ↓ shelf",
                           portal_small_font(), p.muted);
    lv_obj_set_pos(footer_, kPadHor, 692);
    lv_obj_set_hidden(footer_, true);

    empty_label_ = portal_label(root_, "Loading backlog...", portal_body_font(), p.muted);
    lv_obj_center(empty_label_);
}

void BacklogScreen::enter_content() {
    reset_scroll();
    start_fetch(project_request_);
}

void BacklogScreen::exit_content() {
    generation_.fetch_add(1);
    loading_.store(false);
}

void BacklogScreen::start_fetch(const std::string &project) {
    const uint32_t gen = generation_.fetch_add(1) + 1;
    loading_.store(true);
    auto self = std::static_pointer_cast<BacklogScreen>(shared_from_this());
    auto *context = new FetchContext{ self, gen, project };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        fetch_task, "backlog_fetch", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(fetch_task, "backlog_fetch", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        loading_.store(false);
    }
}

void BacklogScreen::fetch_task(void *arg) {
    auto run = [](void *arg) {
        auto *context = static_cast<FetchContext *>(arg);
        auto weak = context->weak;
        const uint32_t gen = context->generation;
        const std::string project = context->project;
        delete context;

        auto snapshot = std::make_shared<Snapshot>();
        std::string path = "/backlog";
        if (!project.empty()) path += "?project=" + project;
        std::string body;
        station::CallStatus status = station::CallStatus::Ok;
        if (station::http_call("GET", path.c_str(), nullptr, &body, &status)) {
            snapshot->ok = portal_json::boolean(body, "ok");
            snapshot->error = portal_json::string(body, "error");
            snapshot->today = portal_json::string(body, "today");
            snapshot->project = portal_json::string(body, "project");
            for (const std::string &item : portal_json::objects(body, "projects")) {
                Project entry;
                entry.name = portal_json::string(item, "n");
                entry.count = portal_json::integer(item, "c", 0);
                entry.overdue = portal_json::integer(item, "o", 0);
                entry.unscheduled = portal_json::integer(item, "u", 0);
                entry.scheduled = portal_json::integer(item, "s", 0);
                entry.parked = portal_json::integer(item, "pk", 0);
                snapshot->projects.push_back(std::move(entry));
            }
            for (const std::string &item : portal_json::objects(body, "rows")) {
                Row row;
                row.rank = portal_json::integer(item, "r", 0);
                row.title = portal_json::string(item, "t");
                row.slug = portal_json::string(item, "s");
                row.status = portal_json::string(item, "st");
                row.date = portal_json::string(item, "d");
                row.overdue = portal_json::integer(item, "ov", 0);
                row.questions = portal_json::integer(item, "q", 0);
                row.priority = portal_json::integer(item, "pr", 0);
                row.done = portal_json::integer(item, "dk", 0);
                row.total = portal_json::integer(item, "tk", 0);
                row.failed = portal_json::integer(item, "fe", 0);
                snapshot->rows.push_back(std::move(row));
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

void BacklogScreen::apply_snapshot(std::shared_ptr<Snapshot> snapshot) {
    snapshot_ = std::move(snapshot);
    if (snapshot_ && snapshot_->ok && !snapshot_->project.empty()) {
        project_request_ = snapshot_->project;
    }
    scroll_offset_ = 0;
    if (rows_container_) lv_obj_set_y(rows_container_, 0);
    update_header();
    rebuild();
}

void BacklogScreen::update_header() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    if (snapshot_ && snapshot_->ok) {
        set_center_text(snapshot_->project);
        lv_label_set_text(header_title_, snapshot_->project.empty()
                                             ? "Backlog"
                                             : snapshot_->project.c_str());
        char meta[96];
        const Project *current = nullptr;
        for (const Project &entry : snapshot_->projects) {
            if (entry.name == snapshot_->project) {
                current = &entry;
                break;
            }
        }
        if (current) {
            std::snprintf(meta, sizeof(meta), "%d open · %d overdue · %d dateless",
                          current->count, current->overdue, current->unscheduled);
        } else {
            meta[0] = '\0';
        }
        lv_label_set_text(header_meta_, meta);
        lv_obj_set_style_text_color(header_title_, lv_color_hex(p.text), 0);
    } else {
        set_center_text(project_request_.empty() ? "Backlog" : project_request_);
        lv_label_set_text(header_title_, "Backlog");
        lv_label_set_text(header_meta_, "");
    }
}

void BacklogScreen::reset_scroll() {
    scroll_offset_ = 0;
    if (rows_container_) lv_obj_set_y(rows_container_, 0);
    update_scrollbar();
}

void BacklogScreen::apply_scroll(int offset) {
    if (offset > 0) offset = 0;
    if (offset < scroll_min_) offset = scroll_min_;
    scroll_offset_ = offset;
    if (rows_container_) lv_obj_set_y(rows_container_, scroll_offset_);
    update_scrollbar();
}

void BacklogScreen::update_scrollbar() {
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

bool BacklogScreen::begin_vertical_drag(const lv_point_t &press, const lv_point_t &point) {
    if (scroll_min_ >= 0) return false;
    const int32_t dy = point.y - press.y;
    if (dy > 0 && scroll_offset_ >= 0) return false;
    drag_last_y_ = press.y;
    return true;
}

void BacklogScreen::on_vertical_drag(const lv_point_t &point) {
    const int delta = point.y - drag_last_y_;
    drag_last_y_ = point.y;
    apply_scroll(scroll_offset_ + delta);
}

void BacklogScreen::rebuild() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());
    lv_obj_clean(rows_container_);
    row_objects_.clear();
    content_height_ = 0;

    if (!snapshot_) {
        lv_label_set_text(empty_label_, "Loading backlog...");
        lv_obj_set_hidden(empty_label_, false);
        lv_obj_set_hidden(footer_, true);
        update_scrollbar();
        return;
    }
    if (!snapshot_->ok) {
        const std::string message =
            snapshot_->error.empty() ? "Backlog unavailable" : snapshot_->error;
        lv_label_set_text(empty_label_, message.c_str());
        lv_obj_set_hidden(empty_label_, false);
        lv_obj_set_hidden(footer_, true);
        update_scrollbar();
        return;
    }

    content_height_ = static_cast<int>(snapshot_->rows.size()) * kRowHeight;
    scroll_min_ = std::min(0, kViewportHeight - content_height_);
    if (scroll_offset_ < scroll_min_) scroll_offset_ = scroll_min_;
    if (scroll_offset_ > 0) scroll_offset_ = 0;
    lv_obj_set_size(rows_container_, LV_PCT(100), content_height_);
    lv_obj_set_y(rows_container_, scroll_offset_);

    for (const Row &row : snapshot_->rows) {
        lv_obj_t *container = portal_plain(rows_container_);
        lv_obj_set_size(container, LV_PCT(100), kRowHeight);
        lv_obj_set_style_border_color(container, lv_color_hex(p.solid), 0);
        lv_obj_set_style_border_width(container, 1, 0);
        lv_obj_set_style_border_side(container, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_flex_flow(container, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(container, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(container, 12, 0);
        row_objects_.push_back(container);

        char rank_text[16];
        if (row.rank > 0) std::snprintf(rank_text, sizeof(rank_text), "P%d", row.rank);
        else std::snprintf(rank_text, sizeof(rank_text), "—");
        lv_obj_t *rank = portal_label(container, rank_text, portal_body_font(),
                                      row.rank > 0 ? p.accent : p.muted);
        lv_obj_set_width(rank, kRankWidth);
        lv_obj_set_style_text_align(rank, LV_TEXT_ALIGN_CENTER, 0);

        lv_obj_t *title = portal_label(container, row.title.c_str(), portal_body_font(), p.text);
        lv_obj_set_flex_grow(title, 1);
        lv_obj_set_height(title, lv_font_get_line_height(portal_body_font()) + 4);
        lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);

        if (row.questions) {
            portal_label(container, "?", portal_body_font(), p.accent);
        }

        lv_obj_t *status_box = portal_plain(container);
        lv_obj_set_width(status_box, kStatusWidth);
        lv_obj_set_flex_flow(status_box, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(status_box, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(status_box, 8, 0);
        lv_obj_t *dot = portal_plain(status_box);
        lv_obj_set_size(dot, 10, 10);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(portal_status_color(row.status)), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        portal_label(status_box, row.status.c_str(), portal_body_font(), p.muted);

        std::string date_text = "Dateless";
        if (!row.date.empty()) {
            date_text = row.date.substr(row.date.size() >= 5 ? row.date.size() - 5 : 0);
            if (row.overdue) date_text += " · overdue";
        }
        lv_obj_t *date = portal_label(container, date_text.c_str(), portal_small_font(),
                                      row.overdue ? 0xF87171 : p.muted);
        lv_obj_set_width(date, kDateWidth);
        lv_obj_set_style_text_align(date, LV_TEXT_ALIGN_RIGHT, 0);
    }
    update_scrollbar();

    if (!snapshot_->error.empty()) {
        lv_label_set_text(empty_label_, snapshot_->error.c_str());
        lv_obj_set_hidden(empty_label_, false);
    } else if (snapshot_->rows.empty()) {
        lv_label_set_text(empty_label_, "No open work in this project");
        lv_obj_set_hidden(empty_label_, false);
    } else {
        lv_label_set_text(empty_label_, "");
        lv_obj_set_hidden(empty_label_, true);
    }
    lv_obj_set_hidden(footer_, !snapshot_ || !snapshot_->ok || snapshot_->rows.empty() ||
                                   scroll_min_ < 0);
}

void BacklogScreen::on_center_step(int delta) {
    if (!snapshot_ || !snapshot_->ok || snapshot_->projects.empty()) return;
    int current = 0;
    for (size_t i = 0; i < snapshot_->projects.size(); i++) {
        if (snapshot_->projects[i].name == snapshot_->project) {
            current = static_cast<int>(i);
            break;
        }
    }
    const int count = static_cast<int>(snapshot_->projects.size());
    int next = (current + delta) % count;
    if (next < 0) next += count;
    const std::string target = snapshot_->projects[next].name;
    project_request_ = target;
    reset_scroll();
    update_header();
    show_chrome();
    start_fetch(target);
}

bool BacklogScreen::on_tap(const lv_point_t &point) {
    if (!rows_clip_) return false;
    lv_area_t clip;
    lv_obj_get_coords(rows_clip_, &clip);
    if (point.y < clip.y1 || point.y > clip.y2) return false;
    for (size_t i = 0; i < row_objects_.size() && i < snapshot_->rows.size(); i++) {
        lv_area_t area;
        lv_obj_get_coords(row_objects_[i], &area);
        if (point.x >= area.x1 && point.x <= area.x2 && point.y >= area.y1 &&
            point.y <= area.y2) {
            const Row &row = snapshot_->rows[i];
            std::vector<DetailLine> lines;
            if (row.rank > 0) {
                lines.push_back({ "P" + std::to_string(row.rank) + " · priority " +
                                      std::to_string(row.priority),
                                  true });
            } else {
                lines.push_back({ "Unpinned — ranked by schedule/freshness", true });
            }
            if (!row.date.empty()) {
                lines.push_back({ "Scheduled " + row.date + (row.overdue ? " (overdue)" : ""), true });
            } else {
                lines.push_back({ "Unscheduled (Dateless)", true });
            }
            if (row.total > 0 || row.done > 0) {
                lines.push_back({ "Task Board " + std::to_string(row.done) + "/" +
                                      std::to_string(row.total) + " done",
                                  true });
            }
            if (row.failed > 0) {
                lines.push_back({ std::to_string(row.failed) + " failed Progress event(s)", false });
            }
            if (row.questions) {
                lines.push_back({ "Has unresolved open questions", true });
            }
            if (!row.slug.empty()) lines.push_back({ row.slug, true });
            open_detail("project doc", row.title, lines, row.status);
            return true;
        }
    }
    return false;
}
