#include "liquid_glass_view.h"
#include "libglass.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

struct _OrionLiquidGlassView {
    GtkWidget parent_instance;

    GtkWidget* content;
    GtkWidget* top_bar;

    gboolean extend_content_to_top_edge;
    double overscroll_x;
    double overscroll_y;
    double pinch_scale;
    GdkRGBA overscroll_bg;
    gboolean has_overscroll_bg;

    GdkRGBA bar_bg;
    GdkRGBA bar_bg_start;
    GdkRGBA bar_bg_target;
    gboolean has_bar_bg;
    gint64 bar_anim_start_us;
    guint bar_anim_tick_id;

    float last_reported_bar_h;
};

enum {
    PROP_0,
    PROP_CONTENT,
    PROP_TOP_BAR,
    PROP_EXTEND_CONTENT_TO_TOP_EDGE,
    N_PROPS,
};

enum {
    SIG_BAR_HEIGHT_CHANGED,
    N_SIGNALS,
};

static GParamSpec* properties[N_PROPS] = {nullptr};
static guint signals[N_SIGNALS] = {0};

G_DEFINE_TYPE(OrionLiquidGlassView, orion_liquid_glass_view, GTK_TYPE_WIDGET)

namespace {

// Builds a saturation color matrix matching Spotlight's saturate_color(c, amount)
// (Rec. 709 luma weights: 0.2126, 0.7152, 0.0722)
graphene_matrix_t
make_saturation_matrix(float amount)
{
    const float inv = 1.0f - amount;
    const float r = 0.2126f * inv;
    const float g = 0.7152f * inv;
    const float b = 0.0722f * inv;

    const float vals[16] = {
        r + amount, r,          r,          0.0f,
        g,          g + amount, g,          0.0f,
        b,          b,          b + amount, 0.0f,
        0.0f,       0.0f,       0.0f,       1.0f,
    };
    graphene_matrix_t m;
    graphene_matrix_init_from_float(&m, vals);
    return m;
}

// Measures a widget's own border-box in ancestor coordinates without including
// mapped child GtkPopovers (unlike gtk_widget_compute_bounds, which unions popup bounds).
bool
compute_widget_own_rect(GtkWidget* widget, GtkWidget* ancestor, graphene_rect_t* out_rect, float pad_x = 0.0f)
{
    if (!widget || !ancestor || !out_rect) {
        return false;
    }
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 0.0f || h <= 0.0f) {
        return false;
    }
    const graphene_point_t zero = GRAPHENE_POINT_INIT(0.0f, 0.0f);
    graphene_point_t origin{};
    if (!gtk_widget_compute_point(widget, ancestor, &zero, &origin)) {
        return false;
    }
    *out_rect = GRAPHENE_RECT_INIT(origin.x - pad_x, origin.y, w + pad_x * 2.0f, h);
    return true;
}

// Finds the effective visible height of the top bar (tracking GtkRevealer child animations cleanly)
float
compute_visible_top_bar_height(OrionLiquidGlassView* self)
{
    if (!self->top_bar || !gtk_widget_should_layout(self->top_bar) || !gtk_widget_get_mapped(self->top_bar)) {
        return 0.0f;
    }

    // If top_bar is a GtkOverlay wrapping a GtkRevealer (as in main_window.blp), inspect the
    // revealer's actual allocated bounds so slide-in/slide-out animations shrink the glass seamlessly.
    GtkWidget* probe = self->top_bar;
    for (GtkWidget* child = gtk_widget_get_first_child(self->top_bar);
         child != nullptr;
         child = gtk_widget_get_next_sibling(child)) {
        if (GTK_IS_REVEALER(child)) {
            if (!gtk_revealer_get_child_revealed(GTK_REVEALER(child)) &&
                !gtk_revealer_get_reveal_child(GTK_REVEALER(child))) {
                return 0.0f;
            }
            probe = child;
            break;
        }
    }

    graphene_rect_t bounds{};
    if (!compute_widget_own_rect(probe, GTK_WIDGET(self), &bounds)) {
        return 0.0f;
    }
    return std::max(0.0f, bounds.origin.y + bounds.size.height);
}

bool
is_dark_theme_active(GtkWidget* widget)
{
    AdwStyleManager* mgr = adw_style_manager_get_default();
    if (mgr && adw_style_manager_get_dark(mgr)) {
        return true;
    }
    GtkRoot* root = gtk_widget_get_root(widget);
    if (root && GTK_IS_WIDGET(root) && gtk_widget_has_css_class(GTK_WIDGET(root), "orion-dark")) {
        return true;
    }
    return false;
}

void
maybe_emit_bar_height_changed(OrionLiquidGlassView* self, float bar_h)
{
    float rounded = std::round(bar_h);
    if (std::abs(rounded - self->last_reported_bar_h) >= 1.0f) {
        self->last_reported_bar_h = rounded;
        g_signal_emit(self, signals[SIG_BAR_HEIGHT_CHANGED], 0, rounded);
    }
}

GtkOverlay*
find_content_overlay(GtkWidget* content)
{
    if (!content) return nullptr;
    if (GTK_IS_OVERLAY(content)) {
        return GTK_OVERLAY(content);
    }
    for (GtkWidget* ch = gtk_widget_get_first_child(content);
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        if (GTK_IS_OVERLAY(ch)) {
            return GTK_OVERLAY(ch);
        }
    }
    return nullptr;
}

float
get_pill_scale(GtkWidget* widget)
{
    if (!widget) return 1.0f;
    gpointer raw = g_object_get_data(G_OBJECT(widget), "orion-pill-scale");
    if (!raw) return 1.0f;
    int milli = GPOINTER_TO_INT(raw);
    return std::clamp(static_cast<float>(milli) / 1000.0f, 0.25f, 1.40f);
}

float
get_pill_tx(GtkWidget* widget)
{
    if (!widget) return 0.0f;
    gpointer raw = g_object_get_data(G_OBJECT(widget), "orion-pill-tx");
    if (!raw) return 0.0f;
    int milli = GPOINTER_TO_INT(raw);
    return std::clamp(static_cast<float>(milli) / 1000.0f, -300.0f, 300.0f);
}

// Clean matte macOS Tahoe Safari capsule renderer for solid-bar fallback (zero glossy plastic sheen).
void
append_matte_toolbar_pill(
    GtkSnapshot* snapshot,
    const graphene_rect_t* rect,
    float radius,
    bool dark)
{
    if (!snapshot || !rect || rect->size.width <= 2.0f || rect->size.height <= 2.0f) {
        return;
    }

    const float clamped_radius = std::min(radius, std::min(rect->size.width, rect->size.height) * 0.5f);
    GskRoundedRect rrect;
    gsk_rounded_rect_init_from_rect(&rrect, rect, clamped_radius);

    // 1. Subtle flat matte smoked fill matching macOS Tahoe Safari dark/light toolbar capsules
    gtk_snapshot_push_rounded_clip(snapshot, &rrect);
    {
        const GdkRGBA fill = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.085f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.055f};
        gtk_snapshot_append_color(snapshot, &fill, rect);
    }
    gtk_snapshot_pop(snapshot);

    // 2. Whisper-subtle uniform 1px matte hairline border (no bright top sheen)
    {
        const float widths[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        const GdkRGBA border = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.10f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.08f};
        const GdkRGBA colors[4] = {border, border, border, border};
        gtk_snapshot_append_border(snapshot, &rrect, widths, colors);
    }
}

