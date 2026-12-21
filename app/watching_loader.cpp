/* SPDX-License-Identifier: MIT */
#include "watching_loader.hpp"

#include "resources.h"
#include "widgets/fonts.hpp"

#include <cstring>

static constexpr uint32_t kAmber = 0xF59E0B;
static constexpr int32_t kMarkSize = 120;
static constexpr int32_t kTrackWidth = 280;
static constexpr int32_t kTrackHeight = 6;
static constexpr int32_t kFillCapPercent = 90;
static constexpr uint32_t kMarkDurationMs = 3200;
static constexpr uint32_t kProgressTickMs = 50;
static constexpr int32_t kProgressTickMax = 5;

static const void *kWatchingMarkFrames[] = {
    &watching_mark_00, &watching_mark_01, &watching_mark_02, &watching_mark_03,
    &watching_mark_04, &watching_mark_05, &watching_mark_06, &watching_mark_07,
    &watching_mark_08, &watching_mark_09, &watching_mark_10, &watching_mark_11,
    &watching_mark_12, &watching_mark_13, &watching_mark_14, &watching_mark_15,
    &watching_mark_16, &watching_mark_17, &watching_mark_18, &watching_mark_19,
    &watching_mark_20, &watching_mark_21, &watching_mark_22, &watching_mark_23,
};

static void progress_tick(lv_timer_t *timer) {
    auto *fill = static_cast<lv_obj_t *>(lv_timer_get_user_data(timer));
    if (!fill) return;
    lv_obj_t *track = lv_obj_get_parent(fill);
    if (!track) return;
    const int32_t track_width = lv_obj_get_width(track);
    const int32_t cap = track_width * kFillCapPercent / 100;
    int32_t width = lv_obj_get_width(fill);
    if (width >= cap) return;
    const int32_t step = track_width * kProgressTickMax / 1000;
    width += step > 1 ? step : 1;
    if (width > cap) width = cap;
    lv_obj_set_width(fill, width);
}

static void animate_fill_to(lv_obj_t *fill, int32_t target, uint32_t duration_ms) {
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, fill);
    lv_anim_set_values(&anim, lv_obj_get_width(fill), target);
    lv_anim_set_duration(&anim, duration_ms);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&anim, [](void *obj, int32_t value) {
        lv_obj_set_width(static_cast<lv_obj_t *>(obj), value);
    });
    lv_anim_start(&anim);
}

static void start_mark_animation(lv_obj_t *mark) {
    lv_animimg_set_src(mark, kWatchingMarkFrames,
                       sizeof(kWatchingMarkFrames) / sizeof(kWatchingMarkFrames[0]));
    lv_animimg_set_duration(mark, kMarkDurationMs);
    lv_animimg_set_repeat_count(mark, LV_ANIM_REPEAT_INFINITE);
    lv_animimg_start(mark);
}

static void start_progress_animation(WatchingLoader &loader) {
    if (!loader.fill) return;
    lv_anim_delete(loader.fill, nullptr);
    lv_obj_set_width(loader.fill, 0);
    if (loader.progress_timer) {
        lv_timer_delete(loader.progress_timer);
    }
    loader.progress_timer = lv_timer_create(progress_tick, kProgressTickMs, loader.fill);
}

