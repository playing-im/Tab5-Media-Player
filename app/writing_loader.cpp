/* SPDX-License-Identifier: MIT */
#include "writing_loader.hpp"

#include "widgets/fonts.hpp"
#include "src/misc/cache/instance/lv_image_cache.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace {

constexpr int kSize = 120;
constexpr float kScale = kSize / 64.0f;
constexpr size_t kPixels = kSize * kSize;
constexpr size_t kColorBytes = kPixels * 2;
constexpr size_t kDataBytes = kColorBytes + kPixels;
constexpr uint32_t kFrameMs = 50;  // 20 fps is fluent for this slow 4.4 s cycle.
constexpr uint32_t kCycleMs = WRITING_LOADER_CYCLE_MS;

struct Rgb {
    float r, g, b;
};

Rgb rgb(uint32_t hex) {
    return {
        static_cast<float>((hex >> 16) & 0xFF),
        static_cast<float>((hex >> 8) & 0xFF),
        static_cast<float>(hex & 0xFF),
    };
}

Rgb mix(Rgb a, Rgb b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

uint16_t pack565(Rgb c) {
    const auto r = static_cast<uint16_t>(std::clamp(c.r, 0.0f, 255.0f));
    const auto g = static_cast<uint16_t>(std::clamp(c.g, 0.0f, 255.0f));
    const auto b = static_cast<uint16_t>(std::clamp(c.b, 0.0f, 255.0f));
    return static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

Rgb unpack565(uint16_t value) {
    return {
        static_cast<float>((value >> 11) & 0x1F) * 255.0f / 31.0f,
        static_cast<float>((value >> 5) & 0x3F) * 255.0f / 63.0f,
        static_cast<float>(value & 0x1F) * 255.0f / 31.0f,
    };
}

void put(WritingLoader &loader, int x, int y, Rgb color, float alpha) {
    if (!loader.mark_data || x < 0 || x >= kSize || y < 0 || y >= kSize || alpha <= 0.0f) return;
    const size_t pixel = static_cast<size_t>(y) * kSize + x;
    uint8_t *alphas = loader.mark_data + kColorBytes;
    const float source_alpha = std::clamp(alpha, 0.0f, 1.0f);
    const float destination_alpha = alphas[pixel] / 255.0f;
    const float output_alpha = source_alpha + destination_alpha * (1.0f - source_alpha);
    Rgb output = color;
    if (destination_alpha > 0.0f && output_alpha > 0.0f) {
        const uint16_t packed = static_cast<uint16_t>(loader.mark_data[pixel * 2]) |
                                (static_cast<uint16_t>(loader.mark_data[pixel * 2 + 1]) << 8);
        const Rgb destination = unpack565(packed);
        const float source_weight = source_alpha / output_alpha;
        const float destination_weight = destination_alpha * (1.0f - source_alpha) / output_alpha;
        output = {
            color.r * source_weight + destination.r * destination_weight,
            color.g * source_weight + destination.g * destination_weight,
            color.b * source_weight + destination.b * destination_weight,
        };
    }
    const uint16_t packed = pack565(output);
    loader.mark_data[pixel * 2] = packed & 0xFF;
    loader.mark_data[pixel * 2 + 1] = packed >> 8;
    alphas[pixel] = static_cast<uint8_t>(output_alpha * 255.0f + 0.5f);
}

float bezierAxis(float t, float p1, float p2) {
    const float u = 1.0f - t;
    return 3.0f * u * u * t * p1 + 3.0f * u * t * t * p2 + t * t * t;
}

float ease(float t, float x1, float y1, float x2, float y2) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    float lo = 0.0f;
    float hi = 1.0f;
    for (int i = 0; i < 24; ++i) {
        const float mid = (lo + hi) * 0.5f;
        if (bezierAxis(mid, x1, x2) < t) lo = mid;
        else hi = mid;
    }
    return bezierAxis((lo + hi) * 0.5f, y1, y2);
}

float easeInOut(float t) { return ease(t, 0.42f, 0.0f, 0.58f, 1.0f); }
float easeOut(float t) { return ease(t, 0.0f, 0.0f, 0.58f, 1.0f); }

float segmentDistance(float x, float y, float x0, float y0, float x1, float y1) {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float length2 = dx * dx + dy * dy;
    if (length2 < 0.00001f) return std::hypot(x - x0, y - y0);
    const float t = std::clamp(((x - x0) * dx + (y - y0) * dy) / length2, 0.0f, 1.0f);
    return std::hypot(x - (x0 + dx * t), y - (y0 + dy * t));
}

constexpr float kNib[6][2] = {
    {32, 10}, {46, 24}, {39, 48}, {32, 54}, {25, 48}, {18, 24},
};

float nibCoverage(float x, float y) {
    bool inside = false;
    float distance = 1000.0f;
    for (int i = 0; i < 6; ++i) {
        const int j = (i + 1) % 6;
        const float x0 = kNib[i][0], y0 = kNib[i][1];
        const float x1 = kNib[j][0], y1 = kNib[j][1];
        distance = std::min(distance, segmentDistance(x, y, x0, y0, x1, y1));
        if ((y0 > y) != (y1 > y) && x < (x1 - x0) * (y - y0) / (y1 - y0) + x0) {
            inside = !inside;
        }
    }
    return std::clamp(0.5f + (inside ? distance : -distance) * kScale, 0.0f, 1.0f);
}

float tileCoverage(float x, float y) {
    const float qx = std::fabs(x - 32.0f) - 18.0f;
    const float qy = std::fabs(y - 32.0f) - 18.0f;
    const float outside = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f));
    const float inside = std::min(std::max(qx, qy), 0.0f);
    const float distance = outside + inside - 14.0f;
    return std::clamp(0.5f - distance * kScale, 0.0f, 1.0f);
}