// True macOS Tahoe Safari floating Liquid Glass toolbar capsule: real GPU frosted backdrop blur
// + subtle vibrancy saturation sampling live scrolling webpage pixels directly behind each pill.
void
append_toolbar_liquid_glass_pill(
    GtkSnapshot* snapshot,
    GskRenderNode* bg_node,
    float viewport_w,
    float viewport_h,
    const graphene_rect_t* rect,
    float radius,
    bool dark)
{
    if (!snapshot || !rect || rect->size.width <= 2.0f || rect->size.height <= 2.0f) {
        return;
    }

    const float clamped_radius = std::min(radius, std::min(rect->size.width, rect->size.height) * 0.5f);
    GskRoundedRect rrect;
    gsk_rounded_rect_init_from_rect(&rrect, rect, clamped_radius);

    // 1. Soft ambient elevation shadow so floating glass pills lift cleanly over scrolled content
    {
        const GdkRGBA shadow_col = dark
            ? GdkRGBA{0.0f, 0.0f, 0.0f, 0.22f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.09f};
        gtk_snapshot_append_outset_shadow(
            snapshot,
            &rrect,
            &shadow_col,
            0.0f,
            1.5f,
            0.0f,
            8.0f);
    }

    // 2. Frosted matte glass interior sampling live webpage content underneath
    gtk_snapshot_push_rounded_clip(snapshot, &rrect);
    {
        const float pad = 32.0f;
        const graphene_rect_t pad_rect = GRAPHENE_RECT_INIT(
            rect->origin.x - pad,
            rect->origin.y - pad,
            rect->size.width + pad * 2.0f,
            rect->size.height + pad * 2.0f);
        const GdkRGBA floor_bg = dark
            ? GdkRGBA{0.07f, 0.07f, 0.08f, 1.0f}
            : GdkRGBA{0.96f, 0.96f, 0.98f, 1.0f};

        const graphene_matrix_t sat = make_saturation_matrix(dark ? 1.24f : 1.18f);
        const graphene_vec4_t zero_offset = *graphene_vec4_zero();
        gtk_snapshot_push_color_matrix(snapshot, &sat, &zero_offset);
        gtk_snapshot_push_blur(snapshot, 18.0);

        gtk_snapshot_append_color(snapshot, &floor_bg, &pad_rect);
        if (bg_node && viewport_w > 1.0f && viewport_h > 1.0f) {
            gtk_snapshot_push_clip(snapshot, &pad_rect);
            gtk_snapshot_append_node(snapshot, bg_node);
            gtk_snapshot_pop(snapshot);
        }

        gtk_snapshot_pop(snapshot); // blur
        gtk_snapshot_pop(snapshot); // color matrix

        // Clean matte translucent smoked tint (no glossy top plastic glare)
        const GdkRGBA tint = dark
            ? GdkRGBA{0.11f, 0.11f, 0.13f, 0.56f}
            : GdkRGBA{0.97f, 0.97f, 0.99f, 0.64f};
        gtk_snapshot_append_color(snapshot, &tint, rect);
    }
    gtk_snapshot_pop(snapshot);

    // 3. Crisp uniform 1px matte hairline rim
    {
        const float widths[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        const GdkRGBA border = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.14f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.10f};
        const GdkRGBA colors[4] = {border, border, border, border};
        gtk_snapshot_append_border(snapshot, &rrect, widths, colors);
    }
}

// Frosted matte capsule renderer for floating gesture pills (side-swipe, pull-to-refresh, zoom HUD).
void
append_liquid_glass_pill(
    GtkSnapshot* snapshot,
    GskRenderNode* bg_node,
    float viewport_w,
    float viewport_h,
    const graphene_rect_t* rect,
    float radius,
    float opacity,
    bool dark)
{
    if (!snapshot || !rect || rect->size.width <= 2.0f || rect->size.height <= 2.0f || opacity <= 0.005f) {
        return;
    }

    const bool push_op = (opacity < 0.999f);
    if (push_op) {
        gtk_snapshot_push_opacity(snapshot, std::clamp(opacity, 0.0f, 1.0f));
    }

    const float clamped_radius = std::min(radius, std::min(rect->size.width, rect->size.height) * 0.5f);
    GskRoundedRect rrect;
    gsk_rounded_rect_init_from_rect(&rrect, rect, clamped_radius);

    // 1. Soft matte elevation shadow
    {
        const GdkRGBA shadow_col = dark
            ? GdkRGBA{0.0f, 0.0f, 0.0f, 0.24f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.10f};
        gtk_snapshot_append_outset_shadow(
            snapshot,
            &rrect,
            &shadow_col,
            0.0f,
            2.0f,
            0.0f,
            10.0f);
    }

    // 2. Rounded frosted matte glass interior sampling live webpage behind the pill
    gtk_snapshot_push_rounded_clip(snapshot, &rrect);
    {
        const float pad = 36.0f;
        const graphene_rect_t pad_rect = GRAPHENE_RECT_INIT(
            rect->origin.x - pad,
            rect->origin.y - pad,
            rect->size.width + pad * 2.0f,
            rect->size.height + pad * 2.0f);
        const GdkRGBA floor_bg = dark
            ? GdkRGBA{0.08f, 0.08f, 0.09f, 1.0f}
            : GdkRGBA{0.96f, 0.96f, 0.98f, 1.0f};

        const graphene_matrix_t sat = make_saturation_matrix(dark ? 1.15f : 1.10f);
        const graphene_vec4_t zero_offset = *graphene_vec4_zero();
        gtk_snapshot_push_color_matrix(snapshot, &sat, &zero_offset);
        gtk_snapshot_push_blur(snapshot, 20.0);

        gtk_snapshot_append_color(snapshot, &floor_bg, &pad_rect);
        if (bg_node && viewport_w > 1.0f && viewport_h > 1.0f) {
            gtk_snapshot_push_clip(snapshot, &pad_rect);
            gtk_snapshot_append_node(snapshot, bg_node);
            gtk_snapshot_pop(snapshot);
        }

        gtk_snapshot_pop(snapshot); // blur
        gtk_snapshot_pop(snapshot); // color matrix

        // Clean matte smoked tint (no glossy top sheen gradient)
        const GdkRGBA tint = dark
            ? GdkRGBA{0.10f, 0.10f, 0.12f, 0.74f}
            : GdkRGBA{0.98f, 0.98f, 0.99f, 0.82f};
        gtk_snapshot_append_color(snapshot, &tint, rect);
    }
    gtk_snapshot_pop(snapshot);

    // 3. Subtle uniform 1px matte hairline rim
    {
        const float widths[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        const GdkRGBA border = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.12f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.09f};
        const GdkRGBA colors[4] = {border, border, border, border};
        gtk_snapshot_append_border(snapshot, &rrect, widths, colors);
    }

    if (push_op) {
        gtk_snapshot_pop(snapshot);
    }
}

bool
has_visible_child(GtkWidget* container)
{
    for (GtkWidget* ch = gtk_widget_get_first_child(container);
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        if (gtk_widget_get_visible(ch) && gtk_widget_get_mapped(ch)) {
            return true;
        }
    }
    return false;
}

bool
is_toolbar_glass_pill(GtkWidget* w)
{
    const char* name = gtk_widget_get_name(w);
    if (name) {
        // Match address_and_search (the zero-padding GtkOverlay wrapping #address-entry)
        // so the glass capsule aligns flush with #address-entry's full outer border-box
        // rather than its padded inner GtkText content-box.
        if (std::strcmp(name, "show-sidebar") == 0 ||
            std::strcmp(name, "address_and_search") == 0) {
            return true;
        }
    }
    if (gtk_widget_has_css_class(w, "orion-nav-cluster") ||
        gtk_widget_has_css_class(w, "orion-toolbar-actions")) {
        return has_visible_child(w);
    }
    return false;
}

void
render_toolbar_glass_pills_recursive(
    GtkWidget* node,
    GtkWidget* view_widget,
    GtkSnapshot* snapshot,
    GskRenderNode* bg_node,
    float viewport_w,
    float viewport_h,
    bool bar_dark,
    bool use_frosted_glass)
{
    if (!node || !gtk_widget_get_visible(node) || !gtk_widget_get_mapped(node)) {
        return;
    }
    if (is_toolbar_glass_pill(node)) {
        const float pad_x =
            (gtk_widget_has_css_class(node, "orion-nav-cluster") ||
             (gtk_widget_has_css_class(node, "orion-toolbar-actions") &&
              !gtk_widget_has_css_class(node, "orion-menu-pill")))
            ? 2.0f
            : 0.0f;
        graphene_rect_t pill_rect{};
        if (compute_widget_own_rect(node, view_widget, &pill_rect, pad_x) &&
            pill_rect.size.width > 4.0f && pill_rect.size.height > 4.0f) {
            const float radius = std::min(pill_rect.size.width, pill_rect.size.height) * 0.5f;
            if (use_frosted_glass && bg_node) {
                append_toolbar_liquid_glass_pill(
                    snapshot, bg_node, viewport_w, viewport_h, &pill_rect, radius, bar_dark);
            } else {
                append_matte_toolbar_pill(snapshot, &pill_rect, radius, bar_dark);
            }
        }
        return; // Don't double-paint nested children of a pill
    }
    for (GtkWidget* ch = gtk_widget_get_first_child(node);
         ch != nullptr;
         ch = gtk_widget_get_next_sibling(ch)) {
        render_toolbar_glass_pills_recursive(
            ch, view_widget, snapshot, bg_node, viewport_w, viewport_h, bar_dark, use_frosted_glass);
    }
}

bool
rgba_is_dark(const GdkRGBA& c)
{
    const float luma = 0.2126f * c.red + 0.7152f * c.green + 0.0722f * c.blue;
    return luma < 0.50f;
}

void
sync_top_bar_contrast_class(OrionLiquidGlassView* self, bool bar_dark)
{
    if (!self->top_bar) return;
    if (bar_dark) {
        if (gtk_widget_has_css_class(self->top_bar, "orion-bar-light")) {
            gtk_widget_remove_css_class(self->top_bar, "orion-bar-light");
        }
        if (!gtk_widget_has_css_class(self->top_bar, "orion-bar-dark")) {
            gtk_widget_add_css_class(self->top_bar, "orion-bar-dark");
        }
    } else {
        if (gtk_widget_has_css_class(self->top_bar, "orion-bar-dark")) {
            gtk_widget_remove_css_class(self->top_bar, "orion-bar-dark");
        }
        if (!gtk_widget_has_css_class(self->top_bar, "orion-bar-light")) {
            gtk_widget_add_css_class(self->top_bar, "orion-bar-light");
        }
    }
}