WatchingLoader watching_loader_create(lv_obj_t *parent, uint32_t bg, uint32_t fg,
                                      uint32_t muted, bool opaque) {
    WatchingLoader loader;
    loader.root = lv_obj_create(parent);
    lv_obj_set_size(loader.root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(loader.root, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(loader.root, opaque ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(loader.root, 0, 0);
    lv_obj_set_style_pad_all(loader.root, 0, 0);
    lv_obj_set_style_pad_row(loader.root, 14, 0);
    lv_obj_set_scrollable(loader.root, false);
    lv_obj_set_flex_flow(loader.root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(loader.root, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(loader.root, false);

    loader.mark = lv_animimg_create(loader.root);
    lv_obj_set_size(loader.mark, kMarkSize, kMarkSize);
    lv_image_set_src(loader.mark, &watching_mark_00);

    loader.brand = lv_label_create(loader.root);
    lv_label_set_text(loader.brand, "I'm Watching");
    lv_obj_set_style_text_font(loader.brand, lv_widgets_resolved_font(LV_WIDGETS_FONT_TITLE), 0);
    lv_obj_set_style_text_color(loader.brand, lv_color_hex(fg), 0);

    loader.track = lv_obj_create(loader.root);
    lv_obj_set_size(loader.track, kTrackWidth, kTrackHeight);
    lv_obj_set_style_bg_color(loader.track, lv_color_hex(muted), 0);
    lv_obj_set_style_bg_opa(loader.track, LV_OPA_30, 0);
    lv_obj_set_style_border_width(loader.track, 0, 0);
    lv_obj_set_style_pad_all(loader.track, 0, 0);
    lv_obj_set_style_radius(loader.track, kTrackHeight / 2, 0);
    lv_obj_set_scrollable(loader.track, false);
    lv_obj_set_clickable(loader.track, false);

    loader.fill = lv_obj_create(loader.track);
    lv_obj_set_size(loader.fill, 0, kTrackHeight);
    lv_obj_set_style_bg_color(loader.fill, lv_color_hex(kAmber), 0);
    lv_obj_set_style_bg_opa(loader.fill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(loader.fill, 0, 0);
    lv_obj_set_style_pad_all(loader.fill, 0, 0);
    lv_obj_set_style_radius(loader.fill, kTrackHeight / 2, 0);
    lv_obj_set_scrollable(loader.fill, false);
    lv_obj_set_clickable(loader.fill, false);
    lv_obj_align(loader.fill, LV_ALIGN_LEFT_MID, 0, 0);

    // The caption sits UNDER the progress bar: the bar reads as the thing
    // that is happening, and the words say what it is (Stanley, 2026-12-21:
    // the loading caption belongs below the bar).
    loader.caption = lv_label_create(loader.root);
    lv_label_set_text(loader.caption, "Starting...");
    lv_obj_set_style_text_font(loader.caption, lv_widgets_resolved_font(LV_WIDGETS_FONT_BODY), 0);
    lv_obj_set_style_text_color(loader.caption, lv_color_hex(muted), 0);
    lv_obj_set_style_margin_top(loader.caption, 12, 0);

    watching_loader_set_active(loader, true);

    return loader;
}

void watching_loader_set_caption(const WatchingLoader &loader, const char *caption) {
    if (!loader.caption) return;
    const char *text = caption && *caption ? caption : "Starting...";
    if (std::strcmp(lv_label_get_text(loader.caption), text) != 0) {
        lv_label_set_text(loader.caption, text);
    }
}

void watching_loader_set_active(WatchingLoader &loader, bool active) {
    if (loader.active == active) return;
    loader.active = active;
    loader.completing = false;
    if (!active) {
        if (loader.progress_timer) {
            lv_timer_delete(loader.progress_timer);
            loader.progress_timer = nullptr;
        }
        if (loader.fill) lv_anim_delete(loader.fill, nullptr);
        if (loader.mark) lv_anim_delete(loader.mark, nullptr);
        return;
    }
    if (loader.mark) start_mark_animation(loader.mark);
    start_progress_animation(loader);
}

void watching_loader_set_accent(const WatchingLoader &loader, uint32_t accent) {
    if (loader.fill) lv_obj_set_style_bg_color(loader.fill, lv_color_hex(accent), 0);
}

void watching_loader_complete(WatchingLoader &loader) {
    if (!loader.fill) return;
    loader.active = false;
    loader.completing = true;
    if (loader.progress_timer) {
        lv_timer_delete(loader.progress_timer);
        loader.progress_timer = nullptr;
    }
    if (loader.mark) lv_anim_delete(loader.mark, nullptr);
    lv_anim_delete(loader.fill, nullptr);
    animate_fill_to(loader.fill, kTrackWidth, 240);
}

void watching_loader_apply_theme(const WatchingLoader &loader, uint32_t bg, uint32_t fg,
                                 uint32_t muted) {
    if (!loader.root) return;
    lv_obj_set_style_bg_color(loader.root, lv_color_hex(bg), 0);
    if (loader.brand) lv_obj_set_style_text_color(loader.brand, lv_color_hex(fg), 0);
    if (loader.caption) lv_obj_set_style_text_color(loader.caption, lv_color_hex(muted), 0);
    if (loader.track) lv_obj_set_style_bg_color(loader.track, lv_color_hex(muted), 0);
}

void watching_loader_destroy(WatchingLoader &loader) {
    if (loader.progress_timer) {
        lv_timer_delete(loader.progress_timer);
        loader.progress_timer = nullptr;
    }
    if (loader.fill) lv_anim_delete(loader.fill, nullptr);
    if (loader.mark) lv_anim_delete(loader.mark, nullptr);
    if (loader.root) lv_obj_delete(loader.root);
    loader = {};
}
