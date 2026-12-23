/* SPDX-License-Identifier: MIT */
#include "portal_video_view.hpp"

#include "esp_log.h"
#include "heap_info.hpp"
#include "live_stream_screen.hpp"
#include "portal_json.hpp"
#include "portal_palette.hpp"
#include "portal_time.hpp"
#include "portal_ui.hpp"
#include "resources.h"
#include "screen_manager.hpp"
#include "settings.hpp"
#include "station_client.hpp"
#include "wifi_manager.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cstdio>
#include <cstdlib>

namespace {
constexpr const char *kTAG = "dayvideo";

std::string shift_date(const std::string &iso, int delta) {
    if (iso.size() < 10) return iso;
    const int y = std::atoi(iso.c_str());
    const unsigned m = static_cast<unsigned>(std::atoi(iso.c_str() + 5));
    const unsigned d = static_cast<unsigned>(std::atoi(iso.c_str() + 8));
    const int z = portal_time::days_from_civil(y, m, d) + delta;
    int cy = 0;
    unsigned cm = 0, cd = 0;
    portal_time::civil_from_days(z, cy, cm, cd);
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02u", cy, cm, cd);
    return buffer;
}
}  // namespace

void PortalVideoView::build_content() {
    const PortalPalette p = portal_palette_for(settings_shelf_benben(), settings_shelf_dark());

    play_button_ = lv_button_create(root_, LV_BUTTON_STYLE_PLAIN);
    lv_obj_set_size(play_button_, 128, 128);
    lv_obj_set_style_radius(play_button_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(play_button_, 2, 0);
    lv_obj_set_style_border_color(play_button_, lv_color_hex(p.text), 0);
    lv_obj_set_style_bg_opa(play_button_, LV_OPA_TRANSP, 0);
    lv_obj_center(play_button_);
    lv_obj_add_event_fn(play_button_, LV_EVENT_CLICKED, [this](lv_event_t *) { play(); });
    lv_obj_t *icon = portal_label(play_button_, TABLER_PLAYER_PLAY, &icon_48, p.text);
    lv_obj_center(icon);
    lv_obj_set_hidden(play_button_, true);

    status_box_ = portal_plain(root_);
    lv_obj_set_size(status_box_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(status_box_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(status_box_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(status_box_, 12, 0);
    lv_obj_center(status_box_);

    status_badge_ = portal_plain(status_box_);
    lv_obj_set_size(status_badge_, 128, 128);
    lv_obj_set_style_radius(status_badge_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(status_badge_, lv_color_hex(p.solid), 0);
    lv_obj_set_style_bg_opa(status_badge_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(status_badge_, lv_color_hex(p.rule), 0);
    lv_obj_set_style_border_width(status_badge_, 1, 0);
    status_icon_ = portal_label(status_badge_, TABLER_VIDEO, &icon_48, p.accent);
    lv_obj_center(status_icon_);
    status_label_ = portal_label(status_box_, "Checking...", portal_title_font(), p.text);
    lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
    status_hint_ = portal_label(status_box_, "", portal_small_font(), p.muted);
    lv_obj_set_style_text_align(status_hint_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_hidden(status_hint_, true);

    hint_label_ = portal_label(root_, "tap to play", portal_small_font(), p.muted);
    lv_obj_align(hint_label_, LV_ALIGN_BOTTOM_RIGHT, -40, -24);
    lv_obj_set_hidden(hint_label_, true);

    set_center_text("--");
}

void PortalVideoView::exit_content() {
    generation_.fetch_add(1);
    loading_.store(false);
}

void PortalVideoView::update_title() {
    const std::string short_date = date_.size() >= 10 ? date_.substr(5) : date_;
    set_center_text(short_date.empty() ? "--" : short_date);
}

void PortalVideoView::change_day(int delta) {
    if (date_.empty()) return;
    date_ = shift_date(date_, delta);
    available_ = false;
    lv_obj_set_hidden(play_button_, true);
    lv_obj_set_hidden(hint_label_, true);
    show_status("Checking...");
    update_title();
    start_probe();
}

void PortalVideoView::show_status(const std::string &text, const std::string &hint) {
    if (!status_box_) return;
    if (text.empty()) {
        lv_obj_set_hidden(status_box_, true);
        return;
    }
    lv_obj_set_hidden(status_box_, false);
    lv_label_set_text(status_label_, text.c_str());
    lv_label_set_text(status_hint_, hint.c_str());
    lv_obj_set_hidden(status_hint_, hint.empty());
}

bool PortalVideoView::on_tap(const lv_point_t &point) {
    (void)point;
    // The first probe can fail with the station unreachable, leaving no date
    // to step from; a tap retries the probe instead of only toggling chrome.
    if (date_.empty() && !loading_.load()) {
        show_status("Checking...");
        start_probe();
        return true;
    }
    return false;
}

void PortalVideoView::start_probe() {
    const uint32_t gen = generation_.fetch_add(1) + 1;
    loading_.store(true);
    auto self = std::static_pointer_cast<PortalVideoView>(shared_from_this());
    const std::string member = settings_shelf_benben() ? "benben" : "hygge";
    auto *context = new FetchContext{ self, gen, member, date_, false };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        fetch_task, "dayvideo_probe", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(fetch_task, "dayvideo_probe", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        loading_.store(false);
    }
}

void PortalVideoView::play() {
    if (!available_ || date_.empty()) return;
    show_status("Starting...");
    const uint32_t gen = generation_.fetch_add(1) + 1;
    auto self = std::static_pointer_cast<PortalVideoView>(shared_from_this());
    const std::string member = settings_shelf_benben() ? "benben" : "hygge";
    auto *context = new FetchContext{ self, gen, member, date_, true };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        fetch_task, "dayvideo_play", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created =
        xTaskCreate(fetch_task, "dayvideo_play", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) delete context;
}

void PortalVideoView::fetch_task(void *arg) {
    auto run = [](void *arg) {
        auto *context = static_cast<FetchContext *>(arg);
        auto weak = context->weak;
        const uint32_t gen = context->generation;
        const std::string member = context->member;
        const std::string date = context->date;
        const bool play = context->play;
        delete context;

        if (!play) {
            auto probe = std::make_shared<Probe>();
            std::string path = "/day-video?member=" + member;
            if (!date.empty()) path += "&date=" + date;
            std::string body;
            station::CallStatus status = station::CallStatus::Ok;
            if (station::http_call("GET", path.c_str(), nullptr, &body, &status)) {
                probe->ok = portal_json::boolean(body, "ok");
                probe->available = portal_json::boolean(body, "available");
                probe->error = portal_json::string(body, "error");
                probe->date = portal_json::string(body, "date");
                probe->url = portal_json::string(body, "url");
            } else {
                ESP_LOGW(kTAG, "probe %s failed: %s (int_free=%u)", path.c_str(),
                         station::call_status_name(status), heap_internal_free());
                probe->error = "Station unavailable";
            }
            lv_lock();
            lv_async_call([weak, probe, gen] {
                if (auto self = weak.lock(); self && self->generation_.load() == gen) {
                    self->loading_.store(false);
                    self->apply_probe(probe);
                }
            });
            lv_unlock();
            return;
        }

        // Play: POST /play with the dayvideo id, then the station connects
        // back with the stream (the shelf's own launch order).
        const wifi::Status wifi = wifi::manager().status();
        std::string error;
        bool ok = false;
        if (wifi.state != wifi::State::Connected || wifi.ip.empty()) {
            error = "Connect Wi-Fi in Settings first";
        } else {
            const std::string id = "dayvideo:" + member + ":" + date;
            const std::string payload =
                "{\"id\":\"" + id + "\",\"device_ip\":\"" + wifi.ip + "\"}";
            std::string response;
            station::CallStatus status = station::CallStatus::Ok;
            ok = station::http_call("POST", "/play", payload.c_str(), &response, &status);
            if (!ok) {
                error = portal_json::string(response, "error");
                if (error.empty()) error = "Play failed";
                ESP_LOGW(kTAG, "play %s failed: %s", id.c_str(), error.c_str());
            }
        }
        lv_lock();
        lv_async_call([weak, ok, error, gen] {
            if (auto self = weak.lock(); self && self->generation_.load() == gen) {
                if (ok) {
                    const PortalPalette p = portal_palette_for(settings_shelf_benben(),
                                                               settings_shelf_dark());
                    self->show_status("");
                    const std::string label = self->today_ == self->date_
                                                  ? "What's On Today"
                                                  : "What's On, " + self->date_.substr(5);
                    screen_manager.push(
                        std::make_shared<LiveStreamScreen>(label, false, p.accent));
                } else {
                    self->show_status(error, "Swipe left or right to check another day");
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

void PortalVideoView::apply_probe(std::shared_ptr<Probe> probe) {
    if (today_.empty() && probe && !probe->date.empty()) today_ = probe->date;
    if (probe && !probe->date.empty()) date_ = probe->date;
    available_ = probe && probe->available;
    update_title();
    if (available_) {
        lv_obj_set_hidden(play_button_, false);
        lv_obj_set_hidden(hint_label_, false);
        show_status("");
    } else {
        lv_obj_set_hidden(play_button_, true);
        lv_obj_set_hidden(hint_label_, true);
        if (probe && !probe->error.empty()) {
            show_status(probe->error, "Swipe left or right to check another day");
        } else {
            show_status("No broadcast for " + (date_.size() >= 10 ? date_.substr(5) : date_),
                        "Swipe left or right to check another day");
        }
    }
}