GdkRGBA
effective_default_bar_bg(GtkWidget* widget)
{
    return is_dark_theme_active(widget)
        ? GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f}
        : GdkRGBA{1.0f, 1.0f, 1.0f, 1.0f};
}

constexpr gint64 kBarColorAnimDurationUs = 75000; // 75ms crisp real-time Safari header tint glide

gboolean
on_bar_color_anim_tick(GtkWidget* widget, GdkFrameClock* frame_clock, gpointer /*user_data*/)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    const gint64 now = frame_clock ? gdk_frame_clock_get_frame_time(frame_clock) : g_get_monotonic_time();
    if (self->bar_anim_start_us == 0) {
        self->bar_anim_start_us = now;
    }
    const double raw_t = std::clamp(
        static_cast<double>(now - self->bar_anim_start_us) / static_cast<double>(kBarColorAnimDurationUs),
        0.0, 1.0);
    const double inv = 1.0 - raw_t;
    const float t = static_cast<float>(1.0 - inv * inv * inv); // ease-out cubic

    self->bar_bg.red   = self->bar_bg_start.red   + (self->bar_bg_target.red   - self->bar_bg_start.red)   * t;
    self->bar_bg.green = self->bar_bg_start.green + (self->bar_bg_target.green - self->bar_bg_start.green) * t;
    self->bar_bg.blue  = self->bar_bg_start.blue  + (self->bar_bg_target.blue  - self->bar_bg_start.blue)  * t;
    self->bar_bg.alpha = 1.0f;

    gtk_widget_queue_draw(widget);

    if (raw_t >= 1.0) {
        self->bar_bg = self->bar_bg_target;
        self->bar_anim_tick_id = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

} // namespace

static void
orion_liquid_glass_view_measure(
    GtkWidget* widget,
    GtkOrientation orientation,
    int for_size,
    int* minimum,
    int* natural,
    int* minimum_baseline,
    int* natural_baseline)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    int content_min = 0, content_nat = 0;
    int top_min = 0, top_nat = 0;

    if (self->content && gtk_widget_should_layout(self->content)) {
        gtk_widget_measure(self->content, orientation, for_size, &content_min, &content_nat, nullptr, nullptr);
    }
    if (self->top_bar && gtk_widget_should_layout(self->top_bar)) {
        gtk_widget_measure(self->top_bar, orientation, for_size, &top_min, &top_nat, nullptr, nullptr);
    }

    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
        *minimum = std::max(content_min, top_min);
        *natural = std::max(content_nat, top_nat);
    } else {
        *minimum = content_min + top_min;
        *natural = content_nat + top_nat;
    }

    if (minimum_baseline) *minimum_baseline = -1;
    if (natural_baseline) *natural_baseline = -1;
}

static void
orion_liquid_glass_view_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    int top_height = 0;

    if (self->top_bar && gtk_widget_should_layout(self->top_bar)) {
        int top_min = 0, top_nat = 0;
        gtk_widget_measure(self->top_bar, GTK_ORIENTATION_VERTICAL, width, &top_min, &top_nat, nullptr, nullptr);
        top_height = std::clamp(top_nat, top_min, std::max(height, top_min));

        GtkAllocation top_alloc = {0, 0, width, top_height};
        gtk_widget_size_allocate(self->top_bar, &top_alloc, -1);
    }

    if (self->content && gtk_widget_should_layout(self->content)) {
        // Full-bleed viewport: offscreen/scrolled webpage content passes directly underneath
        // each individual floating Liquid Glass toolbar control (zero full-bar blur strip!).
        const int content_y = self->extend_content_to_top_edge
            ? 0
            : std::clamp(top_height, 0, height);
        GtkAllocation content_alloc = {
            0,
            content_y,
            width,
            std::max(0, height - content_y),
        };
        gtk_widget_size_allocate(self->content, &content_alloc, baseline);
    }

    const float visible_h = static_cast<float>(top_height);
    maybe_emit_bar_height_changed(self, visible_h);
}

