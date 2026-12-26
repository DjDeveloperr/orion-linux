#include "cirrus_controls.h"
#include "cirrus_spring.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace cirruskit;

namespace {

inline float
lerpf(float a, float b, float t)
{
    return a + (b - a) * std::clamp(t, 0.0f, 1.0f);
}

inline GdkRGBA
lerp_rgba(const GdkRGBA& a, const GdkRGBA& b, float t)
{
    const float k = std::clamp(t, 0.0f, 1.0f);
    return GdkRGBA{
        a.red   + (b.red   - a.red)   * k,
        a.green + (b.green - a.green) * k,
        a.blue  + (b.blue  - a.blue)  * k,
        a.alpha + (b.alpha - a.alpha) * k,
    };
}

inline GlassStyle
map_card_style(CirrusCardStyle s)
{
    switch (s) {
        case CK_CARD_SPOTLIGHT: return GlassStyle::Spotlight;
        case CK_CARD_SHEET:     return GlassStyle::Sheet;
        case CK_CARD_SECTION:   return GlassStyle::Section;
        case CK_CARD_POPOVER:   return GlassStyle::Popover;
    }
    return GlassStyle::Sheet;
}

} // namespace

/* =========================================================================
 * 1. CirrusGlassCard
 * ========================================================================= */
struct _CirrusGlassCard {
    GtkWidget parent_instance;
    GtkWidget* child;
    CirrusCardStyle style;
    float corner_radius;
    int pad_top;
    int pad_right;
    int pad_bottom;
    int pad_left;

    Spring entrance_spring;
    guint tick_id;
    gint64 last_frame_us;
};

G_DEFINE_TYPE(CirrusGlassCard, cirrus_glass_card, GTK_TYPE_WIDGET)

static void
glass_card_stop_tick(CirrusGlassCard* self)
{
    if (self->tick_id != 0) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->tick_id);
        self->tick_id = 0;
    }
    self->last_frame_us = 0;
}

static gboolean
glass_card_tick_cb(GtkWidget* widget, GdkFrameClock* clock, gpointer)
{
    auto* self = CIRRUS_GLASS_CARD(widget);
    const gint64 now_us = gdk_frame_clock_get_frame_time(clock);
    float dt = 1.0f / 60.0f;
    if (self->last_frame_us > 0 && now_us > self->last_frame_us) {
        dt = static_cast<float>(now_us - self->last_frame_us) * 1e-6f;
    }
    self->last_frame_us = now_us;

    const bool running = self->entrance_spring.step(dt);
    gtk_widget_queue_draw(widget);
    if (!running) {
        self->tick_id = 0;
        self->last_frame_us = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void
cirrus_glass_card_measure(
    GtkWidget* widget, GtkOrientation orientation, int for_size,
    int* minimum, int* natural, int* minimum_baseline, int* natural_baseline)
{
    auto* self = CIRRUS_GLASS_CARD(widget);
    const int pad_h = self->pad_left + self->pad_right;
    const int pad_v = self->pad_top + self->pad_bottom;
    int child_min = 0, child_nat = 0;

    if (self->child && gtk_widget_should_layout(self->child)) {
        const int child_for = (for_size >= 0)
            ? std::max(0, for_size - (orientation == GTK_ORIENTATION_HORIZONTAL ? pad_v : pad_h))
            : -1;
        gtk_widget_measure(self->child, orientation, child_for, &child_min, &child_nat, nullptr, nullptr);
    }

    const int pad = (orientation == GTK_ORIENTATION_HORIZONTAL) ? pad_h : pad_v;
    *minimum = child_min + pad;
    *natural = child_nat + pad;
    if (minimum_baseline) *minimum_baseline = -1;
    if (natural_baseline) *natural_baseline = -1;
}

static void
cirrus_glass_card_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    auto* self = CIRRUS_GLASS_CARD(widget);
    if (!self->child || !gtk_widget_should_layout(self->child)) return;

    const int cw = std::max(0, width - self->pad_left - self->pad_right);
    const int ch = std::max(0, height - self->pad_top - self->pad_bottom);
    GtkAllocation alloc{self->pad_left, self->pad_top, cw, ch};
    gtk_widget_size_allocate(self->child, &alloc, baseline);
}

static void
cirrus_glass_card_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    auto* self = CIRRUS_GLASS_CARD(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 1.0f || h <= 1.0f) return;

    const float t = std::clamp(self->entrance_spring.value, 0.0f, 1.15f);
    const bool animating = !self->entrance_spring.is_settled();

    if (animating) {
        const float scale = lerpf(0.965f, 1.0f, t);
        const float alpha = std::clamp(t, 0.0f, 1.0f);
        const graphene_point_t pivot = GRAPHENE_POINT_INIT(w * 0.5f, h * 0.5f);
        const graphene_point_t inv_pivot = GRAPHENE_POINT_INIT(-w * 0.5f, -h * 0.5f);
        gtk_snapshot_push_opacity(snapshot, alpha);
        gtk_snapshot_save(snapshot);
        gtk_snapshot_translate(snapshot, &pivot);
        gtk_snapshot_scale(snapshot, scale, scale);
        gtk_snapshot_translate(snapshot, &inv_pivot);
    }

    const graphene_rect_t rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);
    draw_glass_surface(snapshot, &rect, self->corner_radius, map_card_style(self->style), is_dark_for_widget(widget));

    if (self->child && gtk_widget_should_layout(self->child)) {
        GskRoundedRect clip_rr;
        const float r = std::clamp(self->corner_radius, 0.0f, 0.5f * std::min(w, h));
        gsk_rounded_rect_init_from_rect(&clip_rr, &rect, r);
        gtk_snapshot_push_rounded_clip(snapshot, &clip_rr);
        gtk_widget_snapshot_child(widget, self->child, snapshot);
        gtk_snapshot_pop(snapshot);
    }

    if (animating) {
        gtk_snapshot_restore(snapshot);
        gtk_snapshot_pop(snapshot);
    }
}

static void
cirrus_glass_card_dispose(GObject* object)
{
    auto* self = CIRRUS_GLASS_CARD(object);
    glass_card_stop_tick(self);
    g_clear_pointer(&self->child, gtk_widget_unparent);
    G_OBJECT_CLASS(cirrus_glass_card_parent_class)->dispose(object);
}

static void
cirrus_glass_card_class_init(CirrusGlassCardClass* klass)
{
    GObjectClass* oc = G_OBJECT_CLASS(klass);
    oc->dispose = cirrus_glass_card_dispose;

    GtkWidgetClass* wc = GTK_WIDGET_CLASS(klass);
    wc->measure = cirrus_glass_card_measure;
    wc->size_allocate = cirrus_glass_card_size_allocate;
    wc->snapshot = cirrus_glass_card_snapshot;
}

static void
cirrus_glass_card_init(CirrusGlassCard* self)
{
    self->style = CK_CARD_SHEET;
    self->corner_radius = 16.0f;
    self->entrance_spring.snap(1.0f);
    gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_VISIBLE);
}

GtkWidget*
cirrus_glass_card_new(CirrusCardStyle style, float corner_radius)
{
    auto* self = CIRRUS_GLASS_CARD(g_object_new(CIRRUS_TYPE_GLASS_CARD, nullptr));
    self->style = style;
    self->corner_radius = corner_radius;
    return GTK_WIDGET(self);
}

void
cirrus_glass_card_set_child(CirrusGlassCard* self, GtkWidget* child)
{
    g_return_if_fail(CIRRUS_IS_GLASS_CARD(self));
    if (self->child == child) return;
    g_clear_pointer(&self->child, gtk_widget_unparent);
    self->child = child;
    if (child) {
        gtk_widget_set_parent(child, GTK_WIDGET(self));
    }
    gtk_widget_queue_resize(GTK_WIDGET(self));
}

GtkWidget*
cirrus_glass_card_get_child(CirrusGlassCard* self)
{
    g_return_val_if_fail(CIRRUS_IS_GLASS_CARD(self), nullptr);
    return self->child;
}

void
cirrus_glass_card_set_padding(CirrusGlassCard* self, int top, int right, int bottom, int left)
{
    g_return_if_fail(CIRRUS_IS_GLASS_CARD(self));
    self->pad_top = top;
    self->pad_right = right;
    self->pad_bottom = bottom;
    self->pad_left = left;
    gtk_widget_queue_resize(GTK_WIDGET(self));
}

void
cirrus_glass_card_animate_entrance(CirrusGlassCard* self)
{
    g_return_if_fail(CIRRUS_IS_GLASS_CARD(self));
    self->entrance_spring.snap(0.0f);
    self->entrance_spring.set_target(1.0f, kSpringSmooth);
    if (self->tick_id == 0) {
        self->last_frame_us = 0;
        self->tick_id = gtk_widget_add_tick_callback(GTK_WIDGET(self), glass_card_tick_cb, nullptr, nullptr);
    }
}

/* =========================================================================
 * 2. CirrusButton
 * ========================================================================= */
struct _CirrusButton {
    GtkWidget parent_instance;
    std::string* label;
    GtkWidget* icon_image;
    CirrusButtonStyle style;
    gboolean active;
    gboolean hovered;
    gboolean pressed;

    Spring hover_spring;
    Spring press_spring;
    guint tick_id;
    gint64 last_frame_us;
};

enum {
    BTN_SIG_CLICKED = 0,
    BTN_N_SIGNALS,
};
static guint btn_signals[BTN_N_SIGNALS] = {0};

G_DEFINE_TYPE(CirrusButton, cirrus_button, GTK_TYPE_WIDGET)

