/* SPDX-License-Identifier: MIT */
#include "hygge_quote_screen.hpp"

#include "lvgl.hpp"
#include "resources.h"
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

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {
constexpr int kWidth = 1280;
constexpr int kHeight = 720;
constexpr size_t kQuoteBytes = (size_t)kWidth * kHeight * 2;

struct Palette {
    uint32_t bg, card, text, muted, accent;
};
const Palette &palette() {
    static const Palette light = { 0xF3EFE7, 0xFFFFFF, 0x1E1B16, 0x6B6257, 0x8C8C94 };
    static const Palette dark = { 0x1B1815, 0x2A241E, 0xF4EDE2, 0xBFB2A2, 0xFBBF24 };
    return settings_shelf_dark() ? dark : light;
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

lv_obj_t *HyggeQuoteScreen::create_back_button() {
    const Palette &p = palette();
    lv_obj_t *back = lv_button_create(root_, LV_BUTTON_STYLE_PLAIN);
    lv_obj_set_size(back, LV_SIZE_CONTENT, 56);
    lv_obj_set_style_bg_color(back, lv_color_hex(p.card), 0);
    lv_obj_set_style_bg_opa(back, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(back, 28, 0);
    lv_obj_set_style_border_width(back, 0, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_set_style_pad_hor(back, 14, 0);
    lv_obj_set_style_pad_column(back, 8, 0);
    lv_obj_set_ext_click_area(back, 6);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 24, 20);
    lv_obj_set_flex_flow(back, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(back, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_add_event_fn(back, LV_EVENT_CLICKED, [](lv_event_t *) { screen_manager.pop(); });

    lv_obj_t *chevron = lv_label_create(back);
    lv_obj_set_clickable(chevron, false);
    lv_label_set_text(chevron, TABLER_CHEVRON_LEFT);
    lv_obj_set_style_text_font(chevron, &icon_36, 0);
    lv_obj_set_style_text_color(chevron, lv_color_hex(p.text), 0);

    lv_obj_t *title = lv_label_create(back);
    lv_obj_set_clickable(title, false);
    lv_label_set_text(title, "Quote");
    lv_obj_set_style_text_font(title, body_font(), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(p.text), 0);
    return back;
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
        if (std::abs(dx) < 100 || std::abs(dx) <= std::abs(dy)) return;
        swiped_ = true;
        change_day(dx > 0 ? 1 : -1);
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

    create_back_button();
}

void HyggeQuoteScreen::onEnter() {
    offset_ = 0;
    fetch(offset_);
}

void HyggeQuoteScreen::onExit() {
    generation_.fetch_add(1);
    loading_ = false;
}

void HyggeQuoteScreen::change_day(int delta) {
    const int next = std::clamp(offset_ + delta, -366, 366);
    if (next == offset_) return;
    offset_ = next;
    fetch(offset_);
}

void HyggeQuoteScreen::fetch(int offset) {
    const uint32_t gen = generation_.fetch_add(1) + 1;
    loading_ = true;
    auto self = std::static_pointer_cast<HyggeQuoteScreen>(shared_from_this());
    auto *context = new FetchContext{
        self,
        gen,
        offset,
        settings_shelf_dark() ? "dark" : "light",
    };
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
        set_message("Could not load quote");
    }
}

void HyggeQuoteScreen::fetch_task(void *arg) {
    auto *context = static_cast<FetchContext *>(arg);
    auto weak = context->weak;
    const uint32_t gen = context->generation;
    const int offset = context->offset;
    const std::string theme = context->theme;
    delete context;

    const std::string path = "/quote?offset=" + std::to_string(offset) + "&theme=" + theme;
    std::shared_ptr<QuoteImage> image;
    uint8_t *buffer = alloc_quote(kQuoteBytes);
    if (buffer) {
        size_t written = 0;
        if (station::http_get_binary(path.c_str(), buffer, kQuoteBytes, &written) &&
            written == kQuoteBytes) {
            image = std::make_shared<QuoteImage>();
            image->data = buffer;
        } else {
            free_quote(buffer);
        }
    }
    lv_lock();
    lv_async_call([weak, image, gen] {
        if (auto self = weak.lock(); self && self->generation_.load() == gen) {
            self->loading_ = false;
            if (image) self->apply_image(image);
            else self->set_message("No quote for this day");
        }
    });
    lv_unlock();
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}

void HyggeQuoteScreen::apply_image(std::shared_ptr<QuoteImage> image) {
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
    lv_obj_set_hidden(message_, true);
}

void HyggeQuoteScreen::set_message(const char *message) {
    lv_label_set_text(message_, message);
    lv_obj_set_hidden(message_, false);
    lv_obj_move_foreground(message_);
}