static void
orion_liquid_glass_view_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 0.0f || h <= 0.0f) {
        return;
    }

    const bool dark = is_dark_theme_active(widget);
    const bool is_pinching = (self->pinch_scale < 0.999);
    const float pinch_s = static_cast<float>(std::clamp(self->pinch_scale, 0.85, 1.0));
    if (is_pinching) {
        // Pure lightweight GPU scale over solid OLED black (zero offscreen rounded-mask stall!)
        const GdkRGBA overview_bg = dark
            ? GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f}
            : GdkRGBA{0.96f, 0.96f, 0.97f, 1.0f};
        const graphene_rect_t full_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);
        gtk_snapshot_append_color(snapshot, &overview_bg, &full_rect);

        const graphene_point_t center = GRAPHENE_POINT_INIT(w * 0.5f, h * 0.5f);
        const graphene_point_t neg_center = GRAPHENE_POINT_INIT(-w * 0.5f, -h * 0.5f);
        gtk_snapshot_save(snapshot);
        gtk_snapshot_translate(snapshot, &center);
        gtk_snapshot_scale(snapshot, pinch_s, pinch_s);
        gtk_snapshot_translate(snapshot, &neg_center);
    }

    const bool has_overscroll = (std::abs(self->overscroll_x) > 0.05 || std::abs(self->overscroll_y) > 0.05);
    const float bar_h = compute_visible_top_bar_height(self);
    const float content_top = self->extend_content_to_top_edge ? 0.0f : bar_h;

    const GdkRGBA default_bg = effective_default_bar_bg(widget);
    const GdkRGBA active_bar_bg = (self->has_bar_bg || self->bar_anim_tick_id != 0)
        ? self->bar_bg
        : default_bg;
    const bool bar_dark = (self->has_bar_bg || self->bar_anim_tick_id != 0)
        ? rgba_is_dark(active_bar_bg)
        : dark;

    // Seamless page-matched backdrop behind rubberband overscroll (use bar_bg on pull-down so
    // the revealed top strip flows seamlessly out of the titlebar with zero seam!)
    const GdkRGBA page_bg = (self->overscroll_y > 0.05 && (self->has_bar_bg || self->bar_anim_tick_id != 0))
        ? active_bar_bg
        : (self->has_overscroll_bg ? self->overscroll_bg : active_bar_bg);

    const graphene_rect_t content_rect = GRAPHENE_RECT_INIT(
        0.0f, content_top, w, std::max(0.0f, h - content_top));

    // Locate page_content_overlay (which may be self->content or its direct child page_content_overlay inside page_content_box)
    GtkOverlay* content_overlay = find_content_overlay(self->content);
    GtkWidget* overlay_main_child = content_overlay ? gtk_overlay_get_child(content_overlay) : nullptr;

    auto is_visible_glass_overlay_child = [](GtkWidget* child, GtkWidget*& out_card_widget, float& out_opacity, float& out_scale) -> bool {
        out_card_widget = nullptr;
        out_opacity = 0.0f;
        out_scale = 1.0f;
        if (!child || !gtk_widget_get_visible(child) || !gtk_widget_get_mapped(child)) {
            return false;
        }
        if (gtk_widget_has_css_class(child, "orion-swipe-pill")) {
            float op = static_cast<float>(gtk_widget_get_opacity(child));
            if (op <= 0.005f) return false;
            out_card_widget = child;
            out_opacity = op;
            out_scale = get_pill_scale(child);
            return true;
        }
        if (GTK_IS_REVEALER(child) && g_strcmp0(gtk_widget_get_name(child), "zoom-hud-revealer") == 0) {
            if (!gtk_revealer_get_reveal_child(GTK_REVEALER(child))) {
                return false;
            }
            GtkWidget* inner = gtk_revealer_get_child(GTK_REVEALER(child));
            if (!inner || !gtk_widget_get_visible(inner)) return false;
            float op = static_cast<float>(gtk_widget_get_opacity(child) * gtk_widget_get_opacity(inner));
            if (op <= 0.005f) return false;
            out_card_widget = inner;
            out_opacity = op;
            out_scale = 1.0f;
            return true;
        }
        return false;
    };

    bool has_visible_glass_pill = false;
    if (content_overlay && overlay_main_child) {
        for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(content_overlay));
             ch != nullptr;
             ch = gtk_widget_get_next_sibling(ch)) {
            if (ch == overlay_main_child) continue;
            GtkWidget* card_w = nullptr;
            float op = 0.0f;
            float sc = 1.0f;
            if (is_visible_glass_overlay_child(ch, card_w, op, sc)) {
                has_visible_glass_pill = true;
                break;
            }
        }
    }

    GtkRoot* root = gtk_widget_get_root(widget);
    const bool high_contrast =
        (root && GTK_IS_WIDGET(root) && gtk_widget_has_css_class(GTK_WIDGET(root), "orion-hc"));

    // 1. Capture live webpage content cleanly and build backdrop_node for per-control Liquid Glass
    GskRenderNode* backdrop_node = nullptr;
    if (self->content && gtk_widget_get_visible(self->content)) {
        if (content_overlay && overlay_main_child && (has_overscroll || has_visible_glass_pill)) {
            // Prime GTK4's parent render-node cache for self->content before snapshotting overlay children directly
            {
                GtkSnapshot* prime_snap = gtk_snapshot_new();
                gtk_widget_snapshot_child(widget, self->content, prime_snap);
                if (GskRenderNode* prime_node = gtk_snapshot_free_to_node(prime_snap)) {
                    gsk_render_node_unref(prime_node);
                }
            }

            graphene_point_t overlay_origin = GRAPHENE_POINT_INIT(0.0f, content_top);
            const graphene_point_t zero_pt = GRAPHENE_POINT_INIT(0.0f, 0.0f);
            if (!gtk_widget_compute_point(GTK_WIDGET(content_overlay), widget, &zero_pt, &overlay_origin)) {
                overlay_origin = GRAPHENE_POINT_INIT(0.0f, content_top);
            }

            // Capture only the webpage subtree (overlay_main_child) in view coordinates
            GtkSnapshot* page_snap = gtk_snapshot_new();
            gtk_snapshot_save(page_snap);
            gtk_snapshot_translate(page_snap, &overlay_origin);
            gtk_widget_snapshot_child(GTK_WIDGET(content_overlay), overlay_main_child, page_snap);
            gtk_snapshot_restore(page_snap);
            GskRenderNode* content_node = gtk_snapshot_free_to_node(page_snap);

            // Build the composited webpage backdrop (with overscroll translation + page_bg gap fill)
            GtkSnapshot* scene_snap = gtk_snapshot_new();
            if (has_overscroll) {
                gtk_snapshot_append_color(scene_snap, &page_bg, &content_rect);
            }
            if (content_node) {
                if (has_overscroll) {
                    const graphene_point_t delta = GRAPHENE_POINT_INIT(
                        static_cast<float>(self->overscroll_x),
                        static_cast<float>(self->overscroll_y));
                    gtk_snapshot_push_clip(scene_snap, &content_rect);
                    gtk_snapshot_save(scene_snap);
                    gtk_snapshot_translate(scene_snap, &delta);
                    gtk_snapshot_append_node(scene_snap, content_node);
                    gtk_snapshot_restore(scene_snap);
                    gtk_snapshot_pop(scene_snap);
                } else {
                    gtk_snapshot_append_node(scene_snap, content_node);
                }
                gsk_render_node_unref(content_node);
            }

            backdrop_node = gtk_snapshot_free_to_node(scene_snap);
            if (backdrop_node) {
                gtk_snapshot_append_node(snapshot, backdrop_node);
            }

            // Composite overlay children (swipe pills, top-pinned pull-to-refresh, zoom HUD, link pill)
            // in un-translated overlay space with smooth GPU scale-up & real Liquid Glass refraction.
            for (GtkWidget* ch = gtk_widget_get_first_child(GTK_WIDGET(content_overlay));
                 ch != nullptr;
                 ch = gtk_widget_get_next_sibling(ch)) {
                if (ch == overlay_main_child || !gtk_widget_get_visible(ch)) {
                    continue;
                }

                GtkWidget* card_w = nullptr;
                float card_op = 0.0f;
                float card_scale = 1.0f;
                const bool is_glass_pill = is_visible_glass_overlay_child(ch, card_w, card_op, card_scale);

                graphene_rect_t pill_rect{};
                bool have_bounds = is_glass_pill &&
                                   gtk_widget_compute_bounds(card_w, widget, &pill_rect) &&
                                   pill_rect.size.width > 2.0f && pill_rect.size.height > 2.0f;
                const float pill_tx = is_glass_pill ? get_pill_tx(card_w) : 0.0f;
                const bool apply_tx = have_bounds && std::abs(pill_tx) > 0.05f;
                const bool apply_scale = have_bounds && std::abs(card_scale - 1.0f) > 0.003f;

                if (apply_tx || apply_scale) {
                    gtk_snapshot_save(snapshot);
                    if (apply_tx) {
                        const graphene_point_t tx_pt = GRAPHENE_POINT_INIT(pill_tx, 0.0f);
                        gtk_snapshot_translate(snapshot, &tx_pt);
                    }
                    if (apply_scale) {
                        const graphene_point_t center = GRAPHENE_POINT_INIT(
                            pill_rect.origin.x + pill_rect.size.width * 0.5f,
                            pill_rect.origin.y + pill_rect.size.height * 0.5f);
                        const graphene_point_t neg_center = GRAPHENE_POINT_INIT(-center.x, -center.y);
                        gtk_snapshot_translate(snapshot, &center);
                        gtk_snapshot_scale(snapshot, card_scale, card_scale);
                        gtk_snapshot_translate(snapshot, &neg_center);
                    }
                }

                if (!high_contrast && backdrop_node && have_bounds) {
                    const float radius = std::min(pill_rect.size.width, pill_rect.size.height) * 0.5f;
                    append_liquid_glass_pill(
                        snapshot, backdrop_node, w, h, &pill_rect, radius, card_op, dark);
                }

                gtk_snapshot_save(snapshot);
                gtk_snapshot_translate(snapshot, &overlay_origin);
                gtk_widget_snapshot_child(GTK_WIDGET(content_overlay), ch, snapshot);
                gtk_snapshot_restore(snapshot);

                if (apply_tx || apply_scale) {
                    gtk_snapshot_restore(snapshot);
                }
            }
        } else if (!self->extend_content_to_top_edge) {
            // Direct scanout fast path: skip intermediate GskRenderNode wrapper so
            // GtkGraphicsOffload can scan out WebKit DMABuf surfaces directly to Wayland/DCP.
            gtk_widget_snapshot_child(widget, self->content, snapshot);
        } else {
            // Fast path: no overscroll and no gesture pills visible
            GtkSnapshot* content_snap = gtk_snapshot_new();
            gtk_widget_snapshot_child(widget, self->content, content_snap);
            backdrop_node = gtk_snapshot_free_to_node(content_snap);
            if (backdrop_node) {
                gtk_snapshot_append_node(snapshot, backdrop_node);
            }
        }
    }

    // 2. Floating macOS Tahoe Safari Liquid Glass toolbar (true live scroll-under when
    //    extend_content_to_top_edge is active, or seamless page-matched fallback otherwise)
    if (self->top_bar && gtk_widget_get_visible(self->top_bar) && bar_h > 0.5f) {
        if (self->extend_content_to_top_edge) {
            // Very gentle progressive top-edge feather scrim over live scrolling webpage
            // (soft enough that solid extended sticky/fixed headers stay seamless underneath)
            const float scrim_h = bar_h + 6.0f;
            const graphene_rect_t scrim_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, scrim_h);
            const graphene_point_t grad_start = GRAPHENE_POINT_INIT(0.0f, 0.0f);
            const graphene_point_t grad_end = GRAPHENE_POINT_INIT(0.0f, scrim_h);
            const GskColorStop stops[3] = {
                {0.00f, {active_bar_bg.red, active_bar_bg.green, active_bar_bg.blue, 0.22f}},
                {0.58f, {active_bar_bg.red, active_bar_bg.green, active_bar_bg.blue, 0.06f}},
                {1.00f, {active_bar_bg.red, active_bar_bg.green, active_bar_bg.blue, 0.00f}},
            };
            gtk_snapshot_append_linear_gradient(snapshot, &scrim_rect, &grad_start, &grad_end, stops, 3);

            if (!high_contrast) {
                render_toolbar_glass_pills_recursive(
                    self->top_bar, widget, snapshot, backdrop_node, w, h, bar_dark, /*use_frosted_glass=*/true);
            }
        } else {
            const graphene_rect_t bar_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, bar_h);
            gtk_snapshot_append_color(snapshot, &active_bar_bg, &bar_rect);

            if (!high_contrast) {
                render_toolbar_glass_pills_recursive(
                    self->top_bar, widget, snapshot, backdrop_node, w, h, bar_dark, /*use_frosted_glass=*/false);
            }
        }
    }

    if (backdrop_node) {
        gsk_render_node_unref(backdrop_node);
    }

    // 3. Snapshot floating titlebar control icons & URL entry text cleanly on top of their capsules
    if (self->top_bar && gtk_widget_get_visible(self->top_bar)) {
        gtk_widget_snapshot_child(widget, self->top_bar, snapshot);
    }

    if (is_pinching) {
        gtk_snapshot_restore(snapshot);
    }
}

static void
orion_liquid_glass_view_dispose(GObject* object)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(object);
    if (self->bar_anim_tick_id != 0) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->bar_anim_tick_id);
        self->bar_anim_tick_id = 0;
    }
    g_clear_pointer(&self->content, gtk_widget_unparent);
    g_clear_pointer(&self->top_bar, gtk_widget_unparent);
    G_OBJECT_CLASS(orion_liquid_glass_view_parent_class)->dispose(object);
}