static gboolean
btn_tick_cb(GtkWidget* widget, GdkFrameClock* clock, gpointer)
{
    auto* self = CIRRUS_BUTTON(widget);
    const gint64 now_us = gdk_frame_clock_get_frame_time(clock);
    float dt = 1.0f / 60.0f;
    if (self->last_frame_us > 0 && now_us > self->last_frame_us) {
        dt = static_cast<float>(now_us - self->last_frame_us) * 1e-6f;
    }
    self->last_frame_us = now_us;

    const bool r1 = self->hover_spring.step(dt);
    const bool r2 = self->press_spring.step(dt);
    gtk_widget_queue_draw(widget);
    if (!r1 && !r2) {
        self->tick_id = 0;
        self->last_frame_us = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void
btn_ensure_tick(CirrusButton* self)
{
    if (self->tick_id == 0) {
        self->last_frame_us = 0;
        self->tick_id = gtk_widget_add_tick_callback(GTK_WIDGET(self), btn_tick_cb, nullptr, nullptr);
    }
}

static void
btn_on_enter(GtkEventControllerMotion*, double, double, gpointer user_data)
{
    auto* self = CIRRUS_BUTTON(user_data);
    self->hovered = TRUE;
    self->hover_spring.set_target(1.0f, kSpringSnappy);
    btn_ensure_tick(self);
}

static void
btn_on_leave(GtkEventControllerMotion*, gpointer user_data)
{
    auto* self = CIRRUS_BUTTON(user_data);
    self->hovered = FALSE;
    self->pressed = FALSE;
    self->hover_spring.set_target(0.0f, kSpringSnappy);
    self->press_spring.set_target(0.0f, kSpringBouncy);
    btn_ensure_tick(self);
}

static void
btn_on_pressed(GtkGestureClick*, int, double, double, gpointer user_data)
{
    auto* self = CIRRUS_BUTTON(user_data);
    if (!gtk_widget_is_sensitive(GTK_WIDGET(self))) return;
    self->pressed = TRUE;
    self->press_spring.set_target(1.0f, kSpringSnappy);
    btn_ensure_tick(self);
}

static void
btn_on_released(GtkGestureClick*, int, double x, double y, gpointer user_data)
{
    auto* self = CIRRUS_BUTTON(user_data);
    const bool was_pressed = self->pressed;
    self->pressed = FALSE;
    self->press_spring.set_target(0.0f, kSpringBouncy);
    btn_ensure_tick(self);
    if (!was_pressed || !gtk_widget_is_sensitive(GTK_WIDGET(self))) return;
    const double w = gtk_widget_get_width(GTK_WIDGET(self));
    const double h = gtk_widget_get_height(GTK_WIDGET(self));
    if (x >= 0.0 && y >= 0.0 && x <= w && y <= h) {
        g_signal_emit(self, btn_signals[BTN_SIG_CLICKED], 0);
    }
}

static gboolean
btn_on_key_pressed(GtkEventControllerKey*, guint keyval, guint, GdkModifierType, gpointer user_data)
{
    if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter || keyval == GDK_KEY_space) {
        auto* self = CIRRUS_BUTTON(user_data);
        if (gtk_widget_is_sensitive(GTK_WIDGET(self))) {
            g_signal_emit(self, btn_signals[BTN_SIG_CLICKED], 0);
            return TRUE;
        }
    }
    return FALSE;
}

static void
cirrus_button_measure(
    GtkWidget* widget, GtkOrientation orientation, int,
    int* minimum, int* natural, int* minimum_baseline, int* natural_baseline)
{
    auto* self = CIRRUS_BUTTON(widget);
    if (self->style == CK_BUTTON_ICON_CIRCLE) {
        *minimum = 28;
        *natural = 28;
    } else {
        float tw = 0.0f, th = 0.0f;
        if (self->label && !self->label->empty()) {
            measure_pango_text(widget, self->label->c_str(), 12.5f, PANGO_WEIGHT_MEDIUM, &tw, &th);
        }
        const int icon_extra = (self->icon_image != nullptr) ? (self->label && !self->label->empty() ? 22 : 16) : 0;
        if (orientation == GTK_ORIENTATION_HORIZONTAL) {
            const int w = std::max(32, static_cast<int>(std::ceil(tw)) + icon_extra + 26);
            *minimum = w;
            *natural = w;
        } else {
            const int h = std::max(32, static_cast<int>(std::ceil(th)) + 14);
            *minimum = h;
            *natural = h;
        }
    }
    if (minimum_baseline) *minimum_baseline = -1;
    if (natural_baseline) *natural_baseline = -1;
}

static void
cirrus_button_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    auto* self = CIRRUS_BUTTON(widget);
    if (!self->icon_image) return;
    const int icon_sz = (self->style == CK_BUTTON_ICON_CIRCLE) ? 14 : 15;
    int ix = (width - icon_sz) / 2;
    if (self->label && !self->label->empty()) {
        float tw = 0.0f, th = 0.0f;
        measure_pango_text(widget, self->label->c_str(), 12.5f, PANGO_WEIGHT_MEDIUM, &tw, &th);
        const float total_w = static_cast<float>(icon_sz) + 6.0f + tw;
        ix = static_cast<int>(std::floor((static_cast<float>(width) - total_w) * 0.5f));
    }
    const int iy = (height - icon_sz) / 2;
    GtkAllocation alloc{ix, iy, icon_sz, icon_sz};
    gtk_widget_size_allocate(self->icon_image, &alloc, baseline);
}

static void
cirrus_button_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    auto* self = CIRRUS_BUTTON(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 1.0f || h <= 1.0f) return;

    const bool dark = is_dark_for_widget(widget);
    const Palette pal = palette_for(dark);
    const bool sensitive = gtk_widget_is_sensitive(widget);
    const float hov = std::clamp(self->hover_spring.value, 0.0f, 1.0f);
    const float prs = std::clamp(self->press_spring.value, 0.0f, 1.0f);
    const float scale = lerpf(1.0f, 0.962f, prs);
    const float radius = (self->style == CK_BUTTON_ICON_CIRCLE) ? (std::min(w, h) * 0.5f) : (h * 0.5f);

    if (!sensitive) {
        gtk_snapshot_push_opacity(snapshot, 0.38f);
    }

    gtk_snapshot_save(snapshot);
    if (prs > 0.002f) {
        const graphene_point_t pivot = GRAPHENE_POINT_INIT(w * 0.5f, h * 0.5f);
        const graphene_point_t inv_pivot = GRAPHENE_POINT_INIT(-w * 0.5f, -h * 0.5f);
        gtk_snapshot_translate(snapshot, &pivot);
        gtk_snapshot_scale(snapshot, scale, scale);
        gtk_snapshot_translate(snapshot, &inv_pivot);
    }

    const graphene_rect_t rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);
    GdkRGBA text_col = pal.text_primary;

    if (self->style == CK_BUTTON_PRIMARY || self->active) {
        const GdkRGBA top = dark ? GdkRGBA{0.96f, 0.96f, 0.98f, 0.96f}
                                 : GdkRGBA{0.12f, 0.12f, 0.14f, 0.96f};
        const GdkRGBA bot = dark ? GdkRGBA{0.86f, 0.87f, 0.90f, 0.96f}
                                 : GdkRGBA{0.05f, 0.05f, 0.07f, 0.96f};
        draw_squircle_gradient(snapshot, &rect, radius, &top, &bot);
        if (hov > 0.01f) {
            const GdkRGBA sheen = dark ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.10f * hov}
                                       : GdkRGBA{1.0f, 1.0f, 1.0f, 0.12f * hov};
            draw_squircle_fill(snapshot, &rect, radius, &sheen);
        }
        text_col = dark ? GdkRGBA{0.05f, 0.05f, 0.07f, 0.98f}
                        : GdkRGBA{0.97f, 0.97f, 0.98f, 0.98f};
    } else if (self->style == CK_BUTTON_DESTRUCTIVE) {
        const GdkRGBA top = {1.0f, 0.32f, 0.27f, 0.24f + 0.14f * hov};
        const GdkRGBA bot = {0.92f, 0.18f, 0.15f, 0.18f + 0.12f * hov};
        draw_squircle_gradient(snapshot, &rect, radius, &top, &bot);
        const GdkRGBA rim_t = {1.0f, 0.48f, 0.44f, 0.42f + 0.16f * hov};
        const GdkRGBA rim_b = {1.0f, 0.30f, 0.26f, 0.18f};
        draw_squircle_rim(snapshot, &rect, radius, 1.0f, &rim_t, &rim_b);
        text_col = dark ? GdkRGBA{1.0f, 0.49f, 0.45f, 0.98f}
                        : GdkRGBA{0.82f, 0.14f, 0.11f, 0.98f};
    } else if (self->style == CK_BUTTON_GHOST) {
        if (hov > 0.005f || prs > 0.005f) {
            const GdkRGBA fill = dark
                ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.10f * hov + 0.06f * prs}
                : GdkRGBA{0.0f, 0.0f, 0.0f, 0.065f * hov + 0.05f * prs};
            draw_squircle_fill(snapshot, &rect, radius, &fill);
        }
    } else {
        // CK_BUTTON_GLASS, CK_BUTTON_SECONDARY, CK_BUTTON_ICON_CIRCLE
        const float base_a = (self->style == CK_BUTTON_SECONDARY) ? 0.085f : 0.12f;
        const GdkRGBA top = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, base_a + 0.065f * hov}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.055f + 0.045f * hov};
        const GdkRGBA bot = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, base_a * 0.65f + 0.045f * hov}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.040f + 0.035f * hov};
        draw_squircle_gradient(snapshot, &rect, radius, &top, &bot);
        const GdkRGBA rim_t = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.20f + 0.10f * hov}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.11f + 0.06f * hov};
        const GdkRGBA rim_b = dark
            ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.06f}
            : GdkRGBA{0.0f, 0.0f, 0.0f, 0.05f};
        draw_squircle_rim(snapshot, &rect, radius, 1.0f, &rim_t, &rim_b);
    }

    if (prs > 0.005f) {
        GdkRGBA po = pal.press_overlay;
        po.alpha *= prs;
        draw_squircle_fill(snapshot, &rect, radius, &po);
    }

    if (self->icon_image) {
        gtk_widget_snapshot_child(widget, self->icon_image, snapshot);
    }

    if (self->label && !self->label->empty()) {
        float text_x = 0.0f;
        float text_w = w;
        PangoAlignment align = PANGO_ALIGN_CENTER;
        if (self->icon_image) {
            float tw = 0.0f, th = 0.0f;
            measure_pango_text(widget, self->label->c_str(), 12.5f, PANGO_WEIGHT_MEDIUM, &tw, &th);
            const float total_w = 15.0f + 6.0f + tw;
            text_x = (w - total_w) * 0.5f + 21.0f;
            text_w = tw + 4.0f;
            align = PANGO_ALIGN_LEFT;
        }
        draw_pango_text(
            snapshot, widget, self->label->c_str(),
            text_x, 0.0f, text_w, h,
            &text_col, 12.5f, PANGO_WEIGHT_MEDIUM, align, false);
    }

    gtk_snapshot_restore(snapshot);

    if (!sensitive) {
        gtk_snapshot_pop(snapshot);
    }
}

static void
cirrus_button_dispose(GObject* object)
{
    auto* self = CIRRUS_BUTTON(object);
    if (self->tick_id != 0) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->tick_id);
        self->tick_id = 0;
    }
    g_clear_pointer(&self->icon_image, gtk_widget_unparent);
    G_OBJECT_CLASS(cirrus_button_parent_class)->dispose(object);
}

