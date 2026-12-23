/* SPDX-License-Identifier: MIT */
#include "roon_loader.hpp"

#include "listening_loader.hpp"
#include "widgets/fonts.hpp"

#include <algorithm>
#include <cmath>

namespace {

// The Roon mark from listening.im's RoonMark SVG, ported through Stack-chan's
// shared/firmware/src/roon_mark.cpp: a 48x48 viewBox holding a left half-disc
// (centre 20,24 radius 15) and four waveform pills on its right. The pills
// breathe in length around their own vertical centre on the listening.im
// wave's first four timings, exactly like Stack-chan's idle loading mark.
struct PillGeo {
    float x, y, h;
};
constexpr int kPillCount = 4;
constexpr PillGeo kPills[kPillCount] = {
    {26.0f, 11.0f, 26.0f},
    {32.4f, 17.5f, 13.0f},
    {38.8f, 14.0f, 20.0f},
    {44.6f, 20.5f, 7.0f},
};
constexpr float kDiscCx = 20.0f;
constexpr float kDiscCy = 24.0f;
constexpr float kDiscR = 15.0f;
constexpr float kPillWidth = 3.2f;
constexpr float kPillRadius = 1.6f;
constexpr float kViewBox = 48.0f;

constexpr int32_t kMarkBox = 120;
constexpr float kMarkScale = 2.5f;
constexpr int32_t kTrackWidth = 280;
constexpr int32_t kTrackHeight = 6;
constexpr uint32_t kFrameMs = 33;  // ~30 fps

int32_t nearest(float v) { return static_cast<int32_t>(v >= 0.0f ? v + 0.5f : v - 0.5f); }

void layout_mark(RoonLoader &loader) {
    const float cx = kMarkBox / 2.0f;
    const float cy = kMarkBox / 2.0f;
    const float half = kViewBox / 2.0f;
    const int32_t disc_cx = nearest(cx + (kDiscCx - half) * kMarkScale);
    const int32_t disc_cy = nearest(cy + (kDiscCy - half) * kMarkScale);
    const int32_t disc_r = nearest(kDiscR * kMarkScale);
    if (loader.disc_clip) {
        lv_obj_set_pos(loader.disc_clip, disc_cx - disc_r, disc_cy - disc_r);
        lv_obj_set_size(loader.disc_clip, disc_r, disc_r * 2);
    }
    if (loader.disc) {
        lv_obj_set_size(loader.disc, disc_r * 2, disc_r * 2);
    }
    for (int i = 0; i < kPillCount; i++) {
        const PillGeo &p = kPills[i];
        loader.pill_x[i] = nearest(cx + (p.x - half) * kMarkScale);
        loader.pill_y[i] = nearest(cy + (p.y - half) * kMarkScale);
        loader.pill_w[i] = std::max<int32_t>(1, nearest(kPillWidth * kMarkScale));
        loader.pill_full_h[i] = std::max<int32_t>(1, nearest(p.h * kMarkScale));
    }
}

void draw_pills(RoonLoader &loader) {
    const uint32_t elapsed = lv_tick_get() - loader.start_ms;
    const int32_t base_radius =
        std::max<int32_t>(1, nearest(kPillRadius * kMarkScale));
    for (int i = 0; i < kPillCount; i++) {
        lv_obj_t *pill = loader.pills[i];
        if (!pill) continue;
        const float sy = listening_loader_wave_scale_y(i, elapsed);
        const int32_t full_h = loader.pill_full_h[i];
        int32_t h = static_cast<int32_t>(static_cast<float>(full_h) * sy + 0.5f);
        if (h < 2) h = 2;
        if (h > full_h) h = full_h;
        const int32_t top = loader.pill_y[i] + (full_h - h) / 2;
        int32_t r = base_radius;
        if (r > loader.pill_w[i] / 2) r = loader.pill_w[i] / 2;
        if (r > h / 2) r = h / 2;
        lv_obj_set_pos(pill, loader.pill_x[i], top);
        lv_obj_set_size(pill, loader.pill_w[i], h);
        lv_obj_set_style_radius(pill, r, 0);
    }
}

void tick(lv_timer_t *timer) {
    auto *loader = static_cast<RoonLoader *>(lv_timer_get_user_data(timer));
    if (loader) draw_pills(*loader);
}

void fill_exec(void *obj, int32_t value) {
    lv_obj_set_width(static_cast<lv_obj_t *>(obj), value);
}

void start_fill(RoonLoader &loader) {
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

RoonLoader roon_loader_create(lv_obj_t *parent, uint32_t bg, uint32_t fg,
                              uint32_t muted, uint32_t accent, bool opaque) {
    RoonLoader loader;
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

    // The half-disc: a clipped left half of a full circle, so it needs no
    // background-coloured mask and stays correct in both themes.
    loader.disc_clip = lv_obj_create(loader.mark);
    lv_obj_remove_style_all(loader.disc_clip);
    lv_obj_set_scrollable(loader.disc_clip, false);
    lv_obj_set_clickable(loader.disc_clip, false);
    loader.disc = lv_obj_create(loader.disc_clip);
    lv_obj_remove_style_all(loader.disc);
    lv_obj_set_pos(loader.disc, 0, 0);
    lv_obj_set_style_bg_color(loader.disc, lv_color_hex(fg), 0);
    lv_obj_set_style_bg_opa(loader.disc, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(loader.disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_scrollable(loader.disc, false);
    lv_obj_set_clickable(loader.disc, false);

    for (int i = 0; i < kPillCount; i++) {
        lv_obj_t *pill = lv_obj_create(loader.mark);
        lv_obj_remove_style_all(pill);
        lv_obj_set_style_bg_color(pill, lv_color_hex(fg), 0);
        lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
        lv_obj_set_clickable(pill, false);
        lv_obj_set_scrollable(pill, false);
        loader.pills[i] = pill;
    }
    layout_mark(loader);

    loader.brand = lv_label_create(loader.root);
    lv_label_set_text(loader.brand, "Roon");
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

void roon_loader_set_active(RoonLoader &loader, bool active) {
    if (!loader.root || loader.active == active) return;
    loader.active = active;
    if (active) {
        lv_obj_set_hidden(loader.root, false);
        loader.start_ms = lv_tick_get();
        draw_pills(loader);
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

void roon_loader_apply_theme(RoonLoader &loader, uint32_t bg, uint32_t fg,
                             uint32_t muted) {
    if (!loader.root) return;
    lv_obj_set_style_bg_color(loader.root, lv_color_hex(bg), 0);
    if (loader.disc) lv_obj_set_style_bg_color(loader.disc, lv_color_hex(fg), 0);
    for (lv_obj_t *pill : loader.pills) {
        if (pill) lv_obj_set_style_bg_color(pill, lv_color_hex(fg), 0);
    }
    if (loader.brand) lv_obj_set_style_text_color(loader.brand, lv_color_hex(fg), 0);
    if (loader.track) lv_obj_set_style_bg_color(loader.track, lv_color_hex(muted), 0);
    if (loader.caption) lv_obj_set_style_text_color(loader.caption, lv_color_hex(muted), 0);
}

void roon_loader_destroy(RoonLoader &loader) {
    roon_loader_set_active(loader, false);
    if (loader.root) {
        lv_obj_delete(loader.root);
        loader.root = nullptr;
    }
    loader = {};
}