static void
orion_liquid_glass_view_get_property(GObject* object, guint prop_id, GValue* value, GParamSpec* pspec)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(object);
    switch (prop_id) {
        case PROP_CONTENT:
            g_value_set_object(value, self->content);
            break;
        case PROP_TOP_BAR:
            g_value_set_object(value, self->top_bar);
            break;
        case PROP_EXTEND_CONTENT_TO_TOP_EDGE:
            g_value_set_boolean(value, self->extend_content_to_top_edge);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_liquid_glass_view_set_property(GObject* object, guint prop_id, const GValue* value, GParamSpec* pspec)
{
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(object);
    switch (prop_id) {
        case PROP_CONTENT:
            orion_liquid_glass_view_set_content(self, GTK_WIDGET(g_value_get_object(value)));
            break;
        case PROP_TOP_BAR:
            orion_liquid_glass_view_set_top_bar(self, GTK_WIDGET(g_value_get_object(value)));
            break;
        case PROP_EXTEND_CONTENT_TO_TOP_EDGE:
            orion_liquid_glass_view_set_extend_content_to_top_edge(self, g_value_get_boolean(value));
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_liquid_glass_view_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(orion_liquid_glass_view_parent_class)->map(widget);
    OrionLiquidGlassView* self = ORION_LIQUID_GLASS_VIEW(widget);
    if (self->top_bar) {
        const bool bar_dark = self->has_bar_bg
            ? rgba_is_dark(self->bar_bg_target)
            : is_dark_theme_active(widget);
        sync_top_bar_contrast_class(self, bar_dark);
    }
}

static void
orion_liquid_glass_view_class_init(OrionLiquidGlassViewClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);

    object_class->dispose = orion_liquid_glass_view_dispose;
    object_class->get_property = orion_liquid_glass_view_get_property;
    object_class->set_property = orion_liquid_glass_view_set_property;

    widget_class->measure = orion_liquid_glass_view_measure;
    widget_class->size_allocate = orion_liquid_glass_view_size_allocate;
    widget_class->map = orion_liquid_glass_view_map;
    widget_class->snapshot = orion_liquid_glass_view_snapshot;

    properties[PROP_CONTENT] = g_param_spec_object(
        "content", nullptr, nullptr, GTK_TYPE_WIDGET,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    properties[PROP_TOP_BAR] = g_param_spec_object(
        "top-bar", nullptr, nullptr, GTK_TYPE_WIDGET,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    properties[PROP_EXTEND_CONTENT_TO_TOP_EDGE] = g_param_spec_boolean(
        "extend-content-to-top-edge", nullptr, nullptr, FALSE,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    g_object_class_install_properties(object_class, N_PROPS, properties);

    signals[SIG_BAR_HEIGHT_CHANGED] = g_signal_new(
        "bar-height-changed",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_LAST,
        0,
        nullptr, nullptr, nullptr,
        G_TYPE_NONE, 1, G_TYPE_FLOAT);
}

static void
orion_liquid_glass_view_init(OrionLiquidGlassView* self)
{
    self->extend_content_to_top_edge = FALSE;
    self->overscroll_x = 0.0;
    self->overscroll_y = 0.0;
    self->pinch_scale = 1.0;
    self->overscroll_bg = GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f};
    self->has_overscroll_bg = FALSE;
    self->bar_bg = GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f};
    self->bar_bg_start = self->bar_bg;
    self->bar_bg_target = self->bar_bg;
    self->has_bar_bg = FALSE;
    self->bar_anim_start_us = 0;
    self->bar_anim_tick_id = 0;
    self->last_reported_bar_h = -1.0f;
    gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_HIDDEN);
}

OrionLiquidGlassView*
orion_liquid_glass_view_new(void)
{
    return ORION_LIQUID_GLASS_VIEW(g_object_new(ORION_TYPE_LIQUID_GLASS_VIEW, nullptr));
}

void
orion_liquid_glass_view_set_content(OrionLiquidGlassView* self, GtkWidget* content)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    if (self->content == content) return;

    g_clear_pointer(&self->content, gtk_widget_unparent);
    self->content = content;
    if (self->content) {
        if (self->top_bar) {
            gtk_widget_insert_before(self->content, GTK_WIDGET(self), self->top_bar);
        } else {
            gtk_widget_set_parent(self->content, GTK_WIDGET(self));
        }
    }
    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_CONTENT]);
}

GtkWidget*
orion_liquid_glass_view_get_content(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), nullptr);
    return self->content;
}

void
orion_liquid_glass_view_set_top_bar(OrionLiquidGlassView* self, GtkWidget* top_bar)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    if (self->top_bar == top_bar) return;

    g_clear_pointer(&self->top_bar, gtk_widget_unparent);
    self->top_bar = top_bar;
    if (self->top_bar) {
        gtk_widget_set_parent(self->top_bar, GTK_WIDGET(self));
        const bool bar_dark = self->has_bar_bg
            ? rgba_is_dark(self->bar_bg_target)
            : is_dark_theme_active(GTK_WIDGET(self));
        sync_top_bar_contrast_class(self, bar_dark);
    }
    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_TOP_BAR]);
}

GtkWidget*
orion_liquid_glass_view_get_top_bar(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), nullptr);
    return self->top_bar;
}

float
orion_liquid_glass_view_get_visible_top_bar_height(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), 0.0f);
    return self->extend_content_to_top_edge ? compute_visible_top_bar_height(self) : 0.0f;
}

void
orion_liquid_glass_view_set_extend_content_to_top_edge(OrionLiquidGlassView* self, gboolean extend)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    extend = !!extend;
    if (self->extend_content_to_top_edge == extend) return;
    self->extend_content_to_top_edge = extend;
    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), properties[PROP_EXTEND_CONTENT_TO_TOP_EDGE]);
}

gboolean
orion_liquid_glass_view_get_extend_content_to_top_edge(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), TRUE);
    return self->extend_content_to_top_edge;
}

void
orion_liquid_glass_view_set_overscroll_offset(OrionLiquidGlassView* self, double offset_x, double offset_y)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    if (std::abs(self->overscroll_x - offset_x) < 0.01 &&
        std::abs(self->overscroll_y - offset_y) < 0.01) {
        return;
    }
    self->overscroll_x = offset_x;
    self->overscroll_y = offset_y;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

double
orion_liquid_glass_view_get_overscroll_offset_y(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), 0.0);
    return self->overscroll_y;
}

void
orion_liquid_glass_view_set_pinch_scale(OrionLiquidGlassView* self, double scale)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    double clamped = std::clamp(scale, 0.55, 1.0);
    if (std::abs(self->pinch_scale - clamped) < 0.0005) {
        return;
    }
    self->pinch_scale = clamped;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

double
orion_liquid_glass_view_get_pinch_scale(OrionLiquidGlassView* self)
{
    g_return_val_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self), 1.0);
    return self->pinch_scale;
}

void
orion_liquid_glass_view_set_overscroll_background(OrionLiquidGlassView* self, const GdkRGBA* color)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    if (!color) {
        if (self->has_overscroll_bg) {
            self->has_overscroll_bg = FALSE;
            gtk_widget_queue_draw(GTK_WIDGET(self));
        }
        return;
    }
    if (self->has_overscroll_bg &&
        std::abs(self->overscroll_bg.red - color->red) < 0.002f &&
        std::abs(self->overscroll_bg.green - color->green) < 0.002f &&
        std::abs(self->overscroll_bg.blue - color->blue) < 0.002f &&
        std::abs(self->overscroll_bg.alpha - color->alpha) < 0.002f) {
        return;
    }
    self->overscroll_bg = *color;
    self->has_overscroll_bg = TRUE;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

void
orion_liquid_glass_view_set_bar_background(OrionLiquidGlassView* self, const GdkRGBA* color)
{
    g_return_if_fail(ORION_IS_LIQUID_GLASS_VIEW(self));
    GtkWidget* w = GTK_WIDGET(self);
    const GdkRGBA default_bg = effective_default_bar_bg(w);
    const bool had_custom = (self->has_bar_bg || self->bar_anim_tick_id != 0);
    const GdkRGBA current = had_custom ? self->bar_bg : default_bg;
    const GdkRGBA target = color ? GdkRGBA{color->red, color->green, color->blue, 1.0f} : default_bg;
    const bool next_has_bar_bg = (color != nullptr);

    sync_top_bar_contrast_class(self, next_has_bar_bg ? rgba_is_dark(target) : is_dark_theme_active(w));

    const bool same_target =
        (self->has_bar_bg == next_has_bar_bg) &&
        std::abs(self->bar_bg_target.red - target.red) < 0.004f &&
        std::abs(self->bar_bg_target.green - target.green) < 0.004f &&
        std::abs(self->bar_bg_target.blue - target.blue) < 0.004f;
    if (same_target) {
        return;
    }

    self->has_bar_bg = next_has_bar_bg;
    self->bar_bg_start = current;
    self->bar_bg_target = target;
    self->bar_anim_start_us = 0;

    if (!gtk_widget_get_mapped(w)) {
        self->bar_bg = target;
        if (self->bar_anim_tick_id != 0) {
            gtk_widget_remove_tick_callback(w, self->bar_anim_tick_id);
            self->bar_anim_tick_id = 0;
        }
        gtk_widget_queue_draw(w);
        return;
    }

    if (self->bar_anim_tick_id == 0) {
        self->bar_anim_tick_id = gtk_widget_add_tick_callback(w, on_bar_color_anim_tick, nullptr, nullptr);
    }
    gtk_widget_queue_draw(w);
}