static void
cirrus_button_finalize(GObject* object)
{
    auto* self = CIRRUS_BUTTON(object);
    delete self->label;
    self->label = nullptr;
    G_OBJECT_CLASS(cirrus_button_parent_class)->finalize(object);
}

static void
cirrus_button_class_init(CirrusButtonClass* klass)
{
    GObjectClass* oc = G_OBJECT_CLASS(klass);
    oc->dispose = cirrus_button_dispose;
    oc->finalize = cirrus_button_finalize;

    GtkWidgetClass* wc = GTK_WIDGET_CLASS(klass);
    wc->measure = cirrus_button_measure;
    wc->size_allocate = cirrus_button_size_allocate;
    wc->snapshot = cirrus_button_snapshot;

    gtk_widget_class_set_accessible_role(wc, GTK_ACCESSIBLE_ROLE_BUTTON);

    btn_signals[BTN_SIG_CLICKED] = g_signal_new(
        "clicked", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_FIRST,
        0, nullptr, nullptr, nullptr, G_TYPE_NONE, 0);
}

static void
cirrus_button_init(CirrusButton* self)
{
    self->label = new std::string();
    self->style = CK_BUTTON_GLASS;
    self->hover_spring.snap(0.0f);
    self->press_spring.snap(0.0f);

    gtk_widget_set_focusable(GTK_WIDGET(self), TRUE);
    gtk_widget_set_cursor_from_name(GTK_WIDGET(self), "pointer");

    GtkEventController* motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(btn_on_enter), self);
    g_signal_connect(motion, "leave", G_CALLBACK(btn_on_leave), self);
    gtk_widget_add_controller(GTK_WIDGET(self), motion);

    GtkGesture* click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 1);
    g_signal_connect(click, "pressed", G_CALLBACK(btn_on_pressed), self);
    g_signal_connect(click, "released", G_CALLBACK(btn_on_released), self);
    gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(click));

    GtkEventController* key = gtk_event_controller_key_new();
    g_signal_connect(key, "key-pressed", G_CALLBACK(btn_on_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), key);
}

GtkWidget*
cirrus_button_new(const char* label, CirrusButtonStyle style)
{
    auto* self = CIRRUS_BUTTON(g_object_new(CIRRUS_TYPE_BUTTON, nullptr));
    self->style = style;
    if (label) {
        *self->label = label;
    }
    return GTK_WIDGET(self);
}

GtkWidget*
cirrus_button_new_icon(const char* icon_name, CirrusButtonStyle style)
{
    auto* self = CIRRUS_BUTTON(g_object_new(CIRRUS_TYPE_BUTTON, nullptr));
    self->style = style;
    cirrus_button_set_icon_name(self, icon_name);
    return GTK_WIDGET(self);
}

void
cirrus_button_set_label(CirrusButton* self, const char* label)
{
    g_return_if_fail(CIRRUS_IS_BUTTON(self));
    *self->label = label ? label : "";
    gtk_widget_queue_resize(GTK_WIDGET(self));
}

const char*
cirrus_button_get_label(CirrusButton* self)
{
    g_return_val_if_fail(CIRRUS_IS_BUTTON(self), "");
    return self->label ? self->label->c_str() : "";
}

void
cirrus_button_set_icon_name(CirrusButton* self, const char* icon_name)
{
    g_return_if_fail(CIRRUS_IS_BUTTON(self));
    if (!icon_name || !*icon_name) {
        g_clear_pointer(&self->icon_image, gtk_widget_unparent);
    } else {
        if (!self->icon_image) {
            self->icon_image = gtk_image_new_from_icon_name(icon_name);
            gtk_image_set_pixel_size(GTK_IMAGE(self->icon_image), self->style == CK_BUTTON_ICON_CIRCLE ? 14 : 15);
            gtk_widget_set_parent(self->icon_image, GTK_WIDGET(self));
        } else {
            gtk_image_set_from_icon_name(GTK_IMAGE(self->icon_image), icon_name);
        }
    }
    gtk_widget_queue_resize(GTK_WIDGET(self));
}

void
cirrus_button_set_style(CirrusButton* self, CirrusButtonStyle style)
{
    g_return_if_fail(CIRRUS_IS_BUTTON(self));
    self->style = style;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

void
cirrus_button_set_active(CirrusButton* self, gboolean active)
{
    g_return_if_fail(CIRRUS_IS_BUTTON(self));
    if (self->active != active) {
        self->active = active;
        gtk_widget_queue_draw(GTK_WIDGET(self));
    }
}

gboolean
cirrus_button_get_active(CirrusButton* self)
{
    g_return_val_if_fail(CIRRUS_IS_BUTTON(self), FALSE);
    return self->active;
}

/* =========================================================================
 * 3. CirrusSwitch — macOS Tahoe Toggle with Kinetic Knob Stretch
 * ========================================================================= */
struct _CirrusSwitch {
    GtkWidget parent_instance;
    gboolean active;
    gboolean pressed;

    Spring pos_spring;
    Spring stretch_spring;
    guint tick_id;
    gint64 last_frame_us;
};

enum {
    SW_SIG_TOGGLED = 0,
    SW_N_SIGNALS,
};
static guint sw_signals[SW_N_SIGNALS] = {0};

G_DEFINE_TYPE(CirrusSwitch, cirrus_switch, GTK_TYPE_WIDGET)

static gboolean
sw_tick_cb(GtkWidget* widget, GdkFrameClock* clock, gpointer)
{
    auto* self = CIRRUS_SWITCH(widget);
    const gint64 now_us = gdk_frame_clock_get_frame_time(clock);
    float dt = 1.0f / 60.0f;
    if (self->last_frame_us > 0 && now_us > self->last_frame_us) {
        dt = static_cast<float>(now_us - self->last_frame_us) * 1e-6f;
    }
    self->last_frame_us = now_us;

    const bool r1 = self->pos_spring.step(dt);
    const bool r2 = self->stretch_spring.step(dt);
    gtk_widget_queue_draw(widget);
    if (!r1 && !r2) {
        self->tick_id = 0;
        self->last_frame_us = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void
sw_ensure_tick(CirrusSwitch* self)
{
    if (self->tick_id == 0) {
        self->last_frame_us = 0;
        self->tick_id = gtk_widget_add_tick_callback(GTK_WIDGET(self), sw_tick_cb, nullptr, nullptr);
    }
}

static void
sw_toggle(CirrusSwitch* self)
{
    if (!gtk_widget_is_sensitive(GTK_WIDGET(self))) return;
    self->active = !self->active;
    self->pos_spring.set_target(self->active ? 1.0f : 0.0f, kSpringBouncy);
    sw_ensure_tick(self);
    g_signal_emit(self, sw_signals[SW_SIG_TOGGLED], 0);
}

static void
sw_on_pressed(GtkGestureClick* gesture, int, double, double, gpointer user_data)
{
    auto* self = CIRRUS_SWITCH(user_data);
    if (!gtk_widget_is_sensitive(GTK_WIDGET(self))) return;
    // Claim the gesture sequence so parent AdwSwitchRow / GtkListBox does not
    // also activate and double-toggle the switch on a direct click.
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    self->pressed = TRUE;
    self->stretch_spring.set_target(1.0f, kSpringSnappy);
    sw_ensure_tick(self);
}

static void
sw_on_released(GtkGestureClick*, int, double x, double y, gpointer user_data)
{
    auto* self = CIRRUS_SWITCH(user_data);
    const bool was_pressed = self->pressed;
    self->pressed = FALSE;
    self->stretch_spring.set_target(0.0f, kSpringBouncy);
    sw_ensure_tick(self);
    if (!was_pressed) return;
    const double w = gtk_widget_get_width(GTK_WIDGET(self));
    const double h = gtk_widget_get_height(GTK_WIDGET(self));
    if (x >= -6.0 && y >= -6.0 && x <= w + 6.0 && y <= h + 6.0) {
        sw_toggle(self);
    }
}

static gboolean
sw_on_key_pressed(GtkEventControllerKey*, guint keyval, guint, GdkModifierType, gpointer user_data)
{
    if (keyval == GDK_KEY_space || keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
        sw_toggle(CIRRUS_SWITCH(user_data));
        return TRUE;
    }
    return FALSE;
}

static void
cirrus_switch_measure(
    GtkWidget*, GtkOrientation orientation, int,
    int* minimum, int* natural, int* minimum_baseline, int* natural_baseline)
{
    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
        *minimum = 44;
        *natural = 44;
    } else {
        *minimum = 24;
        *natural = 24;
    }
    if (minimum_baseline) *minimum_baseline = -1;
    if (natural_baseline) *natural_baseline = -1;
}

static void
cirrus_switch_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    auto* self = CIRRUS_SWITCH(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 2.0f || h <= 2.0f) return;

    const bool dark = is_dark_for_widget(widget);
    const Palette pal = palette_for(dark);
    const bool sensitive = gtk_widget_is_sensitive(widget);
    const float t = std::clamp(self->pos_spring.value, 0.0f, 1.0f);

    // Kinetic horizontal knob stretch when pressed OR moving fast!
    const float vel_stretch = std::clamp(std::fabs(self->pos_spring.velocity) * 0.14f, 0.0f, 0.8f);
    const float stretch = std::clamp(self->stretch_spring.value + vel_stretch, 0.0f, 1.0f);

    if (!sensitive) {
        gtk_snapshot_push_opacity(snapshot, 0.42f);
    }

    const float track_r = h * 0.5f;
    const graphene_rect_t track_rect = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);

    // 1. Track fill smoothly interpolating frosted charcoal <-> Apple System Green
    const GdkRGBA off_track = dark
        ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.16f}
        : GdkRGBA{0.0f, 0.0f, 0.0f, 0.16f};
    const GdkRGBA track_col = lerp_rgba(off_track, pal.accent_green, t);
    draw_squircle_fill(snapshot, &track_rect, track_r, &track_col);

    // Subtle specular glass track rim
    const GdkRGBA rim_t = dark ? GdkRGBA{1.0f, 1.0f, 1.0f, lerpf(0.18f, 0.28f, t)}
                               : GdkRGBA{0.0f, 0.0f, 0.0f, lerpf(0.10f, 0.08f, t)};
    const GdkRGBA rim_b = dark ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.06f}
                               : GdkRGBA{0.0f, 0.0f, 0.0f, 0.04f};
    draw_squircle_rim(snapshot, &track_rect, track_r, 1.0f, &rim_t, &rim_b);

    // 2. White Tahoe knob with kinetic stretch & soft contact shadow
    const float inset = 2.5f;
    const float knob_h = std::max(4.0f, h - inset * 2.0f);
    const float knob_w = knob_h + 4.5f * stretch;
    const float travel = std::max(0.0f, w - inset * 2.0f - knob_w);
    const float knob_x = inset + travel * t;
    const graphene_rect_t knob_rect = GRAPHENE_RECT_INIT(knob_x, inset, knob_w, knob_h);
    const float knob_r = knob_h * 0.5f;

    GskRoundedRect knob_rr;
    gsk_rounded_rect_init_from_rect(&knob_rr, &knob_rect, knob_r);
    const GdkRGBA shadow_col{0.0f, 0.0f, 0.0f, 0.26f};
    gtk_snapshot_append_outset_shadow(snapshot, &knob_rr, &shadow_col, 0.0f, 1.5f, 0.0f, 4.0f);

    const GdkRGBA knob_top{1.0f, 1.0f, 1.0f, 0.99f};
    const GdkRGBA knob_bot{0.93f, 0.94f, 0.96f, 0.99f};
    draw_squircle_gradient(snapshot, &knob_rect, knob_r, &knob_top, &knob_bot);

    if (!sensitive) {
        gtk_snapshot_pop(snapshot);
    }
}

