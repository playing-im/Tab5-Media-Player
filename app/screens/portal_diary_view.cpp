/* SPDX-License-Identifier: MIT */
#include "portal_diary_view.hpp"

#include "esp_heap_caps.h"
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
constexpr const char *kTAG = "diary";
constexpr size_t kPageBytes = 1280 * 720 * 2;

uint8_t *alloc_page(size_t size) {
#ifdef ESP_PLATFORM
    return static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
    return static_cast<uint8_t *>(malloc(size));
#endif
}
void free_page(uint8_t *data) {
    if (!data) return;
#ifdef ESP_PLATFORM
    heap_caps_free(data);
#else
    free(data);
#endif
}
}  // namespace

PortalDiaryView::~PortalDiaryView() {
    free_page(buffer_);
    buffer_ = nullptr;
}

void PortalDiaryView::build_content() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());

    image_ = lv_image_create(root_);
    lv_obj_set_clickable(image_, false);
    lv_obj_center(image_);
    lv_obj_set_hidden(image_, true);

    empty_label_ = portal_label(root_, "Loading diary...", portal_body_font(), p.muted);
    lv_obj_center(empty_label_);

    hint_label_ = portal_label(root_, "swipe to turn the page", portal_small_font(), p.muted);
    lv_obj_align(hint_label_, LV_ALIGN_BOTTOM_LEFT, 24, -16);
    counter_label_ = portal_label(root_, "", portal_body_font(), p.muted);
    lv_obj_align(counter_label_, LV_ALIGN_BOTTOM_RIGHT, -24, -16);

    progress_bg_ = portal_plain(root_);
    lv_obj_set_size(progress_bg_, LV_PCT(100), 4);
    lv_obj_align(progress_bg_, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(progress_bg_, lv_color_hex(p.solid), 0);
    lv_obj_set_style_bg_opa(progress_bg_, LV_OPA_COVER, 0);
    progress_fill_ = portal_plain(progress_bg_);
    lv_obj_set_size(progress_fill_, 0, 4);
    lv_obj_set_style_bg_color(progress_fill_, lv_color_hex(p.accent), 0);
    lv_obj_set_style_bg_opa(progress_fill_, LV_OPA_COVER, 0);

    update_week_label();
}

void PortalDiaryView::exit_content() {
    generation_.fetch_add(1);
    loading_.store(false);
    if (image_) lv_obj_set_hidden(image_, true);
    free_page(buffer_);
    buffer_ = nullptr;
}

void PortalDiaryView::update_week_label() {
    int number = 0;
    if (!week_request_.empty()) {
        number = portal_time::week_number_of(week_request_);
    } else if (meta_ && meta_->number > 0) {
        number = meta_->number;
    }
    char buffer[24];
    if (number > 0) std::snprintf(buffer, sizeof(buffer), "WK %02d", number);
    else std::snprintf(buffer, sizeof(buffer), "WK --");
    set_center_text(buffer);
}

void PortalDiaryView::change_week(int delta) {
    int year = 0;
    int week = 0;
    if (!portal_time::parse_week_key(week_request_, year, week)) {
        if (!meta_ || meta_->number <= 0) return;
        year = meta_->year;
        week = meta_->number;
    }
    portal_time::step_week(year, week, delta);
    week_request_ = portal_time::week_key(year, week);
    page_index_ = 1;
    update_week_label();
    show_chrome();
    start_meta_fetch();
}

void PortalDiaryView::show_message(const std::string &text) {
    lv_label_set_text(empty_label_, text.c_str());
    if (image_) lv_obj_set_hidden(image_, true);
}

void PortalDiaryView::update_footer() {
    if (!meta_ || !meta_->ok || meta_->pages <= 0) {
        lv_label_set_text(counter_label_, "");
        lv_obj_set_width(progress_fill_, 0);
        return;
    }
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%d / %d", page_index_, meta_->pages);
    lv_label_set_text(counter_label_, buffer);
    lv_obj_set_width(progress_fill_, (page_index_ * 1280) / meta_->pages);
}

void PortalDiaryView::turn_page(int delta) {
    if (!meta_ || !meta_->ok || meta_->pages <= 0) return;
    int next = page_index_ + delta;
    if (next < 1) next = 1;
    if (next > meta_->pages) next = meta_->pages;
    if (next == page_index_) return;
    page_index_ = next;
    update_footer();
    fetch_page(page_index_);
}

void PortalDiaryView::start_meta_fetch() {
    const uint32_t gen = generation_.fetch_add(1) + 1;
    loading_.store(true);
    auto self = std::static_pointer_cast<PortalDiaryView>(shared_from_this());
    const std::string member = settings_shelf_benben() ? "benben" : "hygge";
    auto *context = new FetchContext{ self, gen, week_request_, member, FetchKind::Meta, 1 };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        fetch_task, "diary_fetch", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(fetch_task, "diary_fetch", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        loading_.store(false);
    }
}