void
orion_liquid_glass_append_card(
    GtkSnapshot* snapshot,
    GskRenderNode* bg_node,
    float viewport_w,
    float viewport_h,
    const graphene_rect_t* rect,
    float radius,
    float opacity,
    gboolean dark)
{
    if (!snapshot || !rect || rect->size.width <= 2.0f || rect->size.height <= 2.0f || opacity <= 0.005f) {
        return;
    }

    const bool push_op = (opacity < 0.999f);
    if (push_op) {
        gtk_snapshot_push_opacity(snapshot, std::clamp(opacity, 0.0f, 1.0f));
    }

    const float clamped_radius = std::min(radius, std::min(rect->size.width, rect->size.height) * 0.5f);
    GskRoundedRect rrect;
    gsk_rounded_rect_init_from_rect(&rrect, rect, clamped_radius);

    // 1. Soft floating ambient drop shadow
    {
        const GdkRGBA shadow_col = dark
            ? GdkRGBA{0.0f, 0.0f, 0.0f, 0.62f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.20f};
        gtk_snapshot_append_outset_shadow(
            snapshot,
            &rrect,
            &shadow_col,
            0.0f,
            dark ? 16.0f : 12.0f,
            0.0f,
            dark ? 44.0f : 32.0f);
    }

    // 2. Rounded Tahoe Liquid Glass interior
    gtk_snapshot_push_rounded_clip(snapshot, &rrect);
    {
        // 2a. Real-time GPU frosted backdrop blur sampling bg_node
        const float pad = 72.0f;
        const graphene_rect_t pad_rect = GRAPHENE_RECT_INIT(
            rect->origin.x - pad,
            rect->origin.y - pad,
            rect->size.width + pad * 2.0f,
            rect->size.height + pad * 2.0f);
        const GdkRGBA floor_bg = dark
            ? GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f}
            : GdkRGBA{0.96f, 0.96f, 0.98f, 1.0f};

        const graphene_matrix_t sat = make_saturation_matrix(dark ? 1.32f : 1.24f);
        const graphene_vec4_t zero_offset = *graphene_vec4_zero();
        gtk_snapshot_push_color_matrix(snapshot, &sat, &zero_offset);
        gtk_snapshot_push_blur(snapshot, 44.0);

        // Solid floor guarantees zero transparent edge artifacts around the blur kernel
        gtk_snapshot_append_color(snapshot, &floor_bg, &pad_rect);
        if (bg_node && viewport_w > 1.0f && viewport_h > 1.0f) {
            gtk_snapshot_push_clip(snapshot, &pad_rect);
            gtk_snapshot_append_node(snapshot, bg_node);
            gtk_snapshot_pop(snapshot);
        }

        gtk_snapshot_pop(snapshot); // blur
        gtk_snapshot_pop(snapshot); // color matrix

        // 2b. Clean matte smoked tint (zero glossy plastic top sheen or bottom bounce)
        const GdkRGBA tint = dark
            ? GdkRGBA{0.07f, 0.07f, 0.085f, 0.86f}
            : GdkRGBA{0.98f, 0.98f, 0.99f, 0.90f};
        gtk_snapshot_append_color(snapshot, &tint, rect);
    }
    gtk_snapshot_pop(snapshot);

    // 3. Subtle uniform 1px matte hairline rim
    {
        const float widths[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        const GdkRGBA border = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.12f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.10f};
        const GdkRGBA colors[4] = {border, border, border, border};
        gtk_snapshot_append_border(snapshot, &rrect, widths, colors);
    }

    if (push_op) {
        gtk_snapshot_pop(snapshot);
    }
}

// ============================================================================
// OrionWallpaperGlass — Real-Time Compositor Liquid Glass Sidebar powered by
// unified libglass (/dev/shm/libglass-<euid>, LIBGLASS_MATERIAL_SIDEBAR), with
// graceful static wallpaper fallback on non-Hyprland compositors
// ============================================================================

namespace {

LibGlassClient*
get_libglass_client()
{
    static LibGlassClient s_client{-1, nullptr};
    static bool s_attempted = false;
    if (!s_attempted) {
        s_attempted = true;
        libglass_open(&s_client);
    }
    return s_client.shm ? &s_client : nullptr;
}

bool
is_compositor_glass_alive()
{
    return libglass_plugin_alive(get_libglass_client());
}

uint32_t
next_sidebar_surface_id()
{
    static uint32_t s_next_id = 1u;
    return s_next_id++;
}

} // namespace

struct _OrionWallpaperGlass {
    GtkWidget parent_instance;

    GtkWidget* child;
    GdkTexture* wallpaper;
    GdkTexture* blurred_wallpaper_cache;
    gboolean blurred_cache_dark;
    int blurred_cache_w;
    int blurred_cache_h;
    gboolean last_synced_dark;
    GFileMonitor* state_monitor;
    GFileMonitor* config_monitor;
    guint reload_timeout_id;
    guint plugin_poll_id;
    uint32_t surface_id;
    int shm_slot;
    gboolean compositor_glass_active;
};

enum {
    WG_PROP_0,
    WG_PROP_CHILD,
    WG_N_PROPS,
};

static GParamSpec* wg_properties[WG_N_PROPS] = {nullptr};

G_DEFINE_TYPE(OrionWallpaperGlass, orion_wallpaper_glass, GTK_TYPE_WIDGET)

