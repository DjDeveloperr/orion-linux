#include "cirrus_kit.h"

#include <adwaita.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace cirruskit {

namespace {

struct SquircleCacheEntry {
    int32_t x_q = 0;
    int32_t y_q = 0;
    int32_t w_q = 0;
    int32_t h_q = 0;
    int32_t r_q = 0;
    GskPath* path = nullptr;
    uint64_t stamp = 0;
};

constexpr size_t kSquircleCacheSize = 24;
std::array<SquircleCacheEntry, kSquircleCacheSize> g_squircle_cache{};
uint64_t g_squircle_stamp = 0;

GskPath*
create_apple_squircle_path_uncached(float x, float y, float w, float h, float radius)
{
    GskPathBuilder* b = gsk_path_builder_new();

    if (w <= 0.5f || h <= 0.5f) {
        const graphene_rect_t r0 = GRAPHENE_RECT_INIT(x, y, std::max(w, 0.0f), std::max(h, 0.0f));
        gsk_path_builder_add_rect(b, &r0);
        return gsk_path_builder_free_to_path(b);
    }

    const float half_min = 0.5f * std::min(w, h);
    const float r = std::clamp(radius, 0.0f, half_min);
    if (r <= 0.5f) {
        const graphene_rect_t r1 = GRAPHENE_RECT_INIT(x, y, w, h);
        gsk_path_builder_add_rect(b, &r1);
        return gsk_path_builder_free_to_path(b);
    }

    // Apple continuous-curvature squircle control points (Figma/iOS corner-smoothing ~0.6):
    // When r approaches half_min (true pill capsule), smoothly blend smoothing to pure semicircle
    // so capsule ends stay flawlessly round without kinks.
    const float pill_ratio = r / half_min;
    const float smooth_blend = std::clamp((0.92f - pill_ratio) / 0.25f, 0.0f, 1.0f);
    const float p = r * (1.0f + 0.28f * smooth_blend);
    const float px = std::min(p, w * 0.5f);
    const float py = std::min(p, h * 0.5f);

    // Cubic Bezier kappa for circle = 0.55228475; Apple squircle tightens the handle pull
    // slightly into the corner for seamless G2 curvature continuity.
    constexpr float kKappa = 0.55228475f;
    const float c_factor = kKappa + 0.095f * smooth_blend;
    const float cx = px * (1.0f - c_factor);
    const float cy = py * (1.0f - c_factor);

    const float x0 = x;
    const float y0 = y;
    const float x1 = x + w;
    const float y1 = y + h;

    // Start on top edge after top-left corner, trace clockwise
    gsk_path_builder_move_to(b, x0 + px, y0);
    gsk_path_builder_line_to(b, x1 - px, y0);
    // Top-right corner
    gsk_path_builder_cubic_to(b, x1 - cx, y0, x1, y0 + cy, x1, y0 + py);
    gsk_path_builder_line_to(b, x1, y1 - py);
    // Bottom-right corner
    gsk_path_builder_cubic_to(b, x1, y1 - cy, x1 - cx, y1, x1 - px, y1);
    gsk_path_builder_line_to(b, x0 + px, y1);
    // Bottom-left corner
    gsk_path_builder_cubic_to(b, x0 + cx, y1, x0, y1 - cy, x0, y1 - py);
    gsk_path_builder_line_to(b, x0, y0 + py);
    // Top-left corner
    gsk_path_builder_cubic_to(b, x0, y0 + cy, x0 + cx, y0, x0 + px, y0);
    gsk_path_builder_close(b);

    return gsk_path_builder_free_to_path(b);
}

inline int32_t
quantize_quarter(float v)
{
    return static_cast<int32_t>(std::lround(v * 4.0f));
}

} // namespace

bool
is_dark_for_widget(GtkWidget* widget)
{
    if (widget) {
        GtkRoot* root = gtk_widget_get_root(widget);
        if (root && GTK_IS_WIDGET(root)) {
            if (gtk_widget_has_css_class(GTK_WIDGET(root), "orion-dark")) {
                return true;
            }
            if (gtk_widget_has_css_class(GTK_WIDGET(root), "orion-theme-mono-light")) {
                return false;
            }
        }
    }
    AdwStyleManager* sm = adw_style_manager_get_default();
    return sm ? static_cast<bool>(adw_style_manager_get_dark(sm)) : true;
}

