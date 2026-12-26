#pragma once

#include <gtk/gtk.h>
#include <adwaita.h>

G_BEGIN_DECLS

#define ORION_TYPE_LIQUID_GLASS_VIEW (orion_liquid_glass_view_get_type())
G_DECLARE_FINAL_TYPE(OrionLiquidGlassView, orion_liquid_glass_view, ORION, LIQUID_GLASS_VIEW, GtkWidget)

OrionLiquidGlassView* orion_liquid_glass_view_new(void);

void orion_liquid_glass_view_set_content(OrionLiquidGlassView* self, GtkWidget* content);
GtkWidget* orion_liquid_glass_view_get_content(OrionLiquidGlassView* self);

void orion_liquid_glass_view_set_top_bar(OrionLiquidGlassView* self, GtkWidget* top_bar);
GtkWidget* orion_liquid_glass_view_get_top_bar(OrionLiquidGlassView* self);

void orion_liquid_glass_view_set_extend_content_to_top_edge(OrionLiquidGlassView* self, gboolean extend);
gboolean orion_liquid_glass_view_get_extend_content_to_top_edge(OrionLiquidGlassView* self);
float orion_liquid_glass_view_get_visible_top_bar_height(OrionLiquidGlassView* self);

// Sets GPU-composited rubberband overscroll translation (in logical pixels) applied to content.
void orion_liquid_glass_view_set_overscroll_offset(OrionLiquidGlassView* self, double offset_x, double offset_y);
double orion_liquid_glass_view_get_overscroll_offset_y(OrionLiquidGlassView* self);

// Sets the seamless page background color shown behind rubberband overscroll (pass NULL for theme default).
void orion_liquid_glass_view_set_overscroll_background(OrionLiquidGlassView* self, const GdkRGBA* color);

// Sets the seamless page top-edge background color painted behind the titlebar strip
// (pass NULL for theme default — OLED black in dark mode, white in light mode).
void orion_liquid_glass_view_set_bar_background(OrionLiquidGlassView* self, const GdkRGBA* color);

// Sets GPU-composited finger-tracked pinch-out scale (1.0 = normal, < 1.0 = shrinking toward Tab Overview).
void orion_liquid_glass_view_set_pinch_scale(OrionLiquidGlassView* self, double scale);
double orion_liquid_glass_view_get_pinch_scale(OrionLiquidGlassView* self);

// Renders a real-time GPU macOS Tahoe Liquid Glass card sampling bg_node at rect.
void orion_liquid_glass_append_card(
    GtkSnapshot* snapshot,
    GskRenderNode* bg_node,
    float viewport_w,
    float viewport_h,
    const graphene_rect_t* rect,
    float radius,
    float opacity,
    gboolean dark);

#define ORION_TYPE_WALLPAPER_GLASS (orion_wallpaper_glass_get_type())
G_DECLARE_FINAL_TYPE(OrionWallpaperGlass, orion_wallpaper_glass, ORION, WALLPAPER_GLASS, GtkWidget)

OrionWallpaperGlass* orion_wallpaper_glass_new(void);
void orion_wallpaper_glass_set_child(OrionWallpaperGlass* self, GtkWidget* child);
GtkWidget* orion_wallpaper_glass_get_child(OrionWallpaperGlass* self);

G_END_DECLS
