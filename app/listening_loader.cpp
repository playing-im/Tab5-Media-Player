/* SPDX-License-Identifier: MIT */
#include "listening_loader.hpp"

#include "widgets/fonts.hpp"

#include <cmath>

namespace {

// The Listening.im mark (src/components/ListeningMark.tsx, public/favicon.svg
// and src/styles/globals.css): five bars on a 64x64 viewBox, all centred on
// y=32, each a 5.4-wide pill (rx 2.7), in the family's five hues.
constexpr int kBarCount = 5;
struct BarGeo {
    float x, y, h;
    uint32_t rgb;
};
constexpr BarGeo kBars[kBarCount] = {
    {11.7f, 22.5f, 19.0f, 0xA97CF0},  // violet
    {20.5f, 17.0f, 30.0f, 0x53A3F2},  // blue
    {29.3f, 11.0f, 42.0f, 0x37C695},  // green
    {38.1f, 18.5f, 27.0f, 0xEFA831},  // amber
    {46.9f, 23.5f, 17.0f, 0x70707A},  // grey
};

// The wave's per-bar timing: durations and negative delays from
// listening.im's globals.css.
struct Timing {
    uint16_t duration_ms;
    int16_t delay_ms;
};
constexpr Timing kTimings[kBarCount] = {
    {1700, -50},
    {2100, -700},
    {1500, -1200},
    {2300, -350},
    {1900, -1600},
};

constexpr float kBarWidth = 5.4f;
constexpr float kViewBox = 64.0f;
constexpr float kKeyOffsets[5] = {0.00f, 0.28f, 0.52f, 0.74f, 1.00f};
constexpr float kKeyValues[5] = {1.00f, 0.34f, 0.82f, 0.26f, 1.00f};
constexpr float kEaseX1 = 0.42f;
constexpr float kEaseY1 = 0.00f;
constexpr float kEaseX2 = 0.58f;
constexpr float kEaseY2 = 1.00f;

constexpr int32_t kMarkBox = 120;
constexpr float kMarkScale = 2.5f;
constexpr int32_t kTrackWidth = 280;
constexpr int32_t kTrackHeight = 6;
constexpr int32_t kFillWidth = 96;
constexpr uint32_t kFrameMs = 33;  // ~30 fps

int32_t nearest(float v) { return static_cast<int32_t>(v >= 0.0f ? v + 0.5f : v - 0.5f); }

float bezierAxis(float t, float p1, float p2) {
    const float u = 1.0f - t;
    return 3.0f * u * u * t * p1 + 3.0f * u * t * t * p2 + t * t * t;
}

float easeInOut(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    float lo = 0.0f;
    float hi = 1.0f;
    for (int i = 0; i < 30; i++) {
        const float mid = (lo + hi) * 0.5f;
        if (bezierAxis(mid, kEaseX1, kEaseX2) < t) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return bezierAxis((lo + hi) * 0.5f, kEaseY1, kEaseY2);
}

float scaleYAt(int index, uint32_t elapsed_ms) {
    if (index < 0 || index >= kBarCount) return 1.0f;
    const Timing &timing = kTimings[index];
    const uint32_t duration = timing.duration_ms;
    if (duration == 0) return 1.0f;
    const int64_t shifted = static_cast<int64_t>(elapsed_ms) - timing.delay_ms;
    int64_t phase = shifted % duration;
    if (phase < 0) phase += duration;
    const float p = static_cast<float>(phase) / static_cast<float>(duration);
    int segment = 0;
    while (segment < kBarCount - 1 && p >= kKeyOffsets[segment + 1]) segment++;
    const int k = segment > 3 ? 3 : segment;
    const float from = kKeyOffsets[k];
    const float to = kKeyOffsets[k + 1];
    const float local = (p - from) / (to - from);
    const float eased = easeInOut(local);
    return kKeyValues[k] + (kKeyValues[k + 1] - kKeyValues[k]) * eased;
}

void layoutColumns(ListeningLoader &loader) {
    const float cx = kMarkBox / 2.0f;
    const float cy = kMarkBox / 2.0f;
    const float half = kViewBox / 2.0f;
    for (int i = 0; i < kBarCount; i++) {
        const BarGeo &b = kBars[i];
        const float bar_cx = cx + (b.x + kBarWidth / 2.0f - half) * kMarkScale;
        const float bar_cy = cy + (b.y + b.h / 2.0f - half) * kMarkScale;
        const int32_t rx = static_cast<int32_t>(kBarWidth * kMarkScale) / 2;
        loader.bar_w[i] = rx * 2 + 1;
        loader.bar_x[i] = nearest(bar_cx) - rx;
        loader.bar_cy[i] = nearest(bar_cy);
        loader.bar_full_h[i] = static_cast<int32_t>(b.h * kMarkScale);
    }
}

void draw_bars(ListeningLoader &loader) {
    const uint32_t elapsed = lv_tick_get() - loader.start_ms;
    for (int i = 0; i < kBarCount; i++) {
        lv_obj_t *bar = loader.bars[i];
        if (!bar) continue;
        const float sy = scaleYAt(i, elapsed);
        int32_t h = static_cast<int32_t>(loader.bar_full_h[i] * sy);
        if (h < 0) h = 0;
        const int32_t top = loader.bar_cy[i] - h / 2;
        int32_t r = loader.bar_w[i] / 2;
        const int32_t squeezed = nearest(static_cast<float>(r) * sy);
        if (squeezed < r) r = squeezed;
        if (r > h / 2) r = h / 2;
        lv_obj_set_pos(bar, loader.bar_x[i], top);
        lv_obj_set_size(bar, loader.bar_w[i], h);
        lv_obj_set_style_radius(bar, r, 0);
    }
}

void tick(lv_timer_t *timer) {
    auto *loader = static_cast<ListeningLoader *>(lv_timer_get_user_data(timer));
    if (loader) draw_bars(*loader);
}

void fill_exec(void *obj, int32_t value) {
    lv_obj_set_width(static_cast<lv_obj_t *>(obj), value);
}

void start_fill(ListeningLoader &loader) {
    if (!loader.fill) return;
    lv_anim_delete(loader.fill, nullptr);
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, loader.fill);
    lv_anim_set_values(&anim, 0, kTrackWidth);
    lv_anim_set_duration(&anim, 1200);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_in_out);
    lv_anim_set_exec_cb(&anim, fill_exec);
    lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&anim);
}

}  // namespace