struct FillState {
    float scale = 0.0f;
    float opacity = 0.0f;
};

FillState fillAt(int stripe, float phase) {
    constexpr float starts[5] = {0.05f, 0.10f, 0.15f, 0.20f, 0.25f};
    constexpr float full[5] = {0.18f, 0.23f, 0.28f, 0.33f, 0.38f};
    if (stripe < 0 || stripe >= 5 || phase <= starts[stripe] || phase >= 1.0f) return {};
    if (phase < full[stripe]) {
        const float value = easeInOut((phase - starts[stripe]) / (full[stripe] - starts[stripe]));
        return {value, value};
    }
    if (phase <= 0.78f) return {1.0f, 1.0f};
    const float value = 1.0f - easeInOut((phase - 0.78f) / 0.22f);
    return {value, value};
}

float holeScaleAt(float phase) {
    if (phase <= 0.40f || phase >= 0.78f) return 1.0f;
    if (phase < 0.55f) return 1.0f + 0.45f * easeInOut((phase - 0.40f) / 0.15f);
    return 1.45f - 0.45f * easeInOut((phase - 0.55f) / 0.23f);
}

struct RippleState {
    float scale = 0.4f;
    float opacity = 0.0f;
};

RippleState rippleAt(int ripple, float phase) {
    constexpr float starts[3] = {0.55f, 0.60f, 0.65f};
    constexpr float peaks[3] = {0.65f, 0.70f, 0.75f};
    constexpr float opacities[3] = {0.75f, 0.60f, 0.45f};
    constexpr float end_scales[3] = {3.4f, 3.0f, 2.6f};
    if (ripple < 0 || ripple >= 3 || phase <= starts[ripple]) return {};
    if (phase < peaks[ripple]) {
        const float value = easeOut((phase - starts[ripple]) / (peaks[ripple] - starts[ripple]));
        return {0.4f + 0.6f * value, opacities[ripple] * value};
    }
    const float value = easeOut((phase - peaks[ripple]) / (1.0f - peaks[ripple]));
    return {
        1.0f + (end_scales[ripple] - 1.0f) * value,
        opacities[ripple] * (1.0f - value),
    };
}

void drawDisc(WritingLoader &loader, float cx, float cy, float radius, Rgb color, float opacity) {
    if (radius <= 0.0f || opacity <= 0.0f) return;
    const int min_x = std::max(0, static_cast<int>(std::floor((cx - radius - 1) * kScale)));
    const int max_x = std::min(kSize - 1, static_cast<int>(std::ceil((cx + radius + 1) * kScale)));
    const int min_y = std::max(0, static_cast<int>(std::floor((cy - radius - 1) * kScale)));
    const int max_y = std::min(kSize - 1, static_cast<int>(std::ceil((cy + radius + 1) * kScale)));
    for (int y = min_y; y <= max_y; ++y) {
        for (int x = min_x; x <= max_x; ++x) {
            const float px = (x + 0.5f) / kScale;
            const float py = (y + 0.5f) / kScale;
            const float distance = std::hypot(px - cx, py - cy);
            const float coverage = std::clamp(radius * kScale + 0.5f - distance * kScale, 0.0f, 1.0f);
            if (coverage > 0.0f) put(loader, x, y, color, opacity * coverage);
        }
    }
}