static void
cirrus_switch_dispose(GObject* object)
{
    auto* self = CIRRUS_SWITCH(object);
    if (self->tick_id != 0) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->tick_id);
        self->tick_id = 0;
    }
    G_OBJECT_CLASS(cirrus_switch_parent_class)->dispose(object);
}

static void
cirrus_switch_class_init(CirrusSwitchClass* klass)
{
    GObjectClass* oc = G_OBJECT_CLASS(klass);
    oc->dispose = cirrus_switch_dispose;

    GtkWidgetClass* wc = GTK_WIDGET_CLASS(klass);
    wc->measure = cirrus_switch_measure;
    wc->snapshot = cirrus_switch_snapshot;
    gtk_widget_class_set_accessible_role(wc, GTK_ACCESSIBLE_ROLE_SWITCH);

    sw_signals[SW_SIG_TOGGLED] = g_signal_new(
        "toggled", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_FIRST,
        0, nullptr, nullptr, nullptr, G_TYPE_NONE, 0);
}

static void
cirrus_switch_init(CirrusSwitch* self)
{
    self->pos_spring.snap(0.0f);
    self->stretch_spring.snap(0.0f);
    gtk_widget_set_focusable(GTK_WIDGET(self), TRUE);
    gtk_widget_set_valign(GTK_WIDGET(self), GTK_ALIGN_CENTER);
    gtk_widget_set_cursor_from_name(GTK_WIDGET(self), "pointer");

    GtkGesture* click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 1);
    g_signal_connect(click, "pressed", G_CALLBACK(sw_on_pressed), self);
    g_signal_connect(click, "released", G_CALLBACK(sw_on_released), self);
    gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(click));

    GtkEventController* key = gtk_event_controller_key_new();
    g_signal_connect(key, "key-pressed", G_CALLBACK(sw_on_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), key);
}

GtkWidget*
cirrus_switch_new(gboolean active)
{
    auto* self = CIRRUS_SWITCH(g_object_new(CIRRUS_TYPE_SWITCH, nullptr));
    cirrus_switch_set_active_immediate(self, active);
    return GTK_WIDGET(self);
}

gboolean
cirrus_switch_get_active(CirrusSwitch* self)
{
    g_return_val_if_fail(CIRRUS_IS_SWITCH(self), FALSE);
    return self->active;
}

void
cirrus_switch_set_active(CirrusSwitch* self, gboolean active)
{
    g_return_if_fail(CIRRUS_IS_SWITCH(self));
    const gboolean normalized = active ? TRUE : FALSE;
    if (self->active == normalized) return;
    self->active = normalized;
    self->pos_spring.set_target(normalized ? 1.0f : 0.0f, kSpringBouncy);
    sw_ensure_tick(self);
}

void
cirrus_switch_set_active_immediate(CirrusSwitch* self, gboolean active)
{
    g_return_if_fail(CIRRUS_IS_SWITCH(self));
    const gboolean normalized = active ? TRUE : FALSE;
    self->active = normalized;
    self->pos_spring.snap(normalized ? 1.0f : 0.0f);
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

namespace {

constexpr const char* kUpgradedSwitchKey = "cirrus-upgraded-switch";
constexpr const char* kSwitchSyncingKey  = "cirrus-switch-syncing";

static void
on_cirrus_switch_toggled_sync(CirrusSwitch* cs, gpointer user_data)
{
    auto* sw = GTK_SWITCH(user_data);
    if (g_object_get_data(G_OBJECT(sw), kSwitchSyncingKey) != nullptr) {
        return;
    }

    g_object_set_data(G_OBJECT(sw), kSwitchSyncingKey, GINT_TO_POINTER(1));
    const gboolean desired = cirrus_switch_get_active(cs) ? TRUE : FALSE;
    if (gtk_switch_get_active(sw) != desired) {
        // If the GtkSwitch is bound to a GAction, activate it so GTK's action helper
        // runs; otherwise gtk_switch_set_active() emits both state-set and notify::active.
        if (GTK_IS_ACTIONABLE(sw) && gtk_actionable_get_action_name(GTK_ACTIONABLE(sw)) != nullptr) {
            gtk_widget_activate(GTK_WIDGET(sw));
        } else {
            gtk_switch_set_active(sw, desired);
        }
    }
    g_object_set_data(G_OBJECT(sw), kSwitchSyncingKey, nullptr);

    // If a state-set or notify::active handler synchronously reverted the native switch,
    // reflect the authoritative native state back onto the CirrusSwitch.
    const gboolean actual = gtk_switch_get_active(sw) ? TRUE : FALSE;
    if (actual != (cirrus_switch_get_active(cs) ? TRUE : FALSE)) {
        cirrus_switch_set_active(cs, actual);
    }
}

static void
on_gtk_switch_notify_active_sync(GObject* obj, GParamSpec*, gpointer user_data)
{
    auto* sw = GTK_SWITCH(obj);
    auto* cs = CIRRUS_SWITCH(user_data);
    if (g_object_get_data(G_OBJECT(sw), kSwitchSyncingKey) != nullptr) {
        return;
    }

    g_object_set_data(G_OBJECT(sw), kSwitchSyncingKey, GINT_TO_POINTER(1));
    const gboolean active = gtk_switch_get_active(sw) ? TRUE : FALSE;
    if (gtk_widget_get_mapped(GTK_WIDGET(cs))) {
        cirrus_switch_set_active(cs, active);
    } else {
        cirrus_switch_set_active_immediate(cs, active);
    }
    g_object_set_data(G_OBJECT(sw), kSwitchSyncingKey, nullptr);
}

static void
on_gtk_switch_notify_sensitive_sync(GObject* obj, GParamSpec*, gpointer user_data)
{
    auto* sw_w = GTK_WIDGET(obj);
    auto* cs_w = GTK_WIDGET(user_data);
    gtk_widget_set_sensitive(cs_w, gtk_widget_get_sensitive(sw_w));
}

static void
upgrade_single_gtk_switch(GtkSwitch* sw)
{
    if (!sw || !GTK_IS_SWITCH(sw)) return;
    if (g_object_get_data(G_OBJECT(sw), kUpgradedSwitchKey) != nullptr) return;

    GtkWidget* sw_w = GTK_WIDGET(sw);
    GtkWidget* parent = gtk_widget_get_parent(sw_w);
    if (!parent) return;

    const bool parent_is_box = GTK_IS_BOX(parent);
    bool parent_is_grid = false;
    int grid_col = 0;
    int grid_row = 0;
    int grid_col_span = 1;
    int grid_row_span = 1;

    if (!parent_is_box && GTK_IS_GRID(parent)) {
        GtkLayoutManager* lm = gtk_widget_get_layout_manager(parent);
        if (GTK_IS_GRID_LAYOUT(lm)) {
            GtkLayoutChild* lc = gtk_layout_manager_get_layout_child(lm, sw_w);
            if (GTK_IS_GRID_LAYOUT_CHILD(lc)) {
                auto* glc = GTK_GRID_LAYOUT_CHILD(lc);
                grid_col = gtk_grid_layout_child_get_column(glc);
                grid_row = gtk_grid_layout_child_get_row(glc);
                grid_col_span = gtk_grid_layout_child_get_column_span(glc);
                grid_row_span = gtk_grid_layout_child_get_row_span(glc);
                parent_is_grid = true;
            }
        }
    }

    if (!parent_is_box && !parent_is_grid) {
        return;
    }

    GtkWidget* cs_w = cirrus_switch_new(gtk_switch_get_active(sw));
    auto* cs = CIRRUS_SWITCH(cs_w);

    gtk_widget_set_sensitive(cs_w, gtk_widget_get_sensitive(sw_w));
    gtk_widget_set_hexpand(cs_w, gtk_widget_get_hexpand(sw_w));
    gtk_widget_set_vexpand(cs_w, gtk_widget_get_vexpand(sw_w));
    gtk_widget_set_valign(cs_w, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(cs_w, GTK_ALIGN_END);
    gtk_widget_set_margin_start(cs_w, gtk_widget_get_margin_start(sw_w));
    gtk_widget_set_margin_end(cs_w, gtk_widget_get_margin_end(sw_w));
    gtk_widget_set_margin_top(cs_w, gtk_widget_get_margin_top(sw_w));
    gtk_widget_set_margin_bottom(cs_w, gtk_widget_get_margin_bottom(sw_w));
    if (const char* tip = gtk_widget_get_tooltip_text(sw_w); tip && *tip) {
        gtk_widget_set_tooltip_text(cs_w, tip);
    }

    if (parent_is_box) {
        gtk_box_insert_child_after(GTK_BOX(parent), cs_w, sw_w);
    } else {
        gtk_grid_attach(GTK_GRID(parent), cs_w, grid_col, grid_row, grid_col_span, grid_row_span);
    }

    gtk_widget_set_visible(sw_w, FALSE);
    g_object_set_data(G_OBJECT(sw), kUpgradedSwitchKey, cs_w);

    g_signal_connect_object(
        cs, "toggled",
        G_CALLBACK(on_cirrus_switch_toggled_sync), sw, G_CONNECT_DEFAULT);
    g_signal_connect_object(
        sw, "notify::active",
        G_CALLBACK(on_gtk_switch_notify_active_sync), cs, G_CONNECT_DEFAULT);
    g_signal_connect_object(
        sw, "notify::sensitive",
        G_CALLBACK(on_gtk_switch_notify_sensitive_sync), cs, G_CONNECT_DEFAULT);
}

static void
upgrade_switches_walk(GtkWidget* widget, GHashTable* visited)
{
    if (!widget || !GTK_IS_WIDGET(widget)) return;
    if (g_hash_table_contains(visited, widget)) return;
    g_hash_table_add(visited, widget);

    if (GTK_IS_SWITCH(widget)) {
        upgrade_single_gtk_switch(GTK_SWITCH(widget));
        return;
    }

    // Walk standard GTK4 widget children (snapshot next sibling before recursing
    // because upgrading a GtkSwitch inserts a CirrusSwitch sibling right after it).
    for (GtkWidget* child = gtk_widget_get_first_child(widget); child != nullptr; ) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        upgrade_switches_walk(child, visited);
        child = next;
    }

    // Also walk containers whose logical children may not yet be parented via
    // gtk_widget_set_parent (notably AdwDialog before adw_dialog_present()).
    if (ADW_IS_DIALOG(widget)) {
        upgrade_switches_walk(adw_dialog_get_child(ADW_DIALOG(widget)), visited);
    }
    if (ADW_IS_TOOLBAR_VIEW(widget)) {
        upgrade_switches_walk(adw_toolbar_view_get_content(ADW_TOOLBAR_VIEW(widget)), visited);
    }
    if (ADW_IS_NAVIGATION_SPLIT_VIEW(widget)) {
        if (AdwNavigationPage* sidebar = adw_navigation_split_view_get_sidebar(ADW_NAVIGATION_SPLIT_VIEW(widget))) {
            upgrade_switches_walk(GTK_WIDGET(sidebar), visited);
        }
        if (AdwNavigationPage* content = adw_navigation_split_view_get_content(ADW_NAVIGATION_SPLIT_VIEW(widget))) {
            upgrade_switches_walk(GTK_WIDGET(content), visited);
        }
    }
    if (ADW_IS_NAVIGATION_PAGE(widget)) {
        upgrade_switches_walk(adw_navigation_page_get_child(ADW_NAVIGATION_PAGE(widget)), visited);
    }
    if (ADW_IS_NAVIGATION_VIEW(widget)) {
        if (GListModel* stack_model = adw_navigation_view_get_navigation_stack(ADW_NAVIGATION_VIEW(widget))) {
            const guint n = g_list_model_get_n_items(stack_model);
            for (guint i = 0; i < n; ++i) {
                gpointer item = g_list_model_get_item(stack_model, i);
                if (GTK_IS_WIDGET(item)) {
                    upgrade_switches_walk(GTK_WIDGET(item), visited);
                }
                if (item) g_object_unref(item);
            }
            g_object_unref(stack_model);
        }
    }
    if (GTK_IS_STACK(widget)) {
        if (GtkSelectionModel* pages = gtk_stack_get_pages(GTK_STACK(widget))) {
            const guint n = g_list_model_get_n_items(G_LIST_MODEL(pages));
            for (guint i = 0; i < n; ++i) {
                gpointer item = g_list_model_get_item(G_LIST_MODEL(pages), i);
                if (GTK_IS_STACK_PAGE(item)) {
                    upgrade_switches_walk(gtk_stack_page_get_child(GTK_STACK_PAGE(item)), visited);
                }
                if (item) g_object_unref(item);
            }
            g_object_unref(pages);
        }
    }
    if (ADW_IS_VIEW_STACK(widget)) {
        if (GtkSelectionModel* pages = adw_view_stack_get_pages(ADW_VIEW_STACK(widget))) {
            const guint n = g_list_model_get_n_items(G_LIST_MODEL(pages));
            for (guint i = 0; i < n; ++i) {
                gpointer item = g_list_model_get_item(G_LIST_MODEL(pages), i);
                if (ADW_IS_VIEW_STACK_PAGE(item)) {
                    upgrade_switches_walk(adw_view_stack_page_get_child(ADW_VIEW_STACK_PAGE(item)), visited);
                }
                if (item) g_object_unref(item);
            }
            g_object_unref(pages);
        }
    }
    if (GTK_IS_SCROLLED_WINDOW(widget)) {
        upgrade_switches_walk(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(widget)), visited);
    }
    if (GTK_IS_POPOVER(widget)) {
        upgrade_switches_walk(gtk_popover_get_child(GTK_POPOVER(widget)), visited);
    }
}

} // namespace