float listening_loader_wave_scale_y(int index, uint32_t elapsed_ms) {
    return scaleYAt(index, elapsed_ms);
}

ListeningLoader listening_loader_create(lv_obj_t *parent, uint32_t bg, uint32_t fg,
                                        uint32_t muted, uint32_t accent, bool opaque) {
    ListeningLoader loader;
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
    lv_obj_set_hidden(loader.root, true);

    loader.mark = lv_obj_create(loader.root);
    lv_obj_remove_style_all(loader.mark);
    lv_obj_set_size(loader.mark, kMarkBox, kMarkBox);
    lv_obj_set_scrollable(loader.mark, false);
    lv_obj_set_clickable(loader.mark, false);
    layoutColumns(loader);
    for (int i = 0; i < kBarCount; i++) {
        lv_obj_t *bar = lv_obj_create(loader.mark);
        lv_obj_remove_style_all(bar);
        lv_obj_set_style_bg_color(bar, lv_color_hex(kBars[i].rgb), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_clickable(bar, false);
        lv_obj_set_scrollable(bar, false);
        loader.bars[i] = bar;
    }

    loader.brand = lv_label_create(loader.root);
    lv_label_set_text(loader.brand, "I'm Listening");
    lv_obj_set_style_text_font(loader.brand, lv_widgets_resolved_font(LV_WIDGETS_FONT_TITLE), 0);
    lv_obj_set_style_text_color(loader.brand, lv_color_hex(fg), 0);

    loader.track = lv_obj_create(loader.root);
    lv_obj_remove_style_all(loader.track);
    lv_obj_set_size(loader.track, kTrackWidth, kTrackHeight);
    lv_obj_set_style_bg_color(loader.track, lv_color_hex(muted), 0);
    lv_obj_set_style_bg_opa(loader.track, LV_OPA_30, 0);
    lv_obj_set_style_radius(loader.track, kTrackHeight / 2, 0);
    lv_obj_set_scrollable(loader.track, false);
    lv_obj_set_clickable(loader.track, false);

    loader.fill = lv_obj_create(loader.track);
    lv_obj_remove_style_all(loader.fill);
    lv_obj_set_size(loader.fill, 0, kTrackHeight);
    lv_obj_set_style_bg_color(loader.fill, lv_color_hex(accent), 0);
    lv_obj_set_style_bg_opa(loader.fill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(loader.fill, kTrackHeight / 2, 0);
    lv_obj_set_scrollable(loader.fill, false);
    lv_obj_set_clickable(loader.fill, false);

    loader.caption = lv_label_create(loader.root);
    lv_label_set_text(loader.caption, "Starting...");
    lv_obj_set_style_text_font(loader.caption, lv_widgets_resolved_font(LV_WIDGETS_FONT_BODY), 0);
    lv_obj_set_style_text_color(loader.caption, lv_color_hex(muted), 0);
    lv_obj_set_style_margin_top(loader.caption, 12, 0);

    return loader;
}

void listening_loader_set_active(ListeningLoader &loader, bool active) {
    if (!loader.root || loader.active == active) return;
    loader.active = active;
    if (active) {
        lv_obj_set_hidden(loader.root, false);
        loader.start_ms = lv_tick_get();
        draw_bars(loader);
        if (!loader.timer) {
            loader.timer = lv_timer_create(tick, kFrameMs, &loader);
        } else {
            lv_timer_resume(loader.timer);
        }
        start_fill(loader);
    } else {
        if (loader.timer) {
            lv_timer_delete(loader.timer);
            loader.timer = nullptr;
        }
        lv_anim_delete(loader.fill, nullptr);
        lv_obj_set_hidden(loader.root, true);
    }
}

void listening_loader_apply_theme(ListeningLoader &loader, uint32_t bg, uint32_t fg,
                                  uint32_t muted) {
    if (!loader.root) return;
    lv_obj_set_style_bg_color(loader.root, lv_color_hex(bg), 0);
    if (loader.brand) lv_obj_set_style_text_color(loader.brand, lv_color_hex(fg), 0);
    if (loader.track) lv_obj_set_style_bg_color(loader.track, lv_color_hex(muted), 0);
    if (loader.caption) lv_obj_set_style_text_color(loader.caption, lv_color_hex(muted), 0);
}

void listening_loader_destroy(ListeningLoader &loader) {
    listening_loader_set_active(loader, false);
    if (loader.root) {
        lv_obj_delete(loader.root);
        loader.root = nullptr;
    }
    loader = {};
}
