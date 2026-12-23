/* SPDX-License-Identifier: MIT */
#include "hygge_quote_screen.hpp"

#include "audio/audio_output.hpp"
#include "lvgl.hpp"
#include "resources.h"
#include "quote_cache.hpp"
#include "screen_manager.hpp"
#include "settings.hpp"
#include "station_client.hpp"
#include "ui_font.hpp"
#include "widgets.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#include "esp_log.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {
constexpr const char *kTAG = "quote";
constexpr int kWidth = 1280;
constexpr int kHeight = 720;
constexpr size_t kQuoteBytes = (size_t)kWidth * kHeight * 2;
constexpr int kMaxFetchRetries = 3;
constexpr uint32_t kFetchRetryMs = 600;

void log_mem(const char *event, int offset, const char *theme) {
#ifdef ESP_PLATFORM
    ESP_LOGI(kTAG,
             "%s offset=%d theme=%s int_free=%u int_largest=%u psram_free=%u psram_largest=%u",
             event, offset, theme ? theme : "?",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
#else
    ESP_LOGI(kTAG, "%s offset=%d theme=%s", event, offset, theme ? theme : "?");
#endif
}

struct Palette {
    uint32_t bg, card, text, muted, accent;
};
const Palette &palette() {
    static const Palette light = { 0xD6D3D1, 0xFFFFFF, 0x1C1917, 0x57534E, 0x78716C };
    static const Palette dark = { 0x1B1815, 0x2A241E, 0xF4EDE2, 0xBFB2A2, 0xFBBF24 };
    return settings_shelf_dark() ? dark : light;
}
int json_int(const std::string &object, const char *key, int fallback) {
    const std::string needle = std::string("\"") + key + "\":";
    const std::size_t at = object.find(needle);
    if (at == std::string::npos) return fallback;
    return std::atoi(object.c_str() + at + needle.size());
}

std::string json_string(const std::string &object, const char *key) {
    const std::string needle = std::string("\"") + key + "\":";
    std::size_t pos = object.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    while (pos < object.size() &&
           (object[pos] == ' ' || object[pos] == '\t' ||
            object[pos] == '\n' || object[pos] == '\r')) {
        pos++;
    }
    if (pos >= object.size() || object[pos] != '"') return {};
    pos++;
    std::string out;
    while (pos < object.size() && object[pos] != '"') {
        if (object[pos] == '\\' && pos + 1 < object.size()) pos++;
        out.push_back(object[pos++]);
    }
    return out;
}

const lv_font_t *body_font() {
    const lv_font_t *font = lv_widgets_font(LV_WIDGETS_FONT_BODY);
    return font ? font : &lv_font_montserrat_24;
}
uint8_t *alloc_quote(size_t size) {
#ifdef ESP_PLATFORM
    return static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
    return static_cast<uint8_t *>(malloc(size));
#endif
}
void free_quote(uint8_t *data) {
    if (!data) return;
#ifdef ESP_PLATFORM
    heap_caps_free(data);
#else
    free(data);
#endif
}
}  // namespace

HyggeQuoteScreen::QuoteImage::~QuoteImage() { free_quote(data); }

HyggeQuoteScreen::~HyggeQuoteScreen() {
    if (reveal_timer_) {
        lv_timer_delete(reveal_timer_);
        reveal_timer_ = nullptr;
    }
    if (voice_progress_timer_) {
        lv_timer_delete(voice_progress_timer_);
        voice_progress_timer_ = nullptr;
    }
    if (retry_timer_) {
        lv_timer_delete(retry_timer_);
        retry_timer_ = nullptr;
    }
    voice_preparing_.store(false);
    pending_image_.reset();
    writing_loader_destroy(loader_);
}