void
cirrus_upgrade_gtk_switches_in_tree(GtkWidget* root)
{
    if (!root || !GTK_IS_WIDGET(root)) return;
    GHashTable* visited = g_hash_table_new(g_direct_hash, g_direct_equal);
    upgrade_switches_walk(root, visited);
    g_hash_table_unref(visited);
}

/* =========================================================================
 * 4. CirrusSegmented — Spring-Gliding Liquid Glass Pill Control
 * ========================================================================= */
struct _CirrusSegmented {
    GtkWidget parent_instance;
    std::vector<std::string>* labels;
    guint selected;
    int hovered_index;

    Spring thumb_spring;
    guint tick_id;
    gint64 last_frame_us;
};

enum {
    SEG_SIG_SELECTED_CHANGED = 0,
    SEG_N_SIGNALS,
};
static guint seg_signals[SEG_N_SIGNALS] = {0};

G_DEFINE_TYPE(CirrusSegmented, cirrus_segmented, GTK_TYPE_WIDGET)

static gboolean
seg_tick_cb(GtkWidget* widget, GdkFrameClock* clock, gpointer)
{
    auto* self = CIRRUS_SEGMENTED(widget);
    const gint64 now_us = gdk_frame_clock_get_frame_time(clock);
    float dt = 1.0f / 60.0f;
    if (self->last_frame_us > 0 && now_us > self->last_frame_us) {
        dt = static_cast<float>(now_us - self->last_frame_us) * 1e-6f;
    }
    self->last_frame_us = now_us;

    const bool running = self->thumb_spring.step(dt);
    gtk_widget_queue_draw(widget);
    if (!running) {
        self->tick_id = 0;
        self->last_frame_us = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void
seg_ensure_tick(CirrusSegmented* self)
{
    if (self->tick_id == 0) {
        self->last_frame_us = 0;
        self->tick_id = gtk_widget_add_tick_callback(GTK_WIDGET(self), seg_tick_cb, nullptr, nullptr);
    }
}

static int
seg_index_at_x(CirrusSegmented* self, double x)
{
    const size_t n = self->labels ? self->labels->size() : 0;
    if (n == 0) return -1;
    const double w = gtk_widget_get_width(GTK_WIDGET(self));
    if (w <= 1.0) return -1;
    const int idx = static_cast<int>(std::floor((x / w) * static_cast<double>(n)));
    return std::clamp(idx, 0, static_cast<int>(n - 1));
}

static void
seg_on_motion(GtkEventControllerMotion*, double x, double, gpointer user_data)
{
    auto* self = CIRRUS_SEGMENTED(user_data);
    const int idx = seg_index_at_x(self, x);
    if (idx != self->hovered_index) {
        self->hovered_index = idx;
        gtk_widget_queue_draw(GTK_WIDGET(self));
    }
}

static void
seg_on_leave(GtkEventControllerMotion*, gpointer user_data)
{
    auto* self = CIRRUS_SEGMENTED(user_data);
    if (self->hovered_index != -1) {
        self->hovered_index = -1;
        gtk_widget_queue_draw(GTK_WIDGET(self));
    }
}

static void
seg_on_released(GtkGestureClick*, int, double x, double y, gpointer user_data)
{
    auto* self = CIRRUS_SEGMENTED(user_data);
    const double h = gtk_widget_get_height(GTK_WIDGET(self));
    if (y < 0.0 || y > h) return;
    const int idx = seg_index_at_x(self, x);
    if (idx >= 0 && static_cast<guint>(idx) != self->selected) {
        cirrus_segmented_set_selected(self, static_cast<guint>(idx));
        g_signal_emit(self, seg_signals[SEG_SIG_SELECTED_CHANGED], 0, self->selected);
    }
}

static void
cirrus_segmented_measure(
    GtkWidget* widget, GtkOrientation orientation, int,
    int* minimum, int* natural, int* minimum_baseline, int* natural_baseline)
{
    auto* self = CIRRUS_SEGMENTED(widget);
    if (orientation == GTK_ORIENTATION_VERTICAL) {
        *minimum = 34;
        *natural = 34;
    } else {
        float max_seg_w = 56.0f;
        const size_t n = self->labels ? self->labels->size() : 0;
        if (self->labels) {
            for (const auto& s : *self->labels) {
                float tw = 0.0f, th = 0.0f;
                measure_pango_text(widget, s.c_str(), 12.0f, PANGO_WEIGHT_MEDIUM, &tw, &th);
                max_seg_w = std::max(max_seg_w, tw + 22.0f);
            }
        }
        const int total = std::max(64, static_cast<int>(std::ceil(max_seg_w * static_cast<float>(std::max<size_t>(1, n)))) + 8);
        *minimum = total;
        *natural = total;
    }
    if (minimum_baseline) *minimum_baseline = -1;
    if (natural_baseline) *natural_baseline = -1;
}

static void
cirrus_segmented_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    auto* self = CIRRUS_SEGMENTED(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    const size_t n = self->labels ? self->labels->size() : 0;
    if (w <= 2.0f || h <= 2.0f || n == 0) return;

    const bool dark = is_dark_for_widget(widget);
    const Palette pal = palette_for(dark);
    const graphene_rect_t track = GRAPHENE_RECT_INIT(0.0f, 0.0f, w, h);
    const float track_r = std::min(11.0f, h * 0.5f);

    // 1. Recessed Tahoe glass capsule track
    draw_glass_surface(snapshot, &track, track_r, GlassStyle::Recessed, dark);

    // 2. Floating Liquid Glass inner pill thumb smoothly spring-gliding to selected segment
    const float pad = 3.0f;
    const float inner_w = std::max(0.0f, w - pad * 2.0f);
    const float seg_w = inner_w / static_cast<float>(n);
    const float thumb_pos = std::clamp(self->thumb_spring.value, 0.0f, static_cast<float>(n - 1));
    const graphene_rect_t thumb = GRAPHENE_RECT_INIT(
        pad + thumb_pos * seg_w, pad, seg_w, std::max(0.0f, h - pad * 2.0f));
    const float thumb_r = std::max(4.0f, track_r - pad);

    // Hover hint on hovered unselected segment
    if (self->hovered_index >= 0 && static_cast<size_t>(self->hovered_index) < n &&
        static_cast<guint>(self->hovered_index) != self->selected) {
        const graphene_rect_t hrect = GRAPHENE_RECT_INIT(
            pad + static_cast<float>(self->hovered_index) * seg_w, pad, seg_w, std::max(0.0f, h - pad * 2.0f));
        const GdkRGBA hcol = dark ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.055f}
                                  : GdkRGBA{0.0f, 0.0f, 0.0f, 0.045f};
        draw_squircle_fill(snapshot, &hrect, thumb_r, &hcol);
    }

    draw_glass_surface(snapshot, &thumb, thumb_r, GlassStyle::Pill, dark);

    // 3. Crisp Pango labels for each segment
    for (size_t i = 0; i < n; ++i) {
        const bool is_sel = (static_cast<guint>(i) == self->selected);
        const GdkRGBA& col = is_sel ? pal.text_primary : pal.text_secondary;
        draw_pango_text(
            snapshot, widget, (*self->labels)[i].c_str(),
            pad + static_cast<float>(i) * seg_w + 4.0f, 0.0f,
            std::max(0.0f, seg_w - 8.0f), h,
            &col, 12.0f, is_sel ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_MEDIUM,
            PANGO_ALIGN_CENTER, true);
    }
}

static void
cirrus_segmented_dispose(GObject* object)
{
    auto* self = CIRRUS_SEGMENTED(object);
    if (self->tick_id != 0) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->tick_id);
        self->tick_id = 0;
    }
    G_OBJECT_CLASS(cirrus_segmented_parent_class)->dispose(object);
}