Palette
palette_for(bool dark)
{
    Palette p{};
    p.dark = dark;
    if (dark) {
        p.surface_top        = {0.115f, 0.118f, 0.135f, 0.93f};
        p.surface_bottom     = {0.068f, 0.070f, 0.082f, 0.95f};
        p.well_fill          = {1.0f, 1.0f, 1.0f, 0.055f};
        p.rim_top            = {1.0f, 1.0f, 1.0f, 0.22f};
        p.rim_bottom         = {1.0f, 1.0f, 1.0f, 0.07f};
        p.hairline           = {1.0f, 1.0f, 1.0f, 0.095f};
        p.shadow_ambient     = {0.0f, 0.0f, 0.0f, 0.48f};
        p.shadow_contact     = {0.0f, 0.0f, 0.0f, 0.34f};
        p.text_primary       = {0.961f, 0.961f, 0.969f, 0.96f};
        p.text_secondary     = {0.72f, 0.73f, 0.77f, 0.86f};
        p.text_tertiary      = {0.52f, 0.53f, 0.57f, 0.78f};
        p.accent_green       = {0.188f, 0.820f, 0.345f, 0.96f}; // Apple macOS Tahoe Green #30D158
        p.accent_destructive = {1.0f, 0.271f, 0.227f, 0.92f};   // Apple Red #FF453A
        p.hover_sheen        = {1.0f, 1.0f, 1.0f, 0.085f};
        p.press_overlay      = {0.0f, 0.0f, 0.0f, 0.16f};
        p.focus_ring         = {1.0f, 1.0f, 1.0f, 0.42f};
    } else {
        p.surface_top        = {0.985f, 0.985f, 0.992f, 0.94f};
        p.surface_bottom     = {0.945f, 0.948f, 0.960f, 0.96f};
        p.well_fill          = {0.0f, 0.0f, 0.0f, 0.042f};
        p.rim_top            = {1.0f, 1.0f, 1.0f, 0.88f};
        p.rim_bottom         = {0.0f, 0.0f, 0.0f, 0.10f};
        p.hairline           = {0.0f, 0.0f, 0.0f, 0.085f};
        p.shadow_ambient     = {0.0f, 0.0f, 0.0f, 0.14f};
        p.shadow_contact     = {0.0f, 0.0f, 0.0f, 0.09f};
        p.text_primary       = {0.082f, 0.086f, 0.098f, 0.96f};
        p.text_secondary     = {0.32f, 0.33f, 0.37f, 0.88f};
        p.text_tertiary      = {0.48f, 0.49f, 0.54f, 0.82f};
        p.accent_green       = {0.204f, 0.780f, 0.349f, 0.96f}; // Apple Light Green #34C759
        p.accent_destructive = {0.92f, 0.22f, 0.18f, 0.94f};
        p.hover_sheen        = {0.0f, 0.0f, 0.0f, 0.055f};
        p.press_overlay      = {0.0f, 0.0f, 0.0f, 0.10f};
        p.focus_ring         = {0.08f, 0.09f, 0.12f, 0.35f};
    }
    return p;
}

GskPath*
build_squircle_path(const graphene_rect_t* rect, float radius)
{
    if (!rect) return nullptr;
    const int32_t x_q = quantize_quarter(rect->origin.x);
    const int32_t y_q = quantize_quarter(rect->origin.y);
    const int32_t w_q = quantize_quarter(rect->size.width);
    const int32_t h_q = quantize_quarter(rect->size.height);
    const int32_t r_q = quantize_quarter(radius);

    size_t lru_idx = 0;
    uint64_t oldest_stamp = UINT64_MAX;
    for (size_t i = 0; i < kSquircleCacheSize; ++i) {
        auto& e = g_squircle_cache[i];
        if (e.path && e.x_q == x_q && e.y_q == y_q && e.w_q == w_q && e.h_q == h_q && e.r_q == r_q) {
            e.stamp = ++g_squircle_stamp;
            return gsk_path_ref(e.path);
        }
        if (!e.path) {
            lru_idx = i;
            oldest_stamp = 0;
        } else if (e.stamp < oldest_stamp) {
            oldest_stamp = e.stamp;
            lru_idx = i;
        }
    }

    GskPath* path = create_apple_squircle_path_uncached(
        rect->origin.x, rect->origin.y, rect->size.width, rect->size.height, radius);
    auto& slot = g_squircle_cache[lru_idx];
    if (slot.path) {
        gsk_path_unref(slot.path);
    }
    slot.x_q = x_q;
    slot.y_q = y_q;
    slot.w_q = w_q;
    slot.h_q = h_q;
    slot.r_q = r_q;
    slot.path = gsk_path_ref(path);
    slot.stamp = ++g_squircle_stamp;
    return path;
}