void drawRing(WritingLoader &loader, float cx, float cy, float radius, float stroke,
              Rgb color, float opacity) {
    if (radius <= 0.0f || stroke <= 0.0f || opacity <= 0.0f) return;
    const float outer = radius + stroke * 0.5f + 1.0f;
    const int min_x = std::max(0, static_cast<int>(std::floor((cx - outer) * kScale)));
    const int max_x = std::min(kSize - 1, static_cast<int>(std::ceil((cx + outer) * kScale)));
    const int min_y = std::max(0, static_cast<int>(std::floor((cy - outer) * kScale)));
    const int max_y = std::min(kSize - 1, static_cast<int>(std::ceil((cy + outer) * kScale)));
    for (int y = min_y; y <= max_y; ++y) {
        for (int x = min_x; x <= max_x; ++x) {
            const float px = (x + 0.5f) / kScale;
            const float py = (y + 0.5f) / kScale;
            const float edge = std::fabs(std::hypot(px - cx, py - cy) - radius);
            const float coverage = std::clamp(stroke * kScale * 0.5f + 0.5f - edge * kScale,
                                              0.0f, 1.0f);
            if (coverage > 0.0f) put(loader, x, y, color, opacity * coverage);
        }
    }
}

void drawSlit(WritingLoader &loader) {
    constexpr Rgb ink = {23, 22, 28};
    for (int y = static_cast<int>(33 * kScale); y <= static_cast<int>(55 * kScale); ++y) {
        for (int x = static_cast<int>(29 * kScale); x <= static_cast<int>(35 * kScale); ++x) {
            const float px = (x + 0.5f) / kScale;
            const float py = (y + 0.5f) / kScale;
            const float distance = segmentDistance(px, py, 32, 34, 32, 54);
            const float coverage = std::clamp(1.2f * kScale + 0.5f - distance * kScale,
                                              0.0f, 1.0f);
            if (coverage > 0.0f) put(loader, x, y, ink, coverage);
        }
    }
}

void render(WritingLoader &loader, uint32_t elapsed_ms) {
    if (!loader.mark_data || !loader.mark) return;
    std::memset(loader.mark_data, 0, kDataBytes);
    const float phase = static_cast<float>(elapsed_ms % kCycleMs) / kCycleMs;

    // The dark rounded tile and its subtle diagonal gradient.
    const Rgb tile_top = rgb(0x2B2833);
    const Rgb tile_bottom = rgb(0x17161C);
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const float px = (x + 0.5f) / kScale;
            const float py = (y + 0.5f) / kScale;
            const float coverage = tileCoverage(px, py);
            if (coverage <= 0.0f) continue;
            const float t = std::clamp((px * 16.0f + py * 64.0f) / (16.0f * 16.0f + 64.0f * 64.0f),
                                       0.0f, 1.0f);
            put(loader, x, y, mix(tile_top, tile_bottom, t), coverage);
        }
    }

    // Empty nib first; the five staggered ink bands then fill over it.
    const Rgb empty_nib = rgb(0x26232C);
    const Rgb stripes[5] = {
        rgb(0xA97CF0), rgb(0x53A3F2), rgb(0x37C695), rgb(0xEFA831), rgb(0x70707A),
    };
    const float stripe_x[5] = {18.0f, 23.6f, 29.2f, 34.8f, 40.4f};
    for (int y = static_cast<int>(9 * kScale); y <= static_cast<int>(55 * kScale); ++y) {
        for (int x = static_cast<int>(17 * kScale); x <= static_cast<int>(47 * kScale); ++x) {
            const float px = (x + 0.5f) / kScale;
            const float py = (y + 0.5f) / kScale;
            const float coverage = nibCoverage(px, py);
            if (coverage <= 0.0f) continue;
            put(loader, x, y, empty_nib, coverage);
            for (int stripe = 0; stripe < 5; ++stripe) {
                if (px < stripe_x[stripe] || px >= stripe_x[stripe] + 5.6f) continue;
                const FillState fill = fillAt(stripe, phase);
                const float top = 54.0f - 44.0f * fill.scale;
                if (py >= top && py <= 54.0f && fill.opacity > 0.0f) {
                    put(loader, x, y, stripes[stripe], coverage * fill.opacity);
                }
                break;
            }
        }
    }

    drawSlit(loader);
    drawDisc(loader, 32, 34, 3.0f * holeScaleAt(phase), rgb(0x17161C), 1.0f);
    const Rgb ripple_colors[3] = {rgb(0xA97CF0), rgb(0x53A3F2), rgb(0x37C695)};
    for (int ripple = 0; ripple < 3; ++ripple) {
        const RippleState state = rippleAt(ripple, phase);
        drawRing(loader, 32, 34, 5.0f * state.scale, 1.4f * state.scale,
                 ripple_colors[ripple], state.opacity);
    }

    // The pixels changed behind the same descriptor: drop the decoded entry
    // and refresh the image object without allocating another frame.
    lv_image_cache_drop(&loader.mark_dsc);
    lv_image_set_src(loader.mark, &loader.mark_dsc);
}

