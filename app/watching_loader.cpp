/* SPDX-License-Identifier: MIT */
#include "watching_loader.hpp"

#include "resources.h"
#include "widgets/fonts.hpp"

#include <cstring>

static constexpr uint32_t kAmber = 0xF59E0B;
static constexpr int32_t kMarkSize = 120;
static constexpr int32_t kTrackWidth = 280;
static constexpr int32_t kTrackHeight = 6;
static constexpr int32_t kSegmentWidth = 84;
static constexpr uint32_t kMarkDurationMs = 3200;
static constexpr uint32_t kSweepDurationMs = 1400;

static const void *kWatchingMarkFrames[] = {
    &watching_mark_00, &watching_mark_01, &watching_mark_02, &watching_mark_03,
    &watching_mark_04, &watching_mark_05, &watching_mark_06, &watching_mark_07,
    &watching_mark_08, &watching_mark_09, &watching_mark_10, &watching_mark_11,
    &watching_mark_12, &watching_mark_13, &watching_mark_14, &watching_mark_15,
    &watching_mark_16, &watching_mark_17, &watching_mark_18, &watching_mark_19,
    &watching_mark_20, &watching_mark_21, &watching_mark_22, &watching_mark_23,
};

static void sweep_segment(void *obj, int32_t value) {
    lv_obj_set_x(static_cast<lv_obj_t *>(obj), value);
}

static void start_mark_animation(lv_obj_t *mark) {
    lv_animimg_set_src(mark, kWatchingMarkFrames,
                       sizeof(kWatchingMarkFrames) / sizeof(kWatchingMarkFrames[0]));
    lv_animimg_set_duration(mark, kMarkDurationMs);
    lv_animimg_set_repeat_count(mark, LV_ANIM_REPEAT_INFINITE);
    lv_animimg_start(mark);
}

static void start_sweep_animation(lv_obj_t *segment) {
    lv_obj_align(segment, LV_ALIGN_LEFT_MID, 0, 0);
    lv_anim_t sweep;
    lv_anim_init(&sweep);
    lv_anim_set_var(&sweep, segment);
    lv_anim_set_values(&sweep, 0, kTrackWidth - kSegmentWidth);
    lv_anim_set_duration(&sweep, kSweepDurationMs);
    lv_anim_set_reverse_duration(&sweep, kSweepDurationMs);
    lv_anim_set_repeat_count(&sweep, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&sweep, lv_anim_path_ease_in_out);
    lv_anim_set_exec_cb(&sweep, sweep_segment);
    lv_anim_start(&sweep);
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

    loader.caption = lv_label_create(loader.root);
    lv_label_set_text(loader.caption, "Loading...");
    lv_obj_set_style_text_font(loader.caption, lv_widgets_resolved_font(LV_WIDGETS_FONT_BODY), 0);
    lv_obj_set_style_text_color(loader.caption, lv_color_hex(muted), 0);

    loader.track = lv_obj_create(loader.root);
    lv_obj_set_size(loader.track, kTrackWidth, kTrackHeight);
    lv_obj_set_style_bg_color(loader.track, lv_color_hex(muted), 0);
    lv_obj_set_style_bg_opa(loader.track, LV_OPA_30, 0);
    lv_obj_set_style_border_width(loader.track, 0, 0);
    lv_obj_set_style_pad_all(loader.track, 0, 0);
    lv_obj_set_style_radius(loader.track, kTrackHeight / 2, 0);
    lv_obj_set_scrollable(loader.track, false);
    lv_obj_set_clickable(loader.track, false);

    loader.segment = lv_obj_create(loader.track);
    lv_obj_set_size(loader.segment, kSegmentWidth, kTrackHeight);
    lv_obj_set_style_bg_color(loader.segment, lv_color_hex(kAmber), 0);
    lv_obj_set_style_bg_opa(loader.segment, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(loader.segment, 0, 0);
    lv_obj_set_style_pad_all(loader.segment, 0, 0);
    lv_obj_set_style_radius(loader.segment, kTrackHeight / 2, 0);
    lv_obj_set_scrollable(loader.segment, false);
    lv_obj_set_clickable(loader.segment, false);
    lv_obj_align(loader.segment, LV_ALIGN_LEFT_MID, 0, 0);
    watching_loader_set_active(loader, true);

    return loader;
}

void watching_loader_set_caption(const WatchingLoader &loader, const char *caption) {
    if (!loader.caption) return;
    const char *text = caption && *caption ? caption : "Loading...";
    if (std::strcmp(lv_label_get_text(loader.caption), text) != 0) {
        lv_label_set_text(loader.caption, text);
    }
}

void watching_loader_set_active(WatchingLoader &loader, bool active) {
    if (loader.active == active) return;
    loader.active = active;
    if (!active) {
        if (loader.segment) lv_anim_delete(loader.segment, nullptr);
        if (loader.mark) lv_anim_delete(loader.mark, nullptr);
        return;
    }
    if (loader.mark) start_mark_animation(loader.mark);
    if (loader.segment) start_sweep_animation(loader.segment);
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
    if (loader.segment) lv_anim_delete(loader.segment, nullptr);
    if (loader.mark) lv_anim_delete(loader.mark, nullptr);
    if (loader.root) lv_obj_delete(loader.root);
    loader = {};
}