void
draw_squircle_fill(
    GtkSnapshot* snapshot,
    const graphene_rect_t* rect,
    float radius,
    const GdkRGBA* color)
{
    if (!snapshot || !rect || !color || color->alpha <= 0.001f) return;
    if (rect->size.width <= 0.5f || rect->size.height <= 0.5f) return;
    GskPath* path = build_squircle_path(rect, radius);
    gtk_snapshot_append_fill(snapshot, path, GSK_FILL_RULE_WINDING, color);
    gsk_path_unref(path);
}

void
draw_squircle_gradient(
    GtkSnapshot* snapshot,
    const graphene_rect_t* rect,
    float radius,
    const GdkRGBA* top_color,
    const GdkRGBA* bottom_color)
{
    if (!snapshot || !rect || !top_color || !bottom_color) return;
    if (rect->size.width <= 0.5f || rect->size.height <= 0.5f) return;

    GskPath* path = build_squircle_path(rect, radius);
    const GdkRGBA mask_col{1.0f, 1.0f, 1.0f, 1.0f};
    gtk_snapshot_push_mask(snapshot, GSK_MASK_MODE_ALPHA);
    gtk_snapshot_append_fill(snapshot, path, GSK_FILL_RULE_WINDING, &mask_col);
    gtk_snapshot_pop(snapshot);

    const GskColorStop stops[2] = {
        {0.0f, *top_color},
        {1.0f, *bottom_color},
    };
    const graphene_point_t p0 = GRAPHENE_POINT_INIT(rect->origin.x, rect->origin.y);
    const graphene_point_t p1 = GRAPHENE_POINT_INIT(rect->origin.x, rect->origin.y + rect->size.height);
    gtk_snapshot_append_linear_gradient(snapshot, rect, &p0, &p1, stops, 2);
    gtk_snapshot_pop(snapshot);
    gsk_path_unref(path);
}

void
draw_squircle_rim(
    GtkSnapshot* snapshot,
    const graphene_rect_t* rect,
    float radius,
    float stroke_width,
    const GdkRGBA* top_color,
    const GdkRGBA* bottom_color)
{
    if (!snapshot || !rect || !top_color || !bottom_color || stroke_width <= 0.0f) return;
    if (rect->size.width <= 1.0f || rect->size.height <= 1.0f) return;

    // Inset by half stroke width so the hairline sits cleanly inside the squircle edge
    const float inset = stroke_width * 0.5f;
    const graphene_rect_t inner = GRAPHENE_RECT_INIT(
        rect->origin.x + inset,
        rect->origin.y + inset,
        std::max(0.0f, rect->size.width - stroke_width),
        std::max(0.0f, rect->size.height - stroke_width));
    GskPath* path = build_squircle_path(&inner, std::max(0.0f, radius - inset));
    GskStroke* stroke = gsk_stroke_new(stroke_width);
    const GdkRGBA mask_col{1.0f, 1.0f, 1.0f, 1.0f};

    gtk_snapshot_push_mask(snapshot, GSK_MASK_MODE_ALPHA);
    gtk_snapshot_append_stroke(snapshot, path, stroke, &mask_col);
    gtk_snapshot_pop(snapshot);

    const GskColorStop stops[3] = {
        {0.0f, *top_color},
        {0.38f, GdkRGBA{
            (top_color->red + bottom_color->red) * 0.5f,
            (top_color->green + bottom_color->green) * 0.5f,
            (top_color->blue + bottom_color->blue) * 0.5f,
            top_color->alpha * 0.55f + bottom_color->alpha * 0.45f}},
        {1.0f, *bottom_color},
    };
    const graphene_point_t p0 = GRAPHENE_POINT_INIT(rect->origin.x, rect->origin.y);
    const graphene_point_t p1 = GRAPHENE_POINT_INIT(rect->origin.x, rect->origin.y + rect->size.height);
    gtk_snapshot_append_linear_gradient(snapshot, rect, &p0, &p1, stops, 3);
    gtk_snapshot_pop(snapshot);

    gsk_stroke_free(stroke);
    gsk_path_unref(path);
}