void PortalDiaryView::fetch_page(int page) {
    if (!meta_ || !meta_->ok || meta_->pages <= 0) return;
    const uint32_t gen = generation_.fetch_add(1) + 1;
    loading_.store(true);
    auto self = std::static_pointer_cast<PortalDiaryView>(shared_from_this());
    const std::string member = settings_shelf_benben() ? "benben" : "hygge";
    std::string week = meta_->week;
    if (week.empty()) week = week_request_;
    auto *context = new FetchContext{ self, gen, week, member, FetchKind::Page, page };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        fetch_task, "diary_page", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(fetch_task, "diary_page", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        loading_.store(false);
    }
}

void PortalDiaryView::fetch_task(void *arg) {
    auto run = [](void *arg) {
        auto *context = static_cast<FetchContext *>(arg);
        auto weak = context->weak;
        const uint32_t gen = context->generation;
        const std::string week = context->week;
        const std::string member = context->member;
        const FetchKind kind = context->kind;
        const int page = context->page;
        delete context;

        std::string path = "/diary?member=" + member;
        if (!week.empty()) path += "&week=" + week;
        if (kind == FetchKind::Meta) {
            auto meta = std::make_shared<Meta>();
            // A first-time week renders its cards on the host (the Xiaohongshu
            // pipeline, a few seconds to tens of seconds), so the meta GET
            // waits far longer than the 8 s control-call timeout.
            std::string body;
            const bool ok = station::http_stream_binary(
                path.c_str(),
                [&body](uint8_t *data, size_t size) {
                    body.append(reinterpret_cast<const char *>(data), size);
                    return body.size() < 64 * 1024;
                },
                300);
            if (ok) {
                meta->ok = portal_json::boolean(body, "ok");
                meta->error = portal_json::string(body, "error");
                meta->week = portal_json::string(body, "week");
                meta->monday = portal_json::string(body, "monday");
                meta->card = portal_json::string(body, "card");
                meta->source = portal_json::string(body, "source");
                meta->number = portal_json::integer(body, "number", 0);
                meta->year = portal_json::integer(body, "year", 0);
                meta->pages = portal_json::integer(body, "pages", 0);
            } else {
                ESP_LOGW(kTAG, "feed %s failed (int_free=%u)", path.c_str(),
                         heap_internal_free());
                meta->error = "Station unavailable";
            }
            lv_lock();
            lv_async_call([weak, meta, gen] {
                if (auto self = weak.lock(); self && self->generation_.load() == gen) {
                    self->loading_.store(false);
                    self->apply_meta(meta);
                }
            });
            lv_unlock();
            return;
        }

        std::string page_path = "/diary/page?member=" + member;
        if (!week.empty()) page_path += "&week=" + week;
        page_path += "&n=" + std::to_string(page);
        uint8_t *buffer = alloc_page(kPageBytes);
        size_t written = 0;
        const bool ok = buffer &&
                        station::http_get_binary(page_path.c_str(), buffer, kPageBytes, &written) &&
                        written == kPageBytes;
        if (!ok) {
            ESP_LOGW(kTAG, "page %s failed (%u bytes)", page_path.c_str(), (unsigned)written);
            free_page(buffer);
            buffer = nullptr;
        }
        lv_lock();
        lv_async_call([weak, buffer, gen] {
            if (auto self = weak.lock(); self && self->generation_.load() == gen) {
                self->loading_.store(false);
                if (buffer) {
                    self->apply_page(buffer);
                } else {
                    self->show_message("No diary page");
                }
            } else {
                free_page(buffer);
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

void PortalDiaryView::apply_meta(std::shared_ptr<Meta> meta) {
    meta_ = std::move(meta);
    if (meta_ && meta_->number > 0) week_request_.clear();
    update_week_label();
    if (meta_ && meta_->ok && meta_->pages > 0) {
        if (page_index_ > meta_->pages) page_index_ = meta_->pages;
        fetch_page(page_index_);
        return;
    }
    if (meta_ && !meta_->error.empty()) {
        show_message(meta_->error);
    } else {
        show_message("No diary yet");
    }
    update_footer();
}

void PortalDiaryView::apply_page(uint8_t *buffer) {
    uint8_t *old = buffer_;
    buffer_ = buffer;
    dsc_ = {};
    dsc_.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc_.header.cf = LV_COLOR_FORMAT_RGB565;
    dsc_.header.w = 1280;
    dsc_.header.h = 720;
    dsc_.header.stride = 1280 * 2;
    dsc_.data = buffer_;
    dsc_.data_size = kPageBytes;
    lv_image_set_src(image_, &dsc_);
    lv_obj_center(image_);
    lv_obj_set_hidden(image_, false);
    lv_label_set_text(empty_label_, "");
    update_footer();
    free_page(old);
}