namespace {

std::string
resolve_wallpaper_path()
{
    const char* home = g_get_home_dir();
    if (!home) return {};

    const std::string candidates[] = {
        std::string(home) + "/.local/state/omarchy/current/background",
        std::string(home) + "/.config/omarchy/current/background",
    };

    for (const auto& candidate : candidates) {
        if (g_file_test(candidate.c_str(), G_FILE_TEST_EXISTS)) {
            char* resolved = realpath(candidate.c_str(), nullptr);
            if (resolved) {
                std::string out(resolved);
                free(resolved);
                if (g_file_test(out.c_str(), G_FILE_TEST_IS_REGULAR)) {
                    return out;
                }
            }
            if (g_file_test(candidate.c_str(), G_FILE_TEST_IS_REGULAR)) {
                return candidate;
            }
        }
    }
    return {};
}

void
reload_wallpaper_texture(OrionWallpaperGlass* self)
{
    std::string path = resolve_wallpaper_path();
    if (path.empty()) {
        g_clear_object(&self->wallpaper);
        g_clear_object(&self->blurred_wallpaper_cache);
        gtk_widget_queue_draw(GTK_WIDGET(self));
        return;
    }

    GError* err = nullptr;
    GdkTexture* tex = gdk_texture_new_from_filename(path.c_str(), &err);
    if (err) {
        g_clear_error(&err);
        return;
    }

    g_clear_object(&self->wallpaper);
    g_clear_object(&self->blurred_wallpaper_cache);
    self->wallpaper = tex;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

gboolean
on_wallpaper_reload_debounced(gpointer user_data)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(user_data);
    self->reload_timeout_id = 0;
    reload_wallpaper_texture(self);
    return G_SOURCE_REMOVE;
}

void
on_wallpaper_dir_changed(
    GFileMonitor* /*monitor*/,
    GFile* file,
    GFile* /*other_file*/,
    GFileMonitorEvent event_type,
    gpointer user_data)
{
    if (event_type != G_FILE_MONITOR_EVENT_CHANGED &&
        event_type != G_FILE_MONITOR_EVENT_CREATED &&
        event_type != G_FILE_MONITOR_EVENT_MOVED_IN &&
        event_type != G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED) {
        return;
    }
    if (file) {
        char* base = g_file_get_basename(file);
        bool relevant = (base && g_strcmp0(base, "background") == 0);
        g_free(base);
        if (!relevant) return;
    }

    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(user_data);
    if (self->reload_timeout_id) {
        g_source_remove(self->reload_timeout_id);
    }
    self->reload_timeout_id = g_timeout_add(120, on_wallpaper_reload_debounced, self);
}

void
setup_wallpaper_monitors(OrionWallpaperGlass* self)
{
    const char* home = g_get_home_dir();
    if (!home) return;

    auto watch_dir = [&](const std::string& dir_path) -> GFileMonitor* {
        if (!g_file_test(dir_path.c_str(), G_FILE_TEST_IS_DIR)) return nullptr;
        GFile* dir = g_file_new_for_path(dir_path.c_str());
        GFileMonitor* mon = g_file_monitor_directory(dir, G_FILE_MONITOR_NONE, nullptr, nullptr);
        g_object_unref(dir);
        if (mon) {
            g_signal_connect(mon, "changed", G_CALLBACK(on_wallpaper_dir_changed), self);
        }
        return mon;
    };

    self->state_monitor = watch_dir(std::string(home) + "/.local/state/omarchy/current");
    self->config_monitor = watch_dir(std::string(home) + "/.config/omarchy/current");
}

void
sync_compositor_glass_state(OrionWallpaperGlass* self, bool force_hidden = false)
{
    GtkWidget* widget = GTK_WIDGET(self);
    const bool alive = is_compositor_glass_alive();

    GtkRoot* root = gtk_widget_get_root(widget);
    if (root) {
        GtkWidget* root_widget = GTK_WIDGET(root);
        if (alive) {
            if (!gtk_widget_has_css_class(root_widget, "orion-compositor-glass")) {
                gtk_widget_add_css_class(root_widget, "orion-compositor-glass");
            }
        } else {
            if (gtk_widget_has_css_class(root_widget, "orion-compositor-glass")) {
                gtk_widget_remove_css_class(root_widget, "orion-compositor-glass");
            }
        }
    }

    if (self->compositor_glass_active != (alive ? TRUE : FALSE)) {
        self->compositor_glass_active = alive ? TRUE : FALSE;
        gtk_widget_queue_draw(widget);
    }

    LibGlassClient* client = get_libglass_client();
    if (!client) return;

    if (self->shm_slot < 0) {
        self->shm_slot = libglass_alloc_slot(client, self->surface_id);
    }
    if (self->shm_slot < 0) {
        return;
    }

    const bool dark = is_dark_theme_active(widget);
    LibGlassRegion reg = libglass_region_preset(LIBGLASS_MATERIAL_SIDEBAR, !dark);
    reg.surface_id = self->surface_id;
    // Always keep LIBGLASS_FLAG_POPUP_GLASS active on this PID so context menus,
    // keychain autofill popovers, omnibox & toolbar popovers render with 240 Hz
    // native compositor Liquid Glass even when the sidebar is collapsed.
    reg.flags |= LIBGLASS_FLAG_POPUP_GLASS;
    const uint32_t popup_only_flags = LIBGLASS_FLAG_POPUP_GLASS | (!dark ? LIBGLASS_FLAG_LIGHT : 0u);

    if (force_hidden || !root || !gtk_widget_get_mapped(widget) || !gtk_widget_get_visible(widget)) {
        reg.flags = popup_only_flags;
        reg.opacity = 0.0f;
        reg.w = 0.0f;
        reg.h = 0.0f;
        libglass_update_slot(client, self->shm_slot, &reg);
        return;
    }

    GtkWidget* root_widget = GTK_WIDGET(root);
    const float win_w = static_cast<float>(gtk_widget_get_width(root_widget));
    const float win_h = static_cast<float>(gtk_widget_get_height(root_widget));

    graphene_rect_t bounds{};
    if (!gtk_widget_compute_bounds(widget, root_widget, &bounds) || win_w <= 0.0f || win_h <= 0.0f) {
        reg.flags = popup_only_flags;
        reg.opacity = 0.0f;
        reg.w = 0.0f;
        reg.h = 0.0f;
        libglass_update_slot(client, self->shm_slot, &reg);
        return;
    }

    // Clip to visible window rect so AdwOverlaySplitView slide-in/out animations
    // seamlessly update the live compositor glass width frame-by-frame.
    const float vis_x = std::max(0.0f, bounds.origin.x);
    const float vis_y = std::max(0.0f, bounds.origin.y);
    const float vis_r = std::min(win_w, bounds.origin.x + bounds.size.width);
    const float vis_b = std::min(win_h, bounds.origin.y + bounds.size.height);
    const float vis_w = std::max(0.0f, vis_r - vis_x);
    const float vis_h = std::max(0.0f, vis_b - vis_y);

    reg.win_w = win_w;
    reg.win_h = win_h;
    reg.x     = vis_x;
    reg.y     = vis_y;
    reg.w     = vis_w;
    reg.h     = vis_h;
    if (vis_w <= 1.0f || vis_h <= 1.0f) {
        reg.flags = popup_only_flags;
        reg.opacity = 0.0f;
    }

    libglass_update_slot(client, self->shm_slot, &reg);
}

gboolean
on_plugin_poll_tick(gpointer user_data)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(user_data);
    const bool alive = is_compositor_glass_alive();
    if (alive != (self->compositor_glass_active != FALSE)) {
        sync_compositor_glass_state(self, false);
        gtk_widget_queue_draw(GTK_WIDGET(self));
    }
    return G_SOURCE_CONTINUE;
}

} // namespace

static void
orion_wallpaper_glass_measure(
    GtkWidget* widget,
    GtkOrientation orientation,
    int for_size,
    int* minimum,
    int* natural,
    int* minimum_baseline,
    int* natural_baseline)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(widget);
    if (self->child && gtk_widget_should_layout(self->child)) {
        gtk_widget_measure(self->child, orientation, for_size, minimum, natural, minimum_baseline, natural_baseline);
    } else {
        *minimum = 0;
        *natural = 0;
        if (minimum_baseline) *minimum_baseline = -1;
        if (natural_baseline) *natural_baseline = -1;
    }
}

static void
orion_wallpaper_glass_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(widget);
    if (self->child && gtk_widget_should_layout(self->child)) {
        GtkAllocation alloc = {0, 0, width, height};
        gtk_widget_size_allocate(self->child, &alloc, baseline);
    }
    sync_compositor_glass_state(self, false);
}

static void
orion_wallpaper_glass_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(orion_wallpaper_glass_parent_class)->map(widget);
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(widget);
    sync_compositor_glass_state(self, false);
    const char* hypr_sig = g_getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (self->plugin_poll_id == 0 && hypr_sig && hypr_sig[0] != '\0') {
        self->plugin_poll_id = g_timeout_add_seconds(3, on_plugin_poll_tick, self);
    }
}

static void
orion_wallpaper_glass_unmap(GtkWidget* widget)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(widget);
    if (self->plugin_poll_id != 0) {
        g_source_remove(self->plugin_poll_id);
        self->plugin_poll_id = 0;
    }
    sync_compositor_glass_state(self, true);
    GTK_WIDGET_CLASS(orion_wallpaper_glass_parent_class)->unmap(widget);
}