void HyggeQuoteScreen::build() {
    const Palette &p = palette();
    lv_obj_set_style_bg_color(root_, lv_color_hex(p.bg), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(p.text), 0);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_set_scrollable(root_, false);

    image_ = lv_image_create(root_);
    lv_obj_set_clickable(image_, false);
    lv_obj_center(image_);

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
                stop_voice();
                screen_manager.pop();
            } else {
                stop_voice();
                fetch_random();
            }
            return;
        }
        if (std::abs(dx) < 100 || std::abs(dx) <= std::abs(dy)) return;
        swiped_ = true;
        stop_voice();
        change_day(dx > 0 ? 1 : -1);
    });
    lv_obj_add_event_fn(gesture_, LV_EVENT_CLICKED, [this](lv_event_t *) {
        if (swiped_) return;
        toggle_voice();
    });

    message_ = lv_label_create(root_);
    lv_label_set_text(message_, "Loading quote...");
    lv_obj_set_style_text_font(message_, body_font(), 0);
    lv_obj_set_style_text_color(message_, lv_color_hex(p.muted), 0);
    lv_obj_set_style_bg_color(message_, lv_color_hex(p.card), 0);
    lv_obj_set_style_bg_opa(message_, LV_OPA_80, 0);
    lv_obj_set_style_pad_all(message_, 14, 0);
    lv_obj_set_style_radius(message_, 12, 0);
    lv_obj_center(message_);
    lv_obj_set_clickable(message_, false);
    lv_obj_set_hidden(message_, true);

    dash_ = lv_obj_create(root_);
    lv_obj_remove_style_all(dash_);
    lv_obj_set_size(dash_, 20, 3);
    lv_obj_set_style_radius(dash_, 1, 0);
    lv_obj_set_style_bg_color(dash_, lv_color_hex(0xFBBF24), 0);
    lv_obj_set_style_bg_opa(dash_, LV_OPA_COVER, 0);
    lv_obj_set_clickable(dash_, false);
    lv_obj_set_hidden(dash_, true);

    voice_icon_ = lv_label_create(root_);
    lv_obj_set_clickable(voice_icon_, false);
    lv_obj_set_size(voice_icon_, 36, 36);
    lv_obj_set_style_text_align(voice_icon_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(voice_icon_, TABLER_VOLUME_2);
    lv_obj_set_style_text_font(voice_icon_, &icon_36, 0);
    lv_obj_set_style_text_color(voice_icon_, lv_color_hex(0xFBBF24), 0);
    lv_obj_set_hidden(voice_icon_, true);

    // writing.im V4 stands in while the real quote poster is on its way.
    // The same caption is kept, but the static loading card is gone.
    // Keep the loading surface opaque (so the previous poster is not shown),
    // while the loader's own frame has no tile: only the large icon + caption.
    loader_ = writing_loader_create(root_, p.bg, p.muted, true);
    writing_loader_set_caption(loader_, "Loading Quote ...");
    lv_obj_set_floating(loader_.root, true);
    lv_obj_align(loader_.root, LV_ALIGN_CENTER, 0, 0);

    wake_avatar_.create(root_);
    wake_avatar_.refresh_theme(settings_shelf_dark(), settings_shelf_benben());

    // Narration preparation progress: a full-width, low amber bar flush with
    // the bottom edge. It only appears while the host is writing the reading
    // and synthesizing its voice, then hides as playback starts.
    voice_progress_ = lv_bar_create(root_);
    lv_obj_set_size(voice_progress_, kWidth, 6);
    lv_obj_set_pos(voice_progress_, 0, kHeight - 6);
    lv_obj_set_style_pad_all(voice_progress_, 0, 0);
    lv_obj_set_style_border_width(voice_progress_, 0, 0);
    lv_obj_set_style_radius(voice_progress_, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(voice_progress_, lv_color_hex(0xFBBF24), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(voice_progress_, LV_OPA_30, LV_PART_MAIN);
    lv_obj_set_style_radius(voice_progress_, 0, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(voice_progress_, lv_color_hex(0xFBBF24), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(voice_progress_, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_bar_set_range(voice_progress_, 0, 100);
    lv_bar_set_value(voice_progress_, 0, LV_ANIM_OFF);
    lv_obj_set_clickable(voice_progress_, false);
    lv_obj_set_scrollable(voice_progress_, false);
    lv_obj_set_hidden(voice_progress_, true);
}

void HyggeQuoteScreen::onEnter() {
    offset_ = 0;
    current_ref_ = {};
    pending_ref_ = {};
    request_random_ = false;
    request_exclude_.clear();
    fetch_retries_ = 0;
    wake_avatar_.refresh_theme(settings_shelf_dark(), settings_shelf_benben());
    log_mem("enter", offset_, settings_shelf_dark() ? "dark" : "light");
    fetch(offset_);
}

void HyggeQuoteScreen::onExit() {
    generation_.fetch_add(1);
    loading_ = false;
    if (reveal_timer_) {
        lv_timer_delete(reveal_timer_);
        reveal_timer_ = nullptr;
    }
    pending_image_.reset();
    pending_ref_ = {};
    writing_loader_set_active(loader_, false);
    if (retry_timer_) {
        lv_timer_delete(retry_timer_);
        retry_timer_ = nullptr;
    }
    log_mem("exit", offset_, settings_shelf_dark() ? "dark" : "light");
    stop_voice();
    wake_avatar_.destroy();
}

void HyggeQuoteScreen::toggle_voice() {
    // Do not start narration for a poster that is not presented yet: the
    // previous ref would be narrated over a loading/random poster.
    if (loading_.load() || pending_image_ || loader_.active || !have_layout_) return;
    if (voice_active_) {
        stop_voice();
        return;
    }
    voice_generation_.fetch_add(1);
    const uint32_t gen = voice_generation_.load();
    voice_stop_.store(false);
    voice_active_ = true;
    start_voice_progress();
    update_voice_indicator();
    auto self = std::static_pointer_cast<HyggeQuoteScreen>(shared_from_this());
    auto *context = new VoiceContext{ self, gen, current_ref_ };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        voice_task, "quote_voice", 16384, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created = xTaskCreate(voice_task, "quote_voice", 16384, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        stop_voice_progress();
        voice_active_ = false;
        update_voice_indicator();
        return;
    }
    auto *progress_context = new VoiceProgressContext{ self, gen, current_ref_ };
#ifdef ESP_PLATFORM
    const BaseType_t progress_created = xTaskCreatePinnedToCoreWithCaps(
        voice_progress_task, "quote_progress", 12288, progress_context, 2, nullptr,
        tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t progress_created =
        xTaskCreate(voice_progress_task, "quote_progress", 12288, progress_context, 2, nullptr);
#endif
    if (progress_created != pdPASS) {
        delete progress_context;
        // The local bar timer still creeps while the voice request waits.
    }
}

void HyggeQuoteScreen::stop_voice() {
    voice_generation_.fetch_add(1);
    voice_stop_.store(true);
    stop_voice_progress();
    audio_output_close();
    voice_active_ = false;
    update_voice_indicator();
}

void HyggeQuoteScreen::start_voice_progress() {
    if (voice_progress_timer_) {
        lv_timer_delete(voice_progress_timer_);
        voice_progress_timer_ = nullptr;
    }
    voice_progress_shown_ = 0;
    voice_progress_seen_seq_ = 0;
    voice_progress_seq_.store(0);
    voice_progress_target_.store(6);
    voice_progress_updated_ms_ = lv_tick_get();
    voice_preparing_.store(true);
    if (voice_progress_) {
        lv_bar_set_value(voice_progress_, 0, LV_ANIM_OFF);
        lv_obj_set_hidden(voice_progress_, false);
        lv_obj_move_foreground(voice_progress_);
    }
    voice_progress_timer_ = lv_timer_create([](lv_timer_t *timer) {
        auto *self = static_cast<HyggeQuoteScreen *>(lv_timer_get_user_data(timer));
        self->update_voice_progress();
    }, 50, this);
}

void HyggeQuoteScreen::stop_voice_progress() {
    voice_preparing_.store(false);
    if (voice_progress_timer_) {
        lv_timer_delete(voice_progress_timer_);
        voice_progress_timer_ = nullptr;
    }
    if (voice_progress_) {
        lv_obj_set_hidden(voice_progress_, true);
        lv_bar_set_value(voice_progress_, 0, LV_ANIM_OFF);
    }
    voice_progress_shown_ = 0;
    voice_progress_target_.store(0);
}

void HyggeQuoteScreen::update_voice_progress() {
    if (!voice_progress_ || !voice_preparing_.load()) return;
    const uint32_t now = lv_tick_get();
    const uint32_t seq = voice_progress_seq_.load();
    if (seq != voice_progress_seen_seq_) {
        voice_progress_seen_seq_ = seq;
        voice_progress_updated_ms_ = now;
    } else if (now - voice_progress_updated_ms_ > 900 && voice_progress_shown_ < 90) {
        // If status polling misses (older host or slow link), keep the bar
        // moving toward the preparation cap without lowering a known target.
        voice_progress_updated_ms_ = now;
        voice_progress_target_.store(
            std::max(voice_progress_target_.load(),
                     std::min(90, voice_progress_shown_ + 4)));
    }
    const int target = std::clamp(voice_progress_target_.load(), 0, 100);
    if (voice_progress_shown_ < target) {
        const int step = std::max(1, (target - voice_progress_shown_ + 4) / 6);
        voice_progress_shown_ = std::min(target, voice_progress_shown_ + step);
    }
    lv_bar_set_value(voice_progress_, voice_progress_shown_, LV_ANIM_OFF);
}

void HyggeQuoteScreen::mark_voice_playing() {
    if (!voice_active_) return;
    stop_voice_progress();
}

void HyggeQuoteScreen::voice_progress_task(void *arg) {
    auto run = [](void *arg) {
        auto *context = static_cast<VoiceProgressContext *>(arg);
        const std::weak_ptr<HyggeQuoteScreen> weak = context->weak;
        const uint32_t gen = context->generation;
        const QuoteRef ref = context->ref;
        delete context;
        const std::string selector = ref.random
                                         ? "day=" + ref.day
                                         : "offset=" + std::to_string(ref.offset);
        const std::string path = "/quote/voice/status?" + selector;
        int fallback = 6;
        while (true) {
            {
                auto self = weak.lock();
                if (!self || self->voice_generation_.load() != gen ||
                    self->voice_stop_.load() || !self->voice_preparing_.load()) {
                    break;
                }
            }
            std::string body;
            int progress = -1;
            bool failed = false;
            if (station::http_call("GET", path.c_str(), nullptr, &body)) {
                progress = json_int(body, "progress", -1);
                const std::string stage = json_string(body, "stage");
                if (progress < 0 && stage == "ready") progress = 100;
                if (stage == "error") failed = true;
            }
            if (failed) {
                if (auto self = weak.lock();
                    self && self->voice_generation_.load() == gen) {
                    lv_lock();
                    lv_async_call([weak, gen] {
                        if (auto s = weak.lock();
                            s && s->voice_generation_.load() == gen) {
                            s->stop_voice_progress();
                        }
                    });
                    lv_unlock();
                }
                break;
            }
            if (progress < 0) {
                fallback = std::min(88, fallback + 5);
                progress = fallback;
            } else {
                fallback = progress;
            }
            {
                auto self = weak.lock();
                if (!self || self->voice_generation_.load() != gen ||
                    self->voice_stop_.load() || !self->voice_preparing_.load()) {
                    break;
                }
                self->voice_progress_target_.store(std::clamp(progress, 0, 100));
                self->voice_progress_seq_.fetch_add(1);
            }
            if (progress >= 100) break;
            vTaskDelay(pdMS_TO_TICKS(250));
        }
    };
    run(arg);
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void HyggeQuoteScreen::voice_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before the task exits.
    auto run = [](void *arg) {

        auto *context = static_cast<VoiceContext *>(arg);
        const std::weak_ptr<HyggeQuoteScreen> weak = context->weak;
        const uint32_t gen = context->generation;
        const QuoteRef ref = context->ref;
        delete context;
        const std::string path = ref.random
                                     ? "/quote/voice?day=" + ref.day
                                     : "/quote/voice?offset=" + std::to_string(ref.offset);
        auto still_running = [weak, gen]() {
            auto self = weak.lock();
            return self && self->voice_generation_.load() == gen &&
                   !self->voice_stop_.load();
        };
        bool ok = false;
        if (still_running()) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        if (still_running()) {
            const esp_err_t err = audio_output_open(48000, 16, 2, AudioContent::Music);
            if (err == ESP_OK) {
                if (!still_running()) {
                    audio_output_close();
                } else {
                    uint8_t pending[4] = {};
                    std::size_t pending_len = 0;
                    bool announced = false;
                    ok = station::http_stream_binary(
                        path.c_str(),
                        [still_running, &pending, &pending_len, &announced, weak, gen](
                            uint8_t *data, std::size_t len) {
                            if (!still_running()) return false;
                            if (!announced) {
                                announced = true;
                                lv_lock();
                                lv_async_call([weak, gen] {
                                    if (auto self = weak.lock();
                                        self && self->voice_generation_.load() == gen) {
                                        self->mark_voice_playing();
                                    }
                                });
                                lv_unlock();
                            }
                            std::size_t offset = 0;
                            if (pending_len > 0) {
                                uint8_t frame[4] = {};
                                for (std::size_t i = 0; i < pending_len; i++) frame[i] = pending[i];
                                std::size_t fill = pending_len;
                                while (fill < 4 && offset < len) frame[fill++] = data[offset++];
                                if (fill < 4) {
                                    for (std::size_t i = 0; i < fill; i++) pending[i] = frame[i];
                                    pending_len = fill;
                                    return true;
                                }
                                if (audio_output_write(frame, 4) != ESP_OK) return false;
                                pending_len = 0;
                            }
                            const std::size_t remaining = len - offset;
                            const std::size_t aligned = remaining & ~static_cast<std::size_t>(3);
                            if (aligned > 0 &&
                                audio_output_write(data + offset, aligned) != ESP_OK) {
                                return false;
                            }
                            offset += aligned;
                            while (offset < len) pending[pending_len++] = data[offset++];
                            return true;
                        },
                        180);
                    audio_output_close();
                }
            }
        }
        lv_lock();
        lv_async_call([weak, gen, ok] {
            if (auto self = weak.lock(); self && self->voice_generation_.load() == gen) {
                self->finish_voice(ok);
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

void HyggeQuoteScreen::finish_voice(bool ok) {
    (void)ok;
    stop_voice_progress();
    voice_active_ = false;
    update_voice_indicator();
}

void HyggeQuoteScreen::update_voice_indicator() {
    if (!dash_ || !voice_icon_) return;
    // present_image() raises these over the full-screen loader. Hide them
    // whenever the loader is actually visible (including a fast/cached poster
    // deferred on reveal_timer_ after loading_ has cleared), so the old author
    // dash/voice glyph cannot float above the loading animation.
    if (!have_layout_ || loading_.load() || loader_.active) {
        lv_obj_set_hidden(dash_, true);
        lv_obj_set_hidden(voice_icon_, true);
        return;
    }
    lv_obj_set_hidden(dash_, voice_active_);
    lv_obj_set_hidden(voice_icon_, !voice_active_);
}


void HyggeQuoteScreen::apply_slot(const SlotLayout &layout) {
    have_layout_ = layout.valid;
    if (layout.valid) {
        slot_x_ = layout.x;
        slot_y_ = layout.y;
        slot_w_ = layout.w;
        slot_h_ = layout.h;
        lv_obj_set_pos(dash_, slot_x_ + 1, slot_y_ + (slot_h_ - 3) / 2);
        lv_obj_set_pos(voice_icon_, slot_x_ + slot_w_ / 2 - 18,
                       slot_y_ + slot_h_ / 2 - 18);
    }
    update_voice_indicator();
}

void HyggeQuoteScreen::change_day(int delta) {
    const int next = std::clamp(offset_ + delta, -366, 366);
    if (next == offset_) return;
    offset_ = next;
    fetch_retries_ = 0;
    fetch(offset_);
}

void HyggeQuoteScreen::fetch_random() {
    // The layout response carries the displayed quote's MM-DD day for both
    // date and random posters, so upward swipe avoids repeating what is shown.
    fetch(offset_, true, current_ref_.day);
}

void HyggeQuoteScreen::fetch(int offset, bool random, const std::string &exclude) {
    if (retry_timer_) {
        lv_timer_delete(retry_timer_);
        retry_timer_ = nullptr;
    }
    if (reveal_timer_) {
        lv_timer_delete(reveal_timer_);
        reveal_timer_ = nullptr;
    }
    pending_image_.reset();
    pending_ref_ = {};
    request_random_ = random;
    request_exclude_ = exclude;
    loading_started_ms_ = lv_tick_get();
    const uint32_t gen = generation_.fetch_add(1) + 1;
    loading_ = true;
    lv_obj_set_hidden(message_, true);
    update_voice_indicator();
    writing_loader_set_active(loader_, true);
    const std::string theme = settings_shelf_dark() ? "dark" : "light";
    log_mem(random ? "random fetch start" : "fetch start", offset, theme.c_str());
    auto self = std::static_pointer_cast<HyggeQuoteScreen>(shared_from_this());
    QuoteRef ref{random, offset, {}};
    auto *context = new FetchContext{ self, gen, ref, exclude, theme };
#ifdef ESP_PLATFORM
    const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(
        fetch_task, "quote_fetch", 12288, context, 2, nullptr, tskNO_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t created = xTaskCreate(fetch_task, "quote_fetch", 12288, context, 2, nullptr);
#endif
    if (created != pdPASS) {
        delete context;
        loading_ = false;
        log_mem("fetch task create failed", offset, theme.c_str());
        // Task creation can fail transiently when the internal heap is tight.
        // Show the prefetched copy of today's date quote if we have one.
        QuoteCacheSlot cached;
        uint8_t *buffer = random ? nullptr : alloc_quote(kQuoteBytes);
        if (buffer && quote_cache_load(offset, theme, buffer, kQuoteBytes, cached)) {
            ESP_LOGW(kTAG, "fallback to cached quote offset=%d theme=%s", offset,
                     theme.c_str());
            auto image = std::make_shared<QuoteImage>();
            image->data = buffer;
            SlotLayout layout;
            layout.x = cached.x;
            layout.y = cached.y;
            layout.w = cached.w;
            layout.h = cached.h;
            layout.valid = cached.valid;
            apply_image(image, layout, QuoteRef{false, offset, {}});
            log_mem("cache fallback applied", offset, theme.c_str());
            set_message("Offline quote");
            return;
        }
        if (buffer) free_quote(buffer);
        if (fetch_retries_ < kMaxFetchRetries) {
            fetch_retries_++;
            ESP_LOGW(kTAG, "schedule quote_fetch retry %d/%d in %u ms",
                     fetch_retries_, kMaxFetchRetries, (unsigned)kFetchRetryMs);
            retry_timer_ = lv_timer_create([](lv_timer_t *timer) {
                auto *self = static_cast<HyggeQuoteScreen *>(lv_timer_get_user_data(timer));
                self->retry_timer_ = nullptr;
                self->fetch(self->offset_, self->request_random_, self->request_exclude_);
            }, kFetchRetryMs, this);
            lv_timer_set_repeat_count(retry_timer_, 1);
            return;
        }
        ESP_LOGE(kTAG, "quote_fetch task create failed after %d retries", kMaxFetchRetries);
        set_message("Could not load quote");
    }
}

void HyggeQuoteScreen::fetch_task(void *arg) {
    // Run the body in a scope so local shared_ptr/string destructors execute
    // before vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {

        auto *context = static_cast<FetchContext *>(arg);
        auto weak = context->weak;
        const uint32_t gen = context->generation;
        QuoteRef ref = context->ref;
        const std::string exclude = context->exclude;
        const std::string theme = context->theme;
        delete context;

        if (ref.random) {
            const std::string random_path = "/quote/random?exclude=" + exclude;
            std::string body;
            if (station::http_call("GET", random_path.c_str(), nullptr, &body)) {
                ref.day = json_string(body, "day");
            }
            if (ref.day.empty()) {
                ESP_LOGW(kTAG, "random quote selection failed theme=%s", theme.c_str());
            } else {
                ESP_LOGI(kTAG, "random quote day=%s excluded=%s", ref.day.c_str(),
                         exclude.empty() ? "-" : exclude.c_str());
            }
        }

        std::shared_ptr<QuoteImage> image;
        SlotLayout layout;
        const bool has_selector = !ref.random || !ref.day.empty();
        const std::string selector = ref.random
                                         ? "day=" + ref.day
                                         : "offset=" + std::to_string(ref.offset);
        const std::string id = ref.random ? ref.day : std::to_string(ref.offset);
        if (has_selector) {
            const std::string path = "/quote?" + selector + "&theme=" + theme;
            uint8_t *buffer = alloc_quote(kQuoteBytes);
            if (buffer) {
                size_t written = 0;
                const bool ok = station::http_get_binary(path.c_str(), buffer, kQuoteBytes, &written) &&
                                written == kQuoteBytes;
                if (ok) {
                    ESP_LOGI(kTAG, "fetch ok %s=%s theme=%s bytes=%u",
                             ref.random ? "day" : "offset", id.c_str(), theme.c_str(),
                             (unsigned)written);
                    image = std::make_shared<QuoteImage>();
                    image->data = buffer;
                    const std::string layout_path =
                        "/quote/layout?" + selector + "&theme=" + theme;
                    std::string body;
                    if (station::http_call("GET", layout_path.c_str(), nullptr, &body)) {
                        const std::string day = json_string(body, "day");
                        if (!day.empty()) ref.day = day;
                        const std::size_t slot_at = body.find("\"slot\"");
                        if (slot_at != std::string::npos) {
                            const std::string slot = body.substr(slot_at);
                            const int x = json_int(slot, "x", -1);
                            const int y = json_int(slot, "y", -1);
                            const int w = json_int(slot, "w", 0);
                            const int h = json_int(slot, "h", 0);
                            if (x >= 0 && y >= 0 && w > 0 && h > 0) {
                                layout.x = x;
                                layout.y = y;
                                layout.w = w;
                                layout.h = h;
                                layout.valid = true;
                            }
                        }
                    }
                    if (!ref.random) {
                        QuoteCacheSlot cached;
                        cached.x = layout.x;
                        cached.y = layout.y;
                        cached.w = layout.w;
                        cached.h = layout.h;
                        cached.valid = layout.valid;
                        quote_cache_save(ref.offset, theme, buffer, kQuoteBytes, cached);
                    }
                } else {
                    ESP_LOGW(kTAG, "fetch failed %s=%s theme=%s bytes=%u",
                             ref.random ? "day" : "offset", id.c_str(), theme.c_str(),
                             (unsigned)written);
                    if (!ref.random) {
                        // The station is gone: fall back to the cached copy of
                        // today's date quote (prefetched while reachable).
                        QuoteCacheSlot cached;
                        if (quote_cache_load(ref.offset, theme, buffer, kQuoteBytes, cached)) {
                            ESP_LOGI(kTAG, "cache fallback offset=%d theme=%s",
                                     ref.offset, theme.c_str());
                            image = std::make_shared<QuoteImage>();
                            image->data = buffer;
                            layout.x = cached.x;
                            layout.y = cached.y;
                            layout.w = cached.w;
                            layout.h = cached.h;
                            layout.valid = cached.valid;
                        } else {
                            ESP_LOGW(kTAG, "no cached quote offset=%d theme=%s",
                                     ref.offset, theme.c_str());
                            free_quote(buffer);
                        }
                    } else {
                        free_quote(buffer);
                    }
                }
            } else {
                ESP_LOGE(kTAG, "no PSRAM for quote buffer %s=%s", ref.random ? "day" : "offset",
                         id.c_str());
            }
        }
        log_mem(ref.random ? "random fetch done" : "fetch done", ref.offset, theme.c_str());
        lv_lock();
        lv_async_call([weak, image, layout, ref, gen] {
            if (auto self = weak.lock(); self && self->generation_.load() == gen) {
                self->loading_ = false;
                // apply_image may hold a fast poster until V4 has completed;
                // present_image / set_message owns the loader's eventual stop.
                if (image) self->apply_image(image, layout, ref);
                else self->set_message(ref.random ? "No quote available" : "No quote for this day");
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

void HyggeQuoteScreen::apply_image(std::shared_ptr<QuoteImage> image, const SlotLayout &layout,
                                   const QuoteRef &ref) {
    const uint32_t elapsed = lv_tick_get() - loading_started_ms_;
    if (elapsed < WRITING_LOADER_CYCLE_MS) {
        // The poster is ready before V4 is. Keep it in PSRAM behind the last
        // animation frames instead of cutting Ink Fill off on a cache hit.
        writing_loader_set_active(loader_, true);
        pending_image_ = std::move(image);
        pending_layout_ = layout;
        pending_ref_ = ref;
        if (reveal_timer_) lv_timer_delete(reveal_timer_);
        reveal_timer_ = lv_timer_create([](lv_timer_t *timer) {
            auto *self = static_cast<HyggeQuoteScreen *>(lv_timer_get_user_data(timer));
            self->reveal_timer_ = nullptr;
            if (!self->pending_image_) return;
            auto pending = std::move(self->pending_image_);
            const SlotLayout pending_layout = self->pending_layout_;
            const QuoteRef pending_ref = self->pending_ref_;
            self->pending_layout_ = {};
            self->pending_ref_ = {};
            self->present_image(pending, pending_layout, pending_ref);
        }, WRITING_LOADER_CYCLE_MS - elapsed, this);
        lv_timer_set_repeat_count(reveal_timer_, 1);
        return;
    }
    // A slow fetch has already given V4 its whole cycle: show it at once.
    present_image(image, layout, ref);
}

void HyggeQuoteScreen::present_image(const std::shared_ptr<QuoteImage> &image,
                                     const SlotLayout &layout, const QuoteRef &ref) {
    fetch_retries_ = 0;
    current_ref_ = ref;
    if (!ref.random) offset_ = ref.offset;
    writing_loader_set_active(loader_, false);
    dsc_ = {};
    dsc_.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc_.header.cf = LV_COLOR_FORMAT_RGB565;
    dsc_.header.w = kWidth;
    dsc_.header.h = kHeight;
    dsc_.header.stride = kWidth * 2;
    dsc_.data = image->data;
    dsc_.data_size = kQuoteBytes;
    image_owner_ = std::move(image);
    lv_image_set_src(image_, &dsc_);
    lv_obj_center(image_);
    apply_slot(layout);
    lv_obj_set_hidden(message_, true);
    if (voice_icon_) lv_obj_move_foreground(voice_icon_);
    if (dash_) lv_obj_move_foreground(dash_);
    if (voice_progress_ && !lv_obj_is_hidden(voice_progress_)) {
        lv_obj_move_foreground(voice_progress_);
    }
}

void HyggeQuoteScreen::set_message(const char *message) {
    // An offline-cache notice may sit beside the finishing animation; the
    // deferred present_image hides it with the poster. Errors stop the loader
    // and discard the previous poster's slot so stale indicators stay hidden.
    if (!pending_image_) {
        writing_loader_set_active(loader_, false);
        have_layout_ = false;
        update_voice_indicator();
    }
    lv_label_set_text(message_, message);
    lv_obj_set_hidden(message_, false);
    lv_obj_move_foreground(message_);
}