void
draw_glass_surface(
    GtkSnapshot* snapshot,
    const graphene_rect_t* rect,
    float radius,
    GlassStyle style,
    bool dark,
    float hover_t,
    float press_t,
    float focus_t)
{
    if (!snapshot || !rect || rect->size.width <= 1.0f || rect->size.height <= 1.0f) return;

    const Palette pal = palette_for(dark);
    const float clamped_r = std::clamp(radius, 0.0f, 0.5f * std::min(rect->size.width, rect->size.height));

    GskRoundedRect shadow_rr;
    gsk_rounded_rect_init_from_rect(&shadow_rr, rect, clamped_r);

    // 1. Elevation shadows (Spotlight & Sheet get rich Apple two-tier elevation shadows)
    if (style == GlassStyle::Spotlight || style == GlassStyle::Sheet) {
        gtk_snapshot_append_outset_shadow(
            snapshot, &shadow_rr, &pal.shadow_ambient, 0.0f, 18.0f, 0.0f, 44.0f);
        gtk_snapshot_append_outset_shadow(
            snapshot, &shadow_rr, &pal.shadow_contact, 0.0f, 3.0f, 0.0f, 10.0f);
    } else if (style == GlassStyle::Pill) {
        const GdkRGBA pill_shadow = dark
            ? GdkRGBA{0.0f, 0.0f, 0.0f, 0.28f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.12f};
        gtk_snapshot_append_outset_shadow(
            snapshot, &shadow_rr, &pill_shadow, 0.0f, 1.5f, 0.0f, 6.0f);
    }

    // 2. Interior frosted glass gradient
    GdkRGBA top_fill = pal.surface_top;
    GdkRGBA bot_fill = pal.surface_bottom;

    switch (style) {
        case GlassStyle::Spotlight:
            top_fill = dark ? GdkRGBA{0.105f, 0.108f, 0.125f, 0.93f}
                            : GdkRGBA{0.985f, 0.985f, 0.994f, 0.95f};
            bot_fill = dark ? GdkRGBA{0.055f, 0.057f, 0.068f, 0.96f}
                            : GdkRGBA{0.945f, 0.948f, 0.962f, 0.96f};
            break;
        case GlassStyle::Sheet:
            top_fill = dark ? GdkRGBA{0.095f, 0.098f, 0.112f, 0.97f}
                            : GdkRGBA{0.980f, 0.982f, 0.990f, 0.98f};
            bot_fill = dark ? GdkRGBA{0.058f, 0.060f, 0.070f, 0.98f}
                            : GdkRGBA{0.948f, 0.950f, 0.962f, 0.98f};
            break;
        case GlassStyle::Section:
            top_fill = dark ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.058f}
                            : GdkRGBA{1.0f, 1.0f, 1.0f, 0.72f};
            bot_fill = dark ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.038f}
                            : GdkRGBA{0.97f, 0.97f, 0.98f, 0.66f};
            break;
        case GlassStyle::Popover:
            top_fill = dark ? GdkRGBA{0.112f, 0.115f, 0.132f, 0.94f}
                            : GdkRGBA{0.988f, 0.988f, 0.995f, 0.96f};
            bot_fill = dark ? GdkRGBA{0.064f, 0.067f, 0.078f, 0.97f}
                            : GdkRGBA{0.948f, 0.951f, 0.964f, 0.97f};
            break;
        case GlassStyle::Pill:
            top_fill = dark ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.155f}
                            : GdkRGBA{1.0f, 1.0f, 1.0f, 0.96f};
            bot_fill = dark ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.095f}
                            : GdkRGBA{0.965f, 0.968f, 0.980f, 0.92f};
            break;
        case GlassStyle::Recessed:
            top_fill = dark ? GdkRGBA{0.0f, 0.0f, 0.0f, 0.30f}
                            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.065f};
            bot_fill = dark ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.04f}
                            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.045f};
            break;
    }

    draw_squircle_gradient(snapshot, rect, clamped_r, &top_fill, &bot_fill);

    // 3. Interactive spring hover & press overlays
    if (hover_t > 0.005f) {
        GdkRGBA hov = pal.hover_sheen;
        hov.alpha *= std::clamp(hover_t, 0.0f, 1.0f);
        draw_squircle_fill(snapshot, rect, clamped_r, &hov);
    }
    if (press_t > 0.005f) {
        GdkRGBA prs = pal.press_overlay;
        prs.alpha *= std::clamp(press_t, 0.0f, 1.0f);
        draw_squircle_fill(snapshot, rect, clamped_r, &prs);
    }

    // 4. Directional specular glass rim
    GdkRGBA rim_top = pal.rim_top;
    GdkRGBA rim_bot = pal.rim_bottom;
    if (style == GlassStyle::Section || style == GlassStyle::Recessed) {
        rim_top.alpha *= 0.55f;
        rim_bot.alpha *= 0.65f;
    }
    if (hover_t > 0.005f) {
        rim_top.alpha = std::min(1.0f, rim_top.alpha + 0.09f * hover_t);
    }
    draw_squircle_rim(snapshot, rect, clamped_r, 1.0f, &rim_top, &rim_bot);

    // 5. Crisp Apple focus halo when keyboard-focused
    if (focus_t > 0.01f) {
        GdkRGBA fcol = pal.focus_ring;
        fcol.alpha *= std::clamp(focus_t, 0.0f, 1.0f);
        draw_squircle_rim(snapshot, rect, clamped_r, 2.0f, &fcol, &fcol);
    }
}