static void
orion_wallpaper_glass_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 0.0f || h <= 0.0f) return;

    const bool dark = is_dark_theme_active(widget);
    if (self->last_synced_dark != (dark ? TRUE : FALSE)) {
        self->last_synced_dark = dark ? TRUE : FALSE;
        sync_compositor_glass_state(self, false);
    }

    // Real-time 240 Hz compositor-native Liquid Glass path (liborion_glass.so):
    // leave the sidebar background completely transparent (alpha = 0) so Hyprland's
    // live GPU optical frost & refraction renders behind it in real time.
    if (self->compositor_glass_active) {
        if (self->child && gtk_widget_get_visible(self->child)) {
            gtk_widget_snapshot_child(widget, self->child, snapshot);
        }
        return;
    }

    const graphene_rect_t rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);

    // 1. Solid OLED base behind wallpaper blur
    const GdkRGBA base_bg = dark
        ? GdkRGBA{0.0f, 0.0f, 0.0f, 1.0f}
        : GdkRGBA{0.95f, 0.95f, 0.97f, 1.0f};
    gtk_snapshot_append_color(snapshot, &base_bg, &rect);

    // 2. Desktop wallpaper mapped at 1:1 monitor aspect-fill scale through cached GPU Liquid Glass frost
    //    (pre-rendered once at 1/4 resolution so non-libglass compositors never pay per-frame radius-34 blur!)
    if (self->wallpaper) {
        const int iw = std::max(1, static_cast<int>(std::lround(w)));
        const int ih = std::max(1, static_cast<int>(std::lround(h)));
        const gboolean dark_b = dark ? TRUE : FALSE;

        if (!self->blurred_wallpaper_cache ||
            self->blurred_cache_dark != dark_b ||
            std::abs(self->blurred_cache_w - iw) > 4 ||
            std::abs(self->blurred_cache_h - ih) > 4) {
            g_clear_object(&self->blurred_wallpaper_cache);

            float mon_w = 1920.0f;
            float mon_h = 1080.0f;
            GtkNative* native = gtk_widget_get_native(widget);
            GskRenderer* renderer = native ? gtk_native_get_renderer(native) : nullptr;
            if (native) {
                if (GdkSurface* surface = gtk_native_get_surface(native)) {
                    if (GdkDisplay* display = gdk_surface_get_display(surface)) {
                        if (GdkMonitor* mon = gdk_display_get_monitor_at_surface(display, surface)) {
                            GdkRectangle geom{};
                            gdk_monitor_get_geometry(mon, &geom);
                            if (geom.width > 0 && geom.height > 0) {
                                mon_w = static_cast<float>(geom.width);
                                mon_h = static_cast<float>(geom.height);
                            }
                        }
                    }
                }
            }
            mon_w = std::max(mon_w, w);
            mon_h = std::max(mon_h, h);

            const float tex_nat_w = static_cast<float>(std::max(1, gdk_texture_get_width(self->wallpaper)));
            const float tex_nat_h = static_cast<float>(std::max(1, gdk_texture_get_height(self->wallpaper)));
            const float scale = std::max(mon_w / tex_nat_w, mon_h / tex_nat_h);
            const float draw_w = tex_nat_w * scale;
            const float draw_h = tex_nat_h * scale;
            const float draw_x = (mon_w - draw_w) * 0.5f;
            const float draw_y = (mon_h - draw_h) * 0.5f;

            if (renderer) {
                constexpr float kDownscale = 0.25f;
                const float cw = std::max(8.0f, std::round(w * kDownscale));
                const float ch = std::max(8.0f, std::round(h * kDownscale));
                GtkSnapshot* cache_snap = gtk_snapshot_new();
                const graphene_rect_t cache_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, cw, ch);
                gtk_snapshot_push_clip(cache_snap, &cache_rect);
                {
                    const graphene_matrix_t sat = make_saturation_matrix(dark ? 1.34f : 1.22f);
                    const graphene_vec4_t zero_offset = *graphene_vec4_zero();
                    gtk_snapshot_push_color_matrix(cache_snap, &sat, &zero_offset);
                    gtk_snapshot_push_blur(cache_snap, 34.0 * kDownscale);

                    const graphene_rect_t pad_rect = GRAPHENE_RECT_INIT(-16.0f, -16.0f, cw + 32.0f, ch + 32.0f);
                    gtk_snapshot_append_color(cache_snap, &base_bg, &pad_rect);

                    const graphene_rect_t tex_rect = GRAPHENE_RECT_INIT(
                        draw_x * kDownscale, draw_y * kDownscale, draw_w * kDownscale, draw_h * kDownscale);
                    gtk_snapshot_append_texture(cache_snap, self->wallpaper, &tex_rect);

                    gtk_snapshot_pop(cache_snap); // blur
                    gtk_snapshot_pop(cache_snap); // color matrix
                }
                gtk_snapshot_pop(cache_snap); // clip

                if (GskRenderNode* node = gtk_snapshot_free_to_node(cache_snap)) {
                    self->blurred_wallpaper_cache = gsk_renderer_render_texture(renderer, node, &cache_rect);
                    self->blurred_cache_dark = dark_b;
                    self->blurred_cache_w = iw;
                    self->blurred_cache_h = ih;
                    gsk_render_node_unref(node);
                }
            }
        }

        if (self->blurred_wallpaper_cache) {
            gtk_snapshot_append_texture(snapshot, self->blurred_wallpaper_cache, &rect);
        }
    }

    // 3. Translucent OLED Liquid Glass tint scrim for crisp tab legibility
    {
        const graphene_point_t p0 = GRAPHENE_POINT_INIT(0.0f, 0.0f);
        const graphene_point_t p1 = GRAPHENE_POINT_INIT(0.0f, h);
        const GskColorStop dark_stops[3] = {
            {0.0f,  GdkRGBA{0.00f, 0.00f, 0.00f, 0.56f}},
            {0.50f, GdkRGBA{0.00f, 0.00f, 0.01f, 0.60f}},
            {1.0f,  GdkRGBA{0.00f, 0.00f, 0.00f, 0.66f}},
        };
        const GskColorStop light_stops[3] = {
            {0.0f,  GdkRGBA{0.99f, 0.99f, 1.00f, 0.68f}},
            {0.50f, GdkRGBA{0.97f, 0.97f, 0.99f, 0.72f}},
            {1.0f,  GdkRGBA{0.95f, 0.95f, 0.98f, 0.76f}},
        };
        gtk_snapshot_append_linear_gradient(
            snapshot, &rect, &p0, &p1, dark ? dark_stops : light_stops, 3);
    }

    // 4. Subtle top & left Liquid Glass specular catchlights
    {
        const graphene_rect_t top_rim = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, 1.0f);
        const GdkRGBA top_col = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.08f}
            : GdkRGBA{1.0f, 1.0f, 1.0f, 0.72f};
        gtk_snapshot_append_color(snapshot, &top_col, &top_rim);

        const graphene_rect_t left_rim = GRAPHENE_RECT_INIT(0.0f, 0.0f, 1.0f, h);
        const GdkRGBA left_col = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.055f}
            : GdkRGBA{1.0f, 1.0f, 1.0f, 0.55f};
        gtk_snapshot_append_color(snapshot, &left_col, &left_rim);
    }

    // 5. Snapshot vertical tabs & sidebar chrome cleanly on top
    if (self->child && gtk_widget_get_visible(self->child)) {
        gtk_widget_snapshot_child(widget, self->child, snapshot);
    }
}

static void
orion_wallpaper_glass_dispose(GObject* object)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(object);
    if (self->plugin_poll_id) {
        g_source_remove(self->plugin_poll_id);
        self->plugin_poll_id = 0;
    }
    if (self->shm_slot >= 0) {
        if (LibGlassClient* client = get_libglass_client()) {
            libglass_clear_slot(client, self->shm_slot);
        }
        self->shm_slot = -1;
    }
    if (self->reload_timeout_id) {
        g_source_remove(self->reload_timeout_id);
        self->reload_timeout_id = 0;
    }
    if (self->state_monitor) {
        g_file_monitor_cancel(self->state_monitor);
        g_clear_object(&self->state_monitor);
    }
    if (self->config_monitor) {
        g_file_monitor_cancel(self->config_monitor);
        g_clear_object(&self->config_monitor);
    }
    g_clear_object(&self->wallpaper);
    g_clear_object(&self->blurred_wallpaper_cache);
    g_clear_pointer(&self->child, gtk_widget_unparent);
    G_OBJECT_CLASS(orion_wallpaper_glass_parent_class)->dispose(object);
}

static void
orion_wallpaper_glass_get_property(GObject* object, guint prop_id, GValue* value, GParamSpec* pspec)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(object);
    switch (prop_id) {
        case WG_PROP_CHILD:
            g_value_set_object(value, self->child);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_wallpaper_glass_set_property(GObject* object, guint prop_id, const GValue* value, GParamSpec* pspec)
{
    OrionWallpaperGlass* self = ORION_WALLPAPER_GLASS(object);
    switch (prop_id) {
        case WG_PROP_CHILD:
            orion_wallpaper_glass_set_child(self, GTK_WIDGET(g_value_get_object(value)));
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_wallpaper_glass_class_init(OrionWallpaperGlassClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);

    object_class->dispose = orion_wallpaper_glass_dispose;
    object_class->get_property = orion_wallpaper_glass_get_property;
    object_class->set_property = orion_wallpaper_glass_set_property;

    widget_class->measure = orion_wallpaper_glass_measure;
    widget_class->size_allocate = orion_wallpaper_glass_size_allocate;
    widget_class->map = orion_wallpaper_glass_map;
    widget_class->unmap = orion_wallpaper_glass_unmap;
    widget_class->snapshot = orion_wallpaper_glass_snapshot;

    wg_properties[WG_PROP_CHILD] = g_param_spec_object(
        "child", nullptr, nullptr, GTK_TYPE_WIDGET,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    g_object_class_install_properties(object_class, WG_N_PROPS, wg_properties);
}

static void
orion_wallpaper_glass_init(OrionWallpaperGlass* self)
{
    self->surface_id = next_sidebar_surface_id();
    self->shm_slot = -1;
    self->compositor_glass_active = FALSE;
    self->blurred_wallpaper_cache = nullptr;
    self->blurred_cache_dark = FALSE;
    self->blurred_cache_w = 0;
    self->blurred_cache_h = 0;
    self->last_synced_dark = FALSE;
    gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_HIDDEN);
    reload_wallpaper_texture(self);
    setup_wallpaper_monitors(self);
}

OrionWallpaperGlass*
orion_wallpaper_glass_new(void)
{
    return ORION_WALLPAPER_GLASS(g_object_new(ORION_TYPE_WALLPAPER_GLASS, nullptr));
}

void
orion_wallpaper_glass_set_child(OrionWallpaperGlass* self, GtkWidget* child)
{
    g_return_if_fail(ORION_IS_WALLPAPER_GLASS(self));
    if (self->child == child) return;

    g_clear_pointer(&self->child, gtk_widget_unparent);
    self->child = child;
    if (self->child) {
        gtk_widget_set_parent(self->child, GTK_WIDGET(self));
    }
    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), wg_properties[WG_PROP_CHILD]);
}

GtkWidget*
orion_wallpaper_glass_get_child(OrionWallpaperGlass* self)
{
    g_return_val_if_fail(ORION_IS_WALLPAPER_GLASS(self), nullptr);
    return self->child;
}