void tick(lv_timer_t *timer) {
    auto *loader = static_cast<WritingLoader *>(lv_timer_get_user_data(timer));
    if (loader) render(*loader, lv_tick_get() - loader->start_ms);
}

uint8_t *alloc_frame(size_t size) {
#ifdef ESP_PLATFORM
    return static_cast<uint8_t *>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#else
    return static_cast<uint8_t *>(std::malloc(size));
#endif
}

void free_frame(uint8_t *data) {
    if (!data) return;
#ifdef ESP_PLATFORM
    heap_caps_free(data);
#else
    std::free(data);
#endif
}

}  // namespace

WritingLoader writing_loader_create(lv_obj_t *parent, uint32_t bg, uint32_t fg, bool opaque) {
    WritingLoader loader;
    loader.root = lv_obj_create(parent);
    lv_obj_set_size(loader.root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(loader.root, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(loader.root, opaque ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(loader.root, 0, 0);
    lv_obj_set_style_pad_all(loader.root, 0, 0);
    lv_obj_set_style_pad_row(loader.root, 18, 0);
    lv_obj_set_scrollable(loader.root, false);
    lv_obj_set_flex_flow(loader.root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(loader.root, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(loader.root, false);
    lv_obj_set_hidden(loader.root, true);

    loader.mark_data = alloc_frame(kDataBytes);
    if (loader.mark_data) {
        loader.mark = lv_image_create(loader.root);
        lv_obj_set_size(loader.mark, kSize, kSize);
        lv_obj_set_clickable(loader.mark, false);
        loader.mark_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        loader.mark_dsc.header.cf = LV_COLOR_FORMAT_RGB565A8;
        loader.mark_dsc.header.w = kSize;
        loader.mark_dsc.header.h = kSize;
        loader.mark_dsc.header.stride = kSize * 2;
        loader.mark_dsc.data = loader.mark_data;
        loader.mark_dsc.data_size = kDataBytes;
        lv_image_set_src(loader.mark, &loader.mark_dsc);
    }

    loader.caption = lv_label_create(loader.root);
    lv_label_set_text(loader.caption, "Loading...");
    lv_obj_set_style_text_font(loader.caption, lv_widgets_resolved_font(LV_WIDGETS_FONT_BODY), 0);
    lv_obj_set_style_text_color(loader.caption, lv_color_hex(fg), 0);
    lv_obj_set_style_text_opa(loader.caption, LV_OPA_70, 0);
    return loader;
}

void writing_loader_set_caption(WritingLoader &loader, const char *caption) {
    if (!loader.caption) return;
    const char *text = caption && *caption ? caption : "Loading...";
    if (std::strcmp(lv_label_get_text(loader.caption), text) != 0) {
        lv_label_set_text(loader.caption, text);
    }
}

void writing_loader_set_active(WritingLoader &loader, bool active) {
    if (!loader.root || loader.active == active) return;
    loader.active = active;
    if (active) {
        lv_obj_set_hidden(loader.root, false);
        loader.start_ms = lv_tick_get();
        render(loader, 0);
        if (!loader.timer) loader.timer = lv_timer_create(tick, kFrameMs, &loader);
        else lv_timer_resume(loader.timer);
        return;
    }
    if (loader.timer) {
        lv_timer_delete(loader.timer);
        loader.timer = nullptr;
    }
    lv_obj_set_hidden(loader.root, true);
}

void writing_loader_destroy(WritingLoader &loader) {
    writing_loader_set_active(loader, false);
    if (loader.root) lv_obj_delete(loader.root);
    loader.root = nullptr;
    free_frame(loader.mark_data);
    loader.mark_data = nullptr;
    loader = {};
}