void
draw_pango_text(
    GtkSnapshot* snapshot,
    GtkWidget* widget,
    const char* text,
    float x,
    float y,
    float max_width,
    float height,
    const GdkRGBA* color,
    float font_size_pt,
    PangoWeight weight,
    PangoAlignment align,
    bool ellipsize)
{
    if (!snapshot || !widget || !text || !*text || !color || color->alpha <= 0.001f) return;

    PangoLayout* layout = gtk_widget_create_pango_layout(widget, text);
    PangoFontDescription* desc = pango_font_description_new();
    pango_font_description_set_family(desc, "Inter, SF Pro Text, system-ui, sans-serif");
    pango_font_description_set_size(desc, static_cast<int>(std::lround(font_size_pt * PANGO_SCALE)));
    pango_font_description_set_weight(desc, weight);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_alignment(layout, align);
    if (max_width > 0.0f) {
        pango_layout_set_width(layout, static_cast<int>(std::lround(max_width * PANGO_SCALE)));
        if (ellipsize) {
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        }
    }

    int text_w = 0, text_h = 0;
    pango_layout_get_pixel_size(layout, &text_w, &text_h);
    const float draw_y = (height > 0.0f) ? (y + (height - static_cast<float>(text_h)) * 0.5f) : y;

    const graphene_point_t pt = GRAPHENE_POINT_INIT(x, draw_y);
    gtk_snapshot_save(snapshot);
    gtk_snapshot_translate(snapshot, &pt);
    gtk_snapshot_append_layout(snapshot, layout, color);
    gtk_snapshot_restore(snapshot);

    pango_font_description_free(desc);
    g_object_unref(layout);
}

void
measure_pango_text(
    GtkWidget* widget,
    const char* text,
    float font_size_pt,
    PangoWeight weight,
    float* out_w,
    float* out_h)
{
    if (!widget || !text) {
        if (out_w) *out_w = 0.0f;
        if (out_h) *out_h = 0.0f;
        return;
    }
    PangoLayout* layout = gtk_widget_create_pango_layout(widget, text);
    PangoFontDescription* desc = pango_font_description_new();
    pango_font_description_set_family(desc, "Inter, SF Pro Text, system-ui, sans-serif");
    pango_font_description_set_size(desc, static_cast<int>(std::lround(font_size_pt * PANGO_SCALE)));
    pango_font_description_set_weight(desc, weight);
    pango_layout_set_font_description(layout, desc);

    int w = 0, h = 0;
    pango_layout_get_pixel_size(layout, &w, &h);
    if (out_w) *out_w = static_cast<float>(w);
    if (out_h) *out_h = static_cast<float>(h);

    pango_font_description_free(desc);
    g_object_unref(layout);
}

} // namespace cirruskit