static void
cirrus_segmented_finalize(GObject* object)
{
    auto* self = CIRRUS_SEGMENTED(object);
    delete self->labels;
    self->labels = nullptr;
    G_OBJECT_CLASS(cirrus_segmented_parent_class)->finalize(object);
}

static void
cirrus_segmented_class_init(CirrusSegmentedClass* klass)
{
    GObjectClass* oc = G_OBJECT_CLASS(klass);
    oc->dispose = cirrus_segmented_dispose;
    oc->finalize = cirrus_segmented_finalize;

    GtkWidgetClass* wc = GTK_WIDGET_CLASS(klass);
    wc->measure = cirrus_segmented_measure;
    wc->snapshot = cirrus_segmented_snapshot;

    seg_signals[SEG_SIG_SELECTED_CHANGED] = g_signal_new(
        "selected-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_FIRST,
        0, nullptr, nullptr, nullptr, G_TYPE_NONE, 1, G_TYPE_UINT);
}

static void
cirrus_segmented_init(CirrusSegmented* self)
{
    self->labels = new std::vector<std::string>();
    self->hovered_index = -1;
    self->thumb_spring.snap(0.0f);
    gtk_widget_set_cursor_from_name(GTK_WIDGET(self), "pointer");

    GtkEventController* motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "motion", G_CALLBACK(seg_on_motion), self);
    g_signal_connect(motion, "leave", G_CALLBACK(seg_on_leave), self);
    gtk_widget_add_controller(GTK_WIDGET(self), motion);

    GtkGesture* click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 1);
    g_signal_connect(click, "released", G_CALLBACK(seg_on_released), self);
    gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(click));
}

GtkWidget*
cirrus_segmented_new(void)
{
    return GTK_WIDGET(g_object_new(CIRRUS_TYPE_SEGMENTED, nullptr));
}

void
cirrus_segmented_append(CirrusSegmented* self, const char* label)
{
    g_return_if_fail(CIRRUS_IS_SEGMENTED(self));
    self->labels->emplace_back(label ? label : "");
    gtk_widget_queue_resize(GTK_WIDGET(self));
}

void
cirrus_segmented_set_label(CirrusSegmented* self, guint index, const char* label)
{
    g_return_if_fail(CIRRUS_IS_SEGMENTED(self));
    if (!self->labels || index >= self->labels->size()) return;
    (*self->labels)[index] = label ? label : "";
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

guint
cirrus_segmented_get_selected(CirrusSegmented* self)
{
    g_return_val_if_fail(CIRRUS_IS_SEGMENTED(self), 0);
    return self->selected;
}

void
cirrus_segmented_set_selected(CirrusSegmented* self, guint index)
{
    g_return_if_fail(CIRRUS_IS_SEGMENTED(self));
    if (!self->labels || self->labels->empty()) return;
    const guint clamped = std::min<guint>(index, static_cast<guint>(self->labels->size() - 1));
    self->selected = clamped;
    self->thumb_spring.set_target(static_cast<float>(clamped), kSpringSmooth);
    seg_ensure_tick(self);
}

void
cirrus_segmented_set_selected_immediate(CirrusSegmented* self, guint index)
{
    g_return_if_fail(CIRRUS_IS_SEGMENTED(self));
    if (!self->labels || self->labels->empty()) return;
    const guint clamped = std::min<guint>(index, static_cast<guint>(self->labels->size() - 1));
    self->selected = clamped;
    self->thumb_spring.snap(static_cast<float>(clamped));
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

guint
cirrus_segmented_get_n_items(CirrusSegmented* self)
{
    g_return_val_if_fail(CIRRUS_IS_SEGMENTED(self), 0);
    return self->labels ? static_cast<guint>(self->labels->size()) : 0;
}

/* =========================================================================
 * 5. CirrusSlider — Apple Control Center GPU Pill Slider
 * ========================================================================= */
struct _CirrusSlider {
    GtkWidget parent_instance;
    double min_val;
    double max_val;
    double value;
    double drag_start_x;
    gboolean dragging;

    Spring hover_spring;
    guint tick_id;
    gint64 last_frame_us;
};

enum {
    SLD_SIG_VALUE_CHANGED = 0,
    SLD_N_SIGNALS,
};
static guint sld_signals[SLD_N_SIGNALS] = {0};

G_DEFINE_TYPE(CirrusSlider, cirrus_slider, GTK_TYPE_WIDGET)

static gboolean
sld_tick_cb(GtkWidget* widget, GdkFrameClock* clock, gpointer)
{
    auto* self = CIRRUS_SLIDER(widget);
    const gint64 now_us = gdk_frame_clock_get_frame_time(clock);
    float dt = 1.0f / 60.0f;
    if (self->last_frame_us > 0 && now_us > self->last_frame_us) {
        dt = static_cast<float>(now_us - self->last_frame_us) * 1e-6f;
    }
    self->last_frame_us = now_us;
    const bool r = self->hover_spring.step(dt);
    gtk_widget_queue_draw(widget);
    if (!r) {
        self->tick_id = 0;
        self->last_frame_us = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void
sld_ensure_tick(CirrusSlider* self)
{
    if (self->tick_id == 0) {
        self->last_frame_us = 0;
        self->tick_id = gtk_widget_add_tick_callback(GTK_WIDGET(self), sld_tick_cb, nullptr, nullptr);
    }
}

static void
sld_update_from_x(CirrusSlider* self, double x)
{
    const double w = std::max(1.0, static_cast<double>(gtk_widget_get_width(GTK_WIDGET(self))) - 18.0);
    const double frac = std::clamp((x - 9.0) / w, 0.0, 1.0);
    const double next = self->min_val + frac * (self->max_val - self->min_val);
    if (std::fabs(next - self->value) > 1e-5) {
        self->value = next;
        gtk_widget_queue_draw(GTK_WIDGET(self));
        g_signal_emit(self, sld_signals[SLD_SIG_VALUE_CHANGED], 0, self->value);
    }
}

static void
sld_on_enter(GtkEventControllerMotion*, double, double, gpointer user_data)
{
    auto* self = CIRRUS_SLIDER(user_data);
    self->hover_spring.set_target(1.0f, kSpringSnappy);
    sld_ensure_tick(self);
}

static void
sld_on_leave(GtkEventControllerMotion*, gpointer user_data)
{
    auto* self = CIRRUS_SLIDER(user_data);
    if (!self->dragging) {
        self->hover_spring.set_target(0.0f, kSpringSnappy);
        sld_ensure_tick(self);
    }
}

static void
sld_on_drag_begin(GtkGestureDrag*, double x, double, gpointer user_data)
{
    auto* self = CIRRUS_SLIDER(user_data);
    self->dragging = TRUE;
    self->drag_start_x = x;
    self->hover_spring.set_target(1.0f, kSpringSnappy);
    sld_ensure_tick(self);
    sld_update_from_x(self, x);
}

static void
sld_on_drag_update(GtkGestureDrag*, double ox, double, gpointer user_data)
{
    auto* self = CIRRUS_SLIDER(user_data);
    sld_update_from_x(self, self->drag_start_x + ox);
}

static void
sld_on_drag_end(GtkGestureDrag*, double, double, gpointer user_data)
{
    auto* self = CIRRUS_SLIDER(user_data);
    self->dragging = FALSE;
    self->hover_spring.set_target(0.0f, kSpringSnappy);
    sld_ensure_tick(self);
}

static void
cirrus_slider_measure(
    GtkWidget*, GtkOrientation orientation, int,
    int* minimum, int* natural, int* minimum_baseline, int* natural_baseline)
{
    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
        *minimum = 120;
        *natural = 180;
    } else {
        *minimum = 24;
        *natural = 24;
    }
    if (minimum_baseline) *minimum_baseline = -1;
    if (natural_baseline) *natural_baseline = -1;
}

static void
cirrus_slider_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    auto* self = CIRRUS_SLIDER(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 20.0f || h <= 4.0f) return;

    const bool dark = is_dark_for_widget(widget);
    const float hov = std::clamp(self->hover_spring.value, 0.0f, 1.0f);
    const float frac = (self->max_val > self->min_val)
        ? static_cast<float>(std::clamp((self->value - self->min_val) / (self->max_val - self->min_val), 0.0, 1.0))
        : 0.0f;

    const float track_h = lerpf(5.0f, 6.5f, hov);
    const float track_y = (h - track_h) * 0.5f;
    const graphene_rect_t track = GRAPHENE_RECT_INIT(9.0f, track_y, w - 18.0f, track_h);
    const GdkRGBA bg_col = dark ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.14f}
                                : GdkRGBA{0.0f, 0.0f, 0.0f, 0.12f};
    draw_squircle_fill(snapshot, &track, track_h * 0.5f, &bg_col);

    const float fill_w = std::max(track_h, (w - 18.0f) * frac);
    const graphene_rect_t active = GRAPHENE_RECT_INIT(9.0f, track_y, fill_w, track_h);
    const GdkRGBA fg_col = dark ? GdkRGBA{0.96f, 0.96f, 0.98f, 0.92f}
                                : GdkRGBA{0.10f, 0.11f, 0.14f, 0.90f};
    draw_squircle_fill(snapshot, &active, track_h * 0.5f, &fg_col);

    const float knob_d = lerpf(15.0f, 18.0f, hov);
    const float kx = 9.0f + (w - 18.0f) * frac - knob_d * 0.5f;
    const float ky = (h - knob_d) * 0.5f;
    const graphene_rect_t knob = GRAPHENE_RECT_INIT(kx, ky, knob_d, knob_d);
    GskRoundedRect krr;
    gsk_rounded_rect_init_from_rect(&krr, &knob, knob_d * 0.5f);
    const GdkRGBA sh{0.0f, 0.0f, 0.0f, 0.30f};
    gtk_snapshot_append_outset_shadow(snapshot, &krr, &sh, 0.0f, 1.5f, 0.0f, 5.0f);
    const GdkRGBA kt{1.0f, 1.0f, 1.0f, 0.99f};
    const GdkRGBA kb{0.92f, 0.93f, 0.95f, 0.99f};
    draw_squircle_gradient(snapshot, &knob, knob_d * 0.5f, &kt, &kb);
}

static void
cirrus_slider_dispose(GObject* object)
{
    auto* self = CIRRUS_SLIDER(object);
    if (self->tick_id != 0) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->tick_id);
        self->tick_id = 0;
    }
    G_OBJECT_CLASS(cirrus_slider_parent_class)->dispose(object);
}

