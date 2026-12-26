#pragma once

#include <gtk/gtk.h>
#include <pango/pango.h>

#include <cstdint>

namespace cirruskit {

enum class GlassStyle {
    Spotlight, // Elevated Command Bar / Spotlight Tahoe smoked glass card
    Sheet,     // Floating modal dialog sheet (Settings, Clear Data, Task Manager)
    Section,   // Grouped macOS System Settings card well
    Popover,   // Anchored Liquid Glass popover inner container
    Pill,      // Floating capsule / segmented thumb / button pill
    Recessed,  // Recessed dark glass well (segmented track, input field, slider track)
};

struct Palette {
    bool dark = true;

    GdkRGBA surface_top;
    GdkRGBA surface_bottom;
    GdkRGBA well_fill;
    GdkRGBA rim_top;
    GdkRGBA rim_bottom;
    GdkRGBA hairline;
    GdkRGBA shadow_ambient;
    GdkRGBA shadow_contact;

    GdkRGBA text_primary;
    GdkRGBA text_secondary;
    GdkRGBA text_tertiary;

    GdkRGBA accent_green;       // Apple Tahoe active switch emerald
    GdkRGBA accent_destructive; // Apple Tahoe destructive red
    GdkRGBA hover_sheen;
    GdkRGBA press_overlay;
    GdkRGBA focus_ring;
};

// Detects dark mode cleanly from #main-window.orion-dark or AdwStyleManager.
bool is_dark_for_widget(GtkWidget* widget);

// Returns cohesive Apple macOS Tahoe OLED Dark / Crisp Light design tokens.
Palette palette_for(bool dark);

// Builds (or fetches from a tiny bounded LRU cache) a true Apple continuous-curvature
// squircle GskPath (G2 smooth cubic Bezier transitions instead of circular arcs).
// Returned GskPath* is ref'd — caller must call gsk_path_unref().
GskPath* build_squircle_path(const graphene_rect_t* rect, float radius);

// GPU-only squircle fill via GSK path node (zero Cairo CPU rasterization).
void draw_squircle_fill(
    GtkSnapshot* snapshot,
    const graphene_rect_t* rect,
    float radius,
    const GdkRGBA* color);

// GPU-only squircle vertical linear gradient fill.
void draw_squircle_gradient(
    GtkSnapshot* snapshot,
    const graphene_rect_t* rect,
    float radius,
    const GdkRGBA* top_color,
    const GdkRGBA* bottom_color);

// GPU-only directional specular rim stroke (catches top light like Tahoe Liquid Glass).
void draw_squircle_rim(
    GtkSnapshot* snapshot,
    const graphene_rect_t* rect,
    float radius,
    float stroke_width,
    const GdkRGBA* top_color,
    const GdkRGBA* bottom_color);

// Renders a complete multi-layer Apple macOS Tahoe GPU glass surface:
// ambient + contact shadow, squircle smoked luminance gradient, directional specular rim,
// and spring-interpolated hover sheen / press / focus halo.
void draw_glass_surface(
    GtkSnapshot* snapshot,
    const graphene_rect_t* rect,
    float radius,
    GlassStyle style,
    bool dark,
    float hover_t = 0.0f,
    float press_t = 0.0f,
    float focus_t = 0.0f);

// GPU glyph-atlas text rendering via PangoLayout -> GskTextNode (no GtkLabel widget needed).
void draw_pango_text(
    GtkSnapshot* snapshot,
    GtkWidget* widget,
    const char* text,
    float x,
    float y,
    float max_width,
    float height,
    const GdkRGBA* color,
    float font_size_pt,
    PangoWeight weight = PANGO_WEIGHT_NORMAL,
    PangoAlignment align = PANGO_ALIGN_LEFT,
    bool ellipsize = true);

// Measures plain text width/height in logical px for layout sizing.
void measure_pango_text(
    GtkWidget* widget,
    const char* text,
    float font_size_pt,
    PangoWeight weight,
    float* out_w,
    float* out_h);

} // namespace cirruskit