static void
cirrus_slider_class_init(CirrusSliderClass* klass)
{
    GObjectClass* oc = G_OBJECT_CLASS(klass);
    oc->dispose = cirrus_slider_dispose;

    GtkWidgetClass* wc = GTK_WIDGET_CLASS(klass);
    wc->measure = cirrus_slider_measure;
    wc->snapshot = cirrus_slider_snapshot;

    sld_signals[SLD_SIG_VALUE_CHANGED] = g_signal_new(
        "value-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_FIRST,
        0, nullptr, nullptr, nullptr, G_TYPE_NONE, 1, G_TYPE_DOUBLE);
}

static void
cirrus_slider_init(CirrusSlider* self)
{
    self->min_val = 0.0;
    self->max_val = 1.0;
    self->value = 0.5;
    self->hover_spring.snap(0.0f);
    gtk_widget_set_cursor_from_name(GTK_WIDGET(self), "pointer");

    GtkEventController* motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(sld_on_enter), self);
    g_signal_connect(motion, "leave", G_CALLBACK(sld_on_leave), self);
    gtk_widget_add_controller(GTK_WIDGET(self), motion);

    GtkGesture* drag = gtk_gesture_drag_new();
    g_signal_connect(drag, "drag-begin", G_CALLBACK(sld_on_drag_begin), self);
    g_signal_connect(drag, "drag-update", G_CALLBACK(sld_on_drag_update), self);
    g_signal_connect(drag, "drag-end", G_CALLBACK(sld_on_drag_end), self);
    gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(drag));
}

GtkWidget*
cirrus_slider_new(double min_val, double max_val, double value)
{
    auto* self = CIRRUS_SLIDER(g_object_new(CIRRUS_TYPE_SLIDER, nullptr));
    self->min_val = min_val;
    self->max_val = max_val;
    self->value = std::clamp(value, min_val, max_val);
    return GTK_WIDGET(self);
}

double
cirrus_slider_get_value(CirrusSlider* self)
{
    g_return_val_if_fail(CIRRUS_IS_SLIDER(self), 0.0);
    return self->value;
}

void
cirrus_slider_set_value(CirrusSlider* self, double value)
{
    g_return_if_fail(CIRRUS_IS_SLIDER(self));
    self->value = std::clamp(value, self->min_val, self->max_val);
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

/* =========================================================================
 * 6. CirrusLayoutPreview — GPU-Drawn Browser Wireframe Cards
 * ========================================================================= */
struct _CirrusLayoutPreview {
    GtkWidget parent_instance;
    CirrusLayoutMode mode;
    std::string* label;
    gboolean selected;
    Spring hover_spring;
    Spring select_spring;
    guint tick_id;
    gint64 last_frame_us;
};

enum {
    LP_SIG_CLICKED = 0,
    LP_N_SIGNALS,
};
static guint lp_signals[LP_N_SIGNALS] = {0};

G_DEFINE_TYPE(CirrusLayoutPreview, cirrus_layout_preview, GTK_TYPE_WIDGET)

static gboolean
lp_tick_cb(GtkWidget* widget, GdkFrameClock* clock, gpointer)
{
    auto* self = CIRRUS_LAYOUT_PREVIEW(widget);
    const gint64 now_us = gdk_frame_clock_get_frame_time(clock);
    float dt = 1.0f / 60.0f;
    if (self->last_frame_us > 0 && now_us > self->last_frame_us) {
        dt = static_cast<float>(now_us - self->last_frame_us) * 1e-6f;
    }
    self->last_frame_us = now_us;
    const bool r1 = self->hover_spring.step(dt);
    const bool r2 = self->select_spring.step(dt);
    gtk_widget_queue_draw(widget);
    if (!r1 && !r2) {
        self->tick_id = 0;
        self->last_frame_us = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void
lp_ensure_tick(CirrusLayoutPreview* self)
{
    if (self->tick_id == 0) {
        self->last_frame_us = 0;
        self->tick_id = gtk_widget_add_tick_callback(GTK_WIDGET(self), lp_tick_cb, nullptr, nullptr);
    }
}

static void
lp_on_enter(GtkEventControllerMotion*, double, double, gpointer user_data)
{
    auto* self = CIRRUS_LAYOUT_PREVIEW(user_data);
    self->hover_spring.set_target(1.0f, kSpringSnappy);
    lp_ensure_tick(self);
}

static void
lp_on_leave(GtkEventControllerMotion*, gpointer user_data)
{
    auto* self = CIRRUS_LAYOUT_PREVIEW(user_data);
    self->hover_spring.set_target(0.0f, kSpringSnappy);
    lp_ensure_tick(self);
}

static void
lp_on_released(GtkGestureClick*, int, double, double, gpointer user_data)
{
    auto* self = CIRRUS_LAYOUT_PREVIEW(user_data);
    g_signal_emit(self, lp_signals[LP_SIG_CLICKED], 0);
}

static void
cirrus_layout_preview_measure(
    GtkWidget*, GtkOrientation orientation, int,
    int* minimum, int* natural, int* minimum_baseline, int* natural_baseline)
{
    if (orientation == GTK_ORIENTATION_HORIZONTAL) {
        *minimum = 114;
        *natural = 122;
    } else {
        *minimum = 96;
        *natural = 98;
    }
    if (minimum_baseline) *minimum_baseline = -1;
    if (natural_baseline) *natural_baseline = -1;
}

static void
cirrus_layout_preview_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    auto* self = CIRRUS_LAYOUT_PREVIEW(widget);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));
    if (w <= 10.0f || h <= 10.0f) return;

    const bool dark = is_dark_for_widget(widget);
    const Palette pal = palette_for(dark);
    const float hov = std::clamp(self->hover_spring.value, 0.0f, 1.0f);
    const float sel = std::clamp(self->select_spring.value, 0.0f, 1.0f);

    const float preview_h = h - 24.0f;
    const graphene_rect_t card = GRAPHENE_RECT_INIT(2.0f, 2.0f, w - 4.0f, preview_h - 2.0f);

    // Mini browser window frame (squircle GPU glass card)
    draw_glass_surface(snapshot, &card, 11.0f, GlassStyle::Section, dark, hov * 0.65f, 0.0f, 0.0f);

    // Selection glow rim (crisp Tahoe silver-white ring, NOT clunky GNOME blue)
    if (sel > 0.01f) {
        const GdkRGBA ring = dark
            ? GdkRGBA{0.96f, 0.96f, 0.99f, 0.85f * sel}
            : GdkRGBA{0.10f, 0.11f, 0.14f, 0.82f * sel};
        draw_squircle_rim(snapshot, &card, 11.0f, 2.0f, &ring, &ring);
    }

    // Wireframe browser chrome inside the preview card
    const float ix = card.origin.x + 7.0f;
    const float iy = card.origin.y + 7.0f;
    const float iw = card.size.width - 14.0f;
    const float ih = card.size.height - 14.0f;

    const GdkRGBA chrome_pill = dark
        ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.16f + 0.08f * sel}
        : GdkRGBA{0.0f, 0.0f, 0.0f, 0.11f + 0.06f * sel};
    const GdkRGBA active_pill = dark
        ? GdkRGBA{1.0f, 1.0f, 1.0f, 0.34f + 0.12f * sel}
        : GdkRGBA{0.0f, 0.0f, 0.0f, 0.24f + 0.10f * sel};
    const GdkRGBA page_well = dark
        ? GdkRGBA{0.0f, 0.0f, 0.0f, 0.34f}
        : GdkRGBA{1.0f, 1.0f, 1.0f, 0.72f};

    if (self->mode == CK_LAYOUT_STANDARD) {
        // Row 1: centered address bar pill
        const graphene_rect_t addr = GRAPHENE_RECT_INIT(ix + iw * 0.22f, iy, iw * 0.56f, 8.0f);
        draw_squircle_fill(snapshot, &addr, 4.0f, &chrome_pill);
        // Row 2: 3 horizontal tab pills
        const float tw = (iw - 8.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            const graphene_rect_t tab = GRAPHENE_RECT_INIT(ix + static_cast<float>(i) * (tw + 4.0f), iy + 11.5f, tw, 7.5f);
            draw_squircle_fill(snapshot, &tab, 3.5f, i == 0 ? &active_pill : &chrome_pill);
        }
        // Page canvas
        const graphene_rect_t page = GRAPHENE_RECT_INIT(ix, iy + 22.0f, iw, std::max(6.0f, ih - 22.0f));
        draw_squircle_fill(snapshot, &page, 5.0f, &page_well);
    } else if (self->mode == CK_LAYOUT_COMPACT) {
        // Unified single compact row: address pill + 2 inline tabs
        const graphene_rect_t addr = GRAPHENE_RECT_INIT(ix, iy, iw * 0.48f, 9.0f);
        draw_squircle_fill(snapshot, &addr, 4.5f, &active_pill);
        const float tw = (iw * 0.52f - 8.0f) * 0.5f;
        for (int i = 0; i < 2; ++i) {
            const graphene_rect_t tab = GRAPHENE_RECT_INIT(ix + iw * 0.48f + 4.0f + static_cast<float>(i) * (tw + 4.0f), iy, tw, 9.0f);
            draw_squircle_fill(snapshot, &tab, 4.5f, &chrome_pill);
        }
        // Full-height page canvas
        const graphene_rect_t page = GRAPHENE_RECT_INIT(ix, iy + 13.0f, iw, std::max(6.0f, ih - 13.0f));
        draw_squircle_fill(snapshot, &page, 5.0f, &page_well);
    } else {
        // Vertical Liquid Glass Sidebar + Floating Page Canvas
        const float sw = iw * 0.30f;
        const graphene_rect_t sb = GRAPHENE_RECT_INIT(ix, iy, sw, ih);
        draw_squircle_fill(snapshot, &sb, 5.5f, &chrome_pill);
        for (int i = 0; i < 4; ++i) {
            const graphene_rect_t row = GRAPHENE_RECT_INIT(ix + 3.0f, iy + 4.0f + static_cast<float>(i) * 9.5f, sw - 6.0f, 6.5f);
            draw_squircle_fill(snapshot, &row, 3.0f, i == 0 ? &active_pill : &page_well);
        }
        // Right side: floating glass pill + page canvas
        const float px = ix + sw + 5.0f;
        const float pw = std::max(8.0f, iw - sw - 5.0f);
        const graphene_rect_t addr = GRAPHENE_RECT_INIT(px + pw * 0.14f, iy, pw * 0.72f, 8.0f);
        draw_squircle_fill(snapshot, &addr, 4.0f, &chrome_pill);
        const graphene_rect_t page = GRAPHENE_RECT_INIT(px, iy + 12.0f, pw, std::max(6.0f, ih - 12.0f));
        draw_squircle_fill(snapshot, &page, 5.0f, &page_well);
    }

    // Bottom label
    if (self->label && !self->label->empty()) {
        const GdkRGBA& lcol = self->selected ? pal.text_primary : pal.text_secondary;
        draw_pango_text(
            snapshot, widget, self->label->c_str(),
            0.0f, preview_h + 2.0f, w, 20.0f,
            &lcol, 11.5f, self->selected ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_MEDIUM,
            PANGO_ALIGN_CENTER, false);
    }
}

static void
cirrus_layout_preview_dispose(GObject* object)
{
    auto* self = CIRRUS_LAYOUT_PREVIEW(object);
    if (self->tick_id != 0) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->tick_id);
        self->tick_id = 0;
    }
    G_OBJECT_CLASS(cirrus_layout_preview_parent_class)->dispose(object);
}

static void
cirrus_layout_preview_finalize(GObject* object)
{
    auto* self = CIRRUS_LAYOUT_PREVIEW(object);
    delete self->label;
    self->label = nullptr;
    G_OBJECT_CLASS(cirrus_layout_preview_parent_class)->finalize(object);
}

static void
cirrus_layout_preview_class_init(CirrusLayoutPreviewClass* klass)
{
    GObjectClass* oc = G_OBJECT_CLASS(klass);
    oc->dispose = cirrus_layout_preview_dispose;
    oc->finalize = cirrus_layout_preview_finalize;

    GtkWidgetClass* wc = GTK_WIDGET_CLASS(klass);
    wc->measure = cirrus_layout_preview_measure;
    wc->snapshot = cirrus_layout_preview_snapshot;

    lp_signals[LP_SIG_CLICKED] = g_signal_new(
        "clicked", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_FIRST,
        0, nullptr, nullptr, nullptr, G_TYPE_NONE, 0);
}

static void
cirrus_layout_preview_init(CirrusLayoutPreview* self)
{
    self->label = new std::string();
    self->hover_spring.snap(0.0f);
    self->select_spring.snap(0.0f);
    gtk_widget_set_cursor_from_name(GTK_WIDGET(self), "pointer");

    GtkEventController* motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(lp_on_enter), self);
    g_signal_connect(motion, "leave", G_CALLBACK(lp_on_leave), self);
    gtk_widget_add_controller(GTK_WIDGET(self), motion);

    GtkGesture* click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 1);
    g_signal_connect(click, "released", G_CALLBACK(lp_on_released), self);
    gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(click));
}

GtkWidget*
cirrus_layout_preview_new(CirrusLayoutMode mode, const char* label)
{
    auto* self = CIRRUS_LAYOUT_PREVIEW(g_object_new(CIRRUS_TYPE_LAYOUT_PREVIEW, nullptr));
    self->mode = mode;
    if (label) {
        *self->label = label;
    }
    return GTK_WIDGET(self);
}

void
cirrus_layout_preview_set_selected(CirrusLayoutPreview* self, gboolean selected)
{
    g_return_if_fail(CIRRUS_IS_LAYOUT_PREVIEW(self));
    if (self->selected == selected) return;
    self->selected = selected;
    self->select_spring.set_target(selected ? 1.0f : 0.0f, kSpringSnappy);
    lp_ensure_tick(self);
}

gboolean
cirrus_layout_preview_get_selected(CirrusLayoutPreview* self)
{
    g_return_val_if_fail(CIRRUS_IS_LAYOUT_PREVIEW(self), FALSE);
    return self->selected;
}

/* =========================================================================
 * 7. Grouped macOS Tahoe Settings Section Card, Row & Sheet Builders
 * ========================================================================= */
GtkWidget*
cirrus_section_card_new(const char* section_title, GtkBox** out_rows_box)
{
    GtkWidget* wrapper = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_hexpand(wrapper, TRUE);

    if (section_title && *section_title) {
        GtkWidget* hdr = gtk_label_new(section_title);
        gtk_label_set_xalign(GTK_LABEL(hdr), 0.0f);
        gtk_widget_set_margin_start(hdr, 6);
        gtk_widget_add_css_class(hdr, "cirrus-section-title");
        gtk_box_append(GTK_BOX(wrapper), hdr);
    }

    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 12.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 2, 0, 2, 0);
    gtk_widget_set_hexpand(card, TRUE);

    GtkWidget* rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(rows, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), rows);
    gtk_box_append(GTK_BOX(wrapper), card);

    if (out_rows_box) {
        *out_rows_box = GTK_BOX(rows);
    }
    return wrapper;
}

GtkWidget*
cirrus_setting_row_new(const char* title, const char* subtitle, GtkWidget* trailing_widget)
{
    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_hexpand(row, TRUE);
    gtk_widget_add_css_class(row, "cirrus-setting-row");
    gtk_widget_set_margin_start(row, 14);
    gtk_widget_set_margin_end(row, 14);
    gtk_widget_set_margin_top(row, 10);
    gtk_widget_set_margin_bottom(row, 10);

    GtkWidget* text_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(text_box, TRUE);
    gtk_widget_set_valign(text_box, GTK_ALIGN_CENTER);

    // Plain-text gtk_label_new() NEVER interprets '&' as Pango markup!
    GtkWidget* t_lbl = gtk_label_new(title ? title : "");
    gtk_label_set_xalign(GTK_LABEL(t_lbl), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(t_lbl), TRUE);
    gtk_widget_add_css_class(t_lbl, "cirrus-row-title");
    gtk_box_append(GTK_BOX(text_box), t_lbl);

    if (subtitle && *subtitle) {
        GtkWidget* s_lbl = gtk_label_new(subtitle);
        gtk_label_set_xalign(GTK_LABEL(s_lbl), 0.0f);
        gtk_label_set_wrap(GTK_LABEL(s_lbl), TRUE);
        gtk_widget_add_css_class(s_lbl, "cirrus-row-subtitle");
        gtk_box_append(GTK_BOX(text_box), s_lbl);
    }

    gtk_box_append(GTK_BOX(row), text_box);

    if (trailing_widget) {
        gtk_widget_set_valign(trailing_widget, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(row), trailing_widget);

        // Clicking anywhere on the row label area toggles a trailing CirrusSwitch smoothly
        if (CIRRUS_IS_SWITCH(trailing_widget)) {
            GtkGesture* click = gtk_gesture_click_new();
            gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 1);
            g_signal_connect(click, "released", G_CALLBACK(+[](GtkGestureClick*, int, double, double, gpointer ud) {
                auto* sw = CIRRUS_SWITCH(ud);
                cirrus_switch_set_active(sw, !cirrus_switch_get_active(sw));
                g_signal_emit_by_name(sw, "toggled");
            }), trailing_widget);
            gtk_widget_add_controller(text_box, GTK_EVENT_CONTROLLER(click));
            gtk_widget_set_cursor_from_name(text_box, "pointer");
        }
    }

    return row;
}

void
cirrus_section_card_append_row(GtkBox* rows_box, GtkWidget* row)
{
    g_return_if_fail(GTK_IS_BOX(rows_box));
    g_return_if_fail(GTK_IS_WIDGET(row));
    if (gtk_widget_get_first_child(GTK_WIDGET(rows_box)) != nullptr) {
        GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_add_css_class(sep, "cirrus-row-divider");
        gtk_widget_set_margin_start(sep, 14);
        gtk_widget_set_margin_end(sep, 14);
        gtk_box_append(rows_box, sep);
    }
    gtk_box_append(rows_box, row);
}

GtkWidget*
cirrus_sheet_chrome_new(
    const char* title,
    GtkWidget* content,
    int content_width,
    AdwDialog* host_dialog)
{
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SHEET, 18.0f);
    if (content_width > 0) {
        gtk_widget_set_size_request(card, content_width, -1);
    }

    GtkWidget* root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(root_box, TRUE);

    // Sleek Apple Tahoe sheet header with centered title + circular glass close button
    GtkWidget* header = gtk_center_box_new();
    gtk_widget_set_margin_start(header, 16);
    gtk_widget_set_margin_end(header, 12);
    gtk_widget_set_margin_top(header, 12);
    gtk_widget_set_margin_bottom(header, 10);

    GtkWidget* title_lbl = gtk_label_new(title ? title : "");
    gtk_widget_add_css_class(title_lbl, "cirrus-sheet-title");
    gtk_center_box_set_center_widget(GTK_CENTER_BOX(header), title_lbl);

    if (host_dialog) {
        GtkWidget* close_btn = cirrus_button_new_icon("window-close-symbolic", CK_BUTTON_ICON_CIRCLE);
        gtk_widget_set_tooltip_text(close_btn, "Close");
        g_signal_connect_swapped(close_btn, "clicked", G_CALLBACK(adw_dialog_close), host_dialog);
        gtk_center_box_set_end_widget(GTK_CENTER_BOX(header), close_btn);
    }

    gtk_box_append(GTK_BOX(root_box), header);

    GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_add_css_class(sep, "cirrus-row-divider");
    gtk_box_append(GTK_BOX(root_box), sep);

    if (content) {
        gtk_box_append(GTK_BOX(root_box), content);
    }

    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), root_box);
    return card;
}
