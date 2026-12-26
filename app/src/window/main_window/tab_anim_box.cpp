#include "tab_anim_box.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <vector>

namespace {

constexpr guint kOpenDurationMs = 210;
constexpr guint kCloseDurationMs = 165;
constexpr guint kSlideDurationMs = 185;
constexpr gint64 kOpeningFlagExpiryUs = 450'000; // 450 ms
constexpr gint64 kFlipSnapshotExpiryUs = 300'000; // 300 ms

constexpr const char* kOpeningTimestampKey = "orion-tab-anim-opening-us";
constexpr const char* kClosingFlagKey = "orion-tab-anim-closing";

struct FlipSnapshot {
    GtkWidget* container = nullptr; // unowned GtkListView/GtkGridView/GtkRoot identity
    float x = 0.0f;
    float y = 0.0f;
    gint64 timestamp_us = 0;
};

std::unordered_map<GObject*, std::vector<FlipSnapshot>>&
flip_snapshots()
{
    static auto* map = new std::unordered_map<GObject*, std::vector<FlipSnapshot>>();
    return *map;
}

GObject* g_dragged_tab_key = nullptr;

GtkWidget*
flip_container_for_box(OrionTabAnimBox* box)
{
    GtkWidget* w = GTK_WIDGET(box);
    if (GtkWidget* lv = gtk_widget_get_ancestor(w, GTK_TYPE_LIST_VIEW)) return lv;
    if (GtkWidget* gv = gtk_widget_get_ancestor(w, GTK_TYPE_GRID_VIEW)) return gv;
    GtkRoot* root = gtk_widget_get_root(w);
    return root ? GTK_WIDGET(root) : nullptr;
}

struct CloseCompletion {
    std::function<void()> callback;
    int pending = 0;
    bool fired = false;

    void one_done() {
        if (fired) return;
        if (pending > 0) --pending;
        if (pending <= 0) {
            fired = true;
            if (callback) {
                auto cb = std::move(callback);
                cb();
            }
        }
    }
};

// Main-thread-only registry mapping tab key object (OrionWebviewTabContainer*, or AdwTabPage* fallback)
// to currently bound OrionTabAnimBox widgets.
std::unordered_map<GObject*, std::vector<OrionTabAnimBox*>>&
tab_anim_registry()
{
    static auto* reg = new std::unordered_map<GObject*, std::vector<OrionTabAnimBox*>>();
    return *reg;
}

GObject*
tab_key_from_page(AdwTabPage* page)
{
    if (!page) return nullptr;
    GtkWidget* child = adw_tab_page_get_child(page);
    return child ? G_OBJECT(child) : G_OBJECT(page);
}

bool
has_fresh_opening_flag(GObject* key)
{
    if (!key) return false;
    gpointer raw = g_object_get_data(key, kOpeningTimestampKey);
    if (!raw) return false;
    const gint64 marked_us = GPOINTER_TO_SIZE(raw);
    const gint64 age_us = g_get_monotonic_time() - marked_us;
    if (age_us < 0 || age_us > kOpeningFlagExpiryUs) {
        g_object_set_data(key, kOpeningTimestampKey, nullptr);
        return false;
    }
    return true;
}

bool
consume_fresh_opening_flag(GObject* key)
{
    if (!has_fresh_opening_flag(key)) return false;
    g_object_set_data(key, kOpeningTimestampKey, nullptr);
    return true;
}

bool
is_key_closing(GObject* key)
{
    if (!key) return false;
    return g_object_get_data(key, kClosingFlagKey) != nullptr;
}

bool
should_use_scale_only(OrionTabAnimBox* self)
{
    GtkWidget* grid = gtk_widget_get_ancestor(GTK_WIDGET(self), GTK_TYPE_GRID_VIEW);
    if (grid && GTK_IS_GRID_VIEW(grid)) {
        return gtk_grid_view_get_max_columns(GTK_GRID_VIEW(grid)) > 1;
    }
    return false;
}

} // namespace

struct _OrionTabAnimBox {
    GtkWidget parent_instance;

    GtkWidget* child;
    GtkOrientation orientation;
    AdwTabPage* page;     // weak-safe ref held via g_object_ref while bound
    GObject* bound_key;   // unowned key matching registry entry

    AdwAnimation* animation;
    double progress;
    bool closing;
    bool pending_open_anim;
    std::shared_ptr<CloseCompletion> active_close;

    AdwAnimation* slide_anim;
    float slide_x;
    float slide_y;
    float slide_start_x;
    float slide_start_y;
};

enum {
    PROP_0,
    PROP_CHILD,
    PROP_ORIENTATION,
    PROP_PAGE,
    N_PROPS,
};

static GParamSpec* obj_properties[N_PROPS] = {nullptr};

G_DEFINE_TYPE(OrionTabAnimBox, orion_tab_anim_box, GTK_TYPE_WIDGET)

static void
orion_tab_anim_box_unregister(OrionTabAnimBox* self)
{
    if (!self->bound_key) return;
    auto& reg = tab_anim_registry();
    auto it = reg.find(self->bound_key);
    if (it != reg.end()) {
        auto& vec = it->second;
        vec.erase(std::remove(vec.begin(), vec.end(), self), vec.end());
        if (vec.empty()) {
            reg.erase(it);
        }
    }
    self->bound_key = nullptr;
}

static void
orion_tab_anim_box_register(OrionTabAnimBox* self, GObject* key)
{
    if (self->bound_key == key) return;
    orion_tab_anim_box_unregister(self);
    if (!key) return;
    self->bound_key = key;
    tab_anim_registry()[key].push_back(self);
}

static void
orion_tab_anim_box_stop_slide(OrionTabAnimBox* self)
{
    if (self->slide_anim) {
        g_signal_handlers_disconnect_by_data(self->slide_anim, self);
        adw_animation_pause(self->slide_anim);
        g_clear_object(&self->slide_anim);
    }
    self->slide_x = 0.0f;
    self->slide_y = 0.0f;
    self->slide_start_x = 0.0f;
    self->slide_start_y = 0.0f;
}

static void
on_slide_anim_value_cb(double value, gpointer user_data)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(user_data);
    const float t = static_cast<float>(std::clamp(value, 0.0, 1.0));
    self->slide_x = self->slide_start_x * t;
    self->slide_y = self->slide_start_y * t;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

static void
on_slide_anim_done(AdwAnimation* anim, gpointer user_data)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(user_data);
    if (self->slide_anim == anim) {
        g_clear_object(&self->slide_anim);
    }
    self->slide_x = 0.0f;
    self->slide_y = 0.0f;
    self->slide_start_x = 0.0f;
    self->slide_start_y = 0.0f;
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

static void
orion_tab_anim_box_start_slide(OrionTabAnimBox* self, float dx, float dy)
{
    orion_tab_anim_box_stop_slide(self);
    if (!adw_get_enable_animations(GTK_WIDGET(self))) {
        return;
    }

    self->slide_start_x = dx;
    self->slide_start_y = dy;
    self->slide_x = dx;
    self->slide_y = dy;

    AdwAnimationTarget* target = adw_callback_animation_target_new(on_slide_anim_value_cb, self, nullptr);
    AdwAnimation* anim = adw_timed_animation_new(GTK_WIDGET(self), 1.0, 0.0, kSlideDurationMs, target);
    adw_timed_animation_set_easing(ADW_TIMED_ANIMATION(anim), ADW_EASE_OUT_QUART);
    g_signal_connect(anim, "done", G_CALLBACK(on_slide_anim_done), self);
    self->slide_anim = anim;
    adw_animation_play(anim);
}

static void
orion_tab_anim_box_maybe_start_flip(OrionTabAnimBox* self)
{
    auto& snaps = flip_snapshots();
    if (snaps.empty() || !self->bound_key || self->closing) return;

    auto it = snaps.find(self->bound_key);
    if (it == snaps.end()) return;

    GtkWidget* container = flip_container_for_box(self);
    if (!container) return;

    const gint64 now_us = g_get_monotonic_time();
    auto& vec = it->second;
    bool found = false;
    FlipSnapshot matched{};

    for (auto vit = vec.begin(); vit != vec.end(); ++vit) {
        if (vit->container == container) {
            matched = *vit;
            vec.erase(vit);
            found = true;
            break;
        }
    }
    if (vec.empty()) {
        snaps.erase(it);
    }
    if (!found) return;

    const gint64 age_us = now_us - matched.timestamp_us;
    if (age_us < 0 || age_us > kFlipSnapshotExpiryUs) return;

    graphene_point_t zero = GRAPHENE_POINT_INIT(0.0f, 0.0f);
    graphene_point_t new_pt = GRAPHENE_POINT_INIT(0.0f, 0.0f);
    if (!gtk_widget_compute_point(GTK_WIDGET(self), container, &zero, &new_pt)) {
        return;
    }

    const float dx = std::clamp(matched.x - new_pt.x, -600.0f, 600.0f);
    const float dy = std::clamp(matched.y - new_pt.y, -600.0f, 600.0f);
    if (std::abs(dx) > 1.0f || std::abs(dy) > 1.0f) {
        orion_tab_anim_box_start_slide(self, dx, dy);
    }
}

static void
orion_tab_anim_box_sync_dragging_class(OrionTabAnimBox* self)
{
    if (!self->child) return;
    if (g_dragged_tab_key && self->bound_key == g_dragged_tab_key) {
        gtk_widget_add_css_class(self->child, "orion-tab-dragging");
    } else {
        gtk_widget_remove_css_class(self->child, "orion-tab-dragging");
    }
}

static void
orion_tab_anim_box_stop_animation(OrionTabAnimBox* self)
{
    if (self->animation) {
        g_signal_handlers_disconnect_by_data(self->animation, self);
        adw_animation_pause(self->animation);
        g_clear_object(&self->animation);
    }
    if (self->active_close) {
        auto close = std::move(self->active_close);
        close->one_done();
    }
}

static void
orion_tab_anim_box_set_progress(OrionTabAnimBox* self, double progress)
{
    const double clamped = std::clamp(progress, 0.0, 1.0);
    gtk_widget_set_overflow(GTK_WIDGET(self), clamped < 0.9999 ? GTK_OVERFLOW_HIDDEN : GTK_OVERFLOW_VISIBLE);
    if (std::abs(self->progress - clamped) < 1e-5) return;
    self->progress = clamped;
    gtk_widget_queue_resize(GTK_WIDGET(self));
    gtk_widget_queue_draw(GTK_WIDGET(self));
}

static void
on_anim_value_cb(double value, gpointer user_data)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(user_data);
    orion_tab_anim_box_set_progress(self, value);
}

static void
on_open_anim_done(AdwAnimation* anim, gpointer user_data)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(user_data);
    if (self->animation == anim) {
        g_clear_object(&self->animation);
    }
    self->closing = false;
    self->pending_open_anim = false;
    orion_tab_anim_box_set_progress(self, 1.0);
}

static void
on_close_anim_done(AdwAnimation* anim, gpointer user_data)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(user_data);
    if (self->animation == anim) {
        g_clear_object(&self->animation);
    }
    orion_tab_anim_box_set_progress(self, 0.0);
    if (self->active_close) {
        auto close = std::move(self->active_close);
        close->one_done();
    }
}

static void
orion_tab_anim_box_start_open(OrionTabAnimBox* self)
{
    orion_tab_anim_box_stop_animation(self);
    self->closing = false;
    self->pending_open_anim = false;
    gtk_widget_set_can_target(GTK_WIDGET(self), TRUE);

    if (!adw_get_enable_animations(GTK_WIDGET(self))) {
        orion_tab_anim_box_set_progress(self, 1.0);
        return;
    }

    self->progress = 0.0;
    gtk_widget_queue_resize(GTK_WIDGET(self));
    gtk_widget_queue_draw(GTK_WIDGET(self));

    AdwAnimationTarget* target = adw_callback_animation_target_new(on_anim_value_cb, self, nullptr);
    AdwAnimation* anim = adw_timed_animation_new(GTK_WIDGET(self), 0.0, 1.0, kOpenDurationMs, target);
    adw_timed_animation_set_easing(ADW_TIMED_ANIMATION(anim), ADW_EASE_OUT_QUART);
    g_signal_connect(anim, "done", G_CALLBACK(on_open_anim_done), self);
    self->animation = anim;
    adw_animation_play(anim);
}

static void
orion_tab_anim_box_start_close(OrionTabAnimBox* self, std::shared_ptr<CloseCompletion> completion)
{
    if (self->animation) {
        g_signal_handlers_disconnect_by_data(self->animation, self);
        adw_animation_pause(self->animation);
        g_clear_object(&self->animation);
    }
    if (self->active_close) {
        auto prev = std::move(self->active_close);
        prev->one_done();
    }

    self->closing = true;
    self->pending_open_anim = false;
    gtk_widget_set_can_target(GTK_WIDGET(self), FALSE);

    if (!adw_get_enable_animations(GTK_WIDGET(self)) || !gtk_widget_is_drawable(GTK_WIDGET(self))) {
        orion_tab_anim_box_set_progress(self, 0.0);
        if (completion) completion->one_done();
        return;
    }

    self->active_close = std::move(completion);
    const double start_p = std::clamp(self->progress, 0.05, 1.0);
    const guint duration = std::max<guint>(60, static_cast<guint>(std::lround(kCloseDurationMs * start_p)));

    AdwAnimationTarget* target = adw_callback_animation_target_new(on_anim_value_cb, self, nullptr);
    AdwAnimation* anim = adw_timed_animation_new(GTK_WIDGET(self), start_p, 0.0, duration, target);
    adw_timed_animation_set_easing(ADW_TIMED_ANIMATION(anim), ADW_EASE_OUT_CUBIC);
    g_signal_connect(anim, "done", G_CALLBACK(on_close_anim_done), self);
    self->animation = anim;
    adw_animation_play(anim);
}

static void
orion_tab_anim_box_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(orion_tab_anim_box_parent_class)->map(widget);

    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(widget);
    if (!self->bound_key) return;

    if (is_key_closing(self->bound_key)) {
        self->closing = true;
        self->pending_open_anim = false;
        gtk_widget_set_can_target(widget, FALSE);
        orion_tab_anim_box_set_progress(self, 0.0);
        return;
    }

    if (self->pending_open_anim) {
        self->pending_open_anim = false;
        if (consume_fresh_opening_flag(self->bound_key)) {
            orion_tab_anim_box_start_open(self);
        } else {
            orion_tab_anim_box_set_progress(self, 1.0);
        }
    }
}

static void
orion_tab_anim_box_unmap(GtkWidget* widget)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(widget);
    orion_tab_anim_box_stop_slide(self);
    if (self->animation) {
        const bool was_closing = self->closing;
        orion_tab_anim_box_stop_animation(self);
        self->progress = was_closing ? 0.0 : 1.0;
        gtk_widget_set_overflow(widget, self->progress < 0.9999 ? GTK_OVERFLOW_HIDDEN : GTK_OVERFLOW_VISIBLE);
    }
    GTK_WIDGET_CLASS(orion_tab_anim_box_parent_class)->unmap(widget);
}

static void
orion_tab_anim_box_measure(
    GtkWidget* widget,
    GtkOrientation orientation,
    int for_size,
    int* minimum,
    int* natural,
    int* minimum_baseline,
    int* natural_baseline)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(widget);

    if (!self->child || !gtk_widget_should_layout(self->child)) {
        *minimum = 0;
        *natural = 0;
        if (minimum_baseline) *minimum_baseline = -1;
        if (natural_baseline) *natural_baseline = -1;
        return;
    }

    int child_min = 0;
    int child_nat = 0;
    int child_min_base = -1;
    int child_nat_base = -1;

    gtk_widget_measure(
        self->child,
        orientation,
        for_size,
        &child_min,
        &child_nat,
        &child_min_base,
        &child_nat_base);

    const double p = std::clamp(self->progress, 0.0, 1.0);
    if (orientation == self->orientation && p < 0.9999 && !should_use_scale_only(self)) {
        const int scaled_nat = std::max(0, static_cast<int>(std::lround(child_nat * p)));
        const int scaled_min = std::min(scaled_nat, std::max(0, static_cast<int>(std::lround(child_min * p))));
        *natural = scaled_nat;
        *minimum = scaled_min;
        if (minimum_baseline) *minimum_baseline = -1;
        if (natural_baseline) *natural_baseline = -1;
        return;
    }

    *minimum = child_min;
    *natural = child_nat;
    if (minimum_baseline) *minimum_baseline = child_min_base;
    if (natural_baseline) *natural_baseline = child_nat_base;
}

static void
orion_tab_anim_box_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(widget);
    if (!self->child || !gtk_widget_should_layout(self->child)) return;

    const double p = std::clamp(self->progress, 0.0, 1.0);
    if (p >= 0.9999 || should_use_scale_only(self)) {
        gtk_widget_allocate(self->child, width, height, baseline, nullptr);
        return;
    }

    if (self->orientation == GTK_ORIENTATION_VERTICAL) {
        int child_min_h = 0;
        int child_nat_h = 0;
        gtk_widget_measure(
            self->child, GTK_ORIENTATION_VERTICAL, std::max(0, width),
            &child_min_h, &child_nat_h, nullptr, nullptr);
        const int alloc_h = std::max(height, std::max(child_min_h, child_nat_h));
        const float offset_y = static_cast<float>(height - alloc_h) * 0.5f;
        GskTransform* transform = nullptr;
        if (std::abs(offset_y) > 0.25f) {
            graphene_point_t pt = GRAPHENE_POINT_INIT(0.0f, offset_y);
            transform = gsk_transform_translate(nullptr, &pt);
        }
        gtk_widget_allocate(self->child, width, alloc_h, -1, transform);
    } else {
        int child_min_w = 0;
        int child_nat_w = 0;
        gtk_widget_measure(
            self->child, GTK_ORIENTATION_HORIZONTAL, std::max(0, height),
            &child_min_w, &child_nat_w, nullptr, nullptr);
        const int alloc_w = std::max(width, std::max(child_min_w, child_nat_w));
        gtk_widget_allocate(self->child, alloc_w, height, baseline, nullptr);
    }
}

static void
orion_tab_anim_box_snapshot(GtkWidget* widget, GtkSnapshot* snapshot)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(widget);
    if (!self->child) return;

    orion_tab_anim_box_maybe_start_flip(self);

    const bool has_slide = (std::abs(self->slide_x) > 0.05f || std::abs(self->slide_y) > 0.05f);
    const double p = std::clamp(self->progress, 0.0, 1.0);
    if (p <= 0.001) {
        return;
    }

    if (has_slide) {
        gtk_snapshot_save(snapshot);
        graphene_point_t slide_pt = GRAPHENE_POINT_INIT(self->slide_x, self->slide_y);
        gtk_snapshot_translate(snapshot, &slide_pt);
    }

    if (p >= 0.9999) {
        gtk_widget_snapshot_child(widget, self->child, snapshot);
        if (has_slide) {
            gtk_snapshot_restore(snapshot);
        }
        return;
    }

    const float pf = static_cast<float>(p);
    const float alpha = std::clamp(pf * (self->closing ? 1.50f : 1.42f), 0.0f, 1.0f);
    const float w = static_cast<float>(gtk_widget_get_width(widget));
    const float h = static_cast<float>(gtk_widget_get_height(widget));

    gtk_snapshot_push_opacity(snapshot, alpha);
    gtk_snapshot_save(snapshot);

    if (should_use_scale_only(self)) {
        const float s = 0.80f + 0.20f * pf;
        graphene_point_t center = GRAPHENE_POINT_INIT(w * 0.5f, h * 0.5f);
        graphene_point_t neg_center = GRAPHENE_POINT_INIT(-w * 0.5f, -h * 0.5f);
        gtk_snapshot_translate(snapshot, &center);
        gtk_snapshot_scale(snapshot, s, s);
        gtk_snapshot_translate(snapshot, &neg_center);
    } else if (self->orientation == GTK_ORIENTATION_VERTICAL) {
        const float s = (self->closing ? 0.955f : 0.968f) + (self->closing ? 0.045f : 0.032f) * pf;
        const float dy = self->closing ? (1.0f - pf) * -2.0f : (1.0f - pf) * -5.0f;
        graphene_point_t center = GRAPHENE_POINT_INIT(w * 0.5f, h * 0.5f + dy);
        graphene_point_t neg_center = GRAPHENE_POINT_INIT(-w * 0.5f, -h * 0.5f);
        gtk_snapshot_translate(snapshot, &center);
        gtk_snapshot_scale(snapshot, s, s);
        gtk_snapshot_translate(snapshot, &neg_center);
    } else {
        const float s = (self->closing ? 0.95f : 0.96f) + (self->closing ? 0.05f : 0.04f) * pf;
        const float dx = self->closing ? 0.0f : (1.0f - pf) * -6.0f;
        graphene_point_t center = GRAPHENE_POINT_INIT(w * 0.5f + dx, h * 0.5f);
        graphene_point_t neg_center = GRAPHENE_POINT_INIT(-w * 0.5f, -h * 0.5f);
        gtk_snapshot_translate(snapshot, &center);
        gtk_snapshot_scale(snapshot, s, s);
        gtk_snapshot_translate(snapshot, &neg_center);
    }

    gtk_widget_snapshot_child(widget, self->child, snapshot);
    gtk_snapshot_restore(snapshot);
    gtk_snapshot_pop(snapshot);
    if (has_slide) {
        gtk_snapshot_restore(snapshot);
    }
}

static void
orion_tab_anim_box_set_property(GObject* object, guint prop_id, const GValue* value, GParamSpec* pspec)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(object);

    switch (prop_id) {
        case PROP_CHILD:
            orion_tab_anim_box_set_child(self, GTK_WIDGET(g_value_get_object(value)));
            break;
        case PROP_ORIENTATION:
            orion_tab_anim_box_set_orientation(self, static_cast<GtkOrientation>(g_value_get_enum(value)));
            break;
        case PROP_PAGE:
            orion_tab_anim_box_set_page(self, ADW_TAB_PAGE(g_value_get_object(value)));
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_tab_anim_box_get_property(GObject* object, guint prop_id, GValue* value, GParamSpec* pspec)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(object);

    switch (prop_id) {
        case PROP_CHILD:
            g_value_set_object(value, self->child);
            break;
        case PROP_ORIENTATION:
            g_value_set_enum(value, self->orientation);
            break;
        case PROP_PAGE:
            g_value_set_object(value, self->page);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void
orion_tab_anim_box_dispose(GObject* object)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(object);
    orion_tab_anim_box_stop_slide(self);
    orion_tab_anim_box_stop_animation(self);
    orion_tab_anim_box_unregister(self);
    g_clear_object(&self->page);
    g_clear_pointer(&self->child, gtk_widget_unparent);
    G_OBJECT_CLASS(orion_tab_anim_box_parent_class)->dispose(object);
}

static void
orion_tab_anim_box_finalize(GObject* object)
{
    OrionTabAnimBox* self = ORION_TAB_ANIM_BOX(object);
    std::destroy_at(&self->active_close);
    G_OBJECT_CLASS(orion_tab_anim_box_parent_class)->finalize(object);
}

static void
orion_tab_anim_box_init(OrionTabAnimBox* self)
{
    std::construct_at(&self->active_close);
    self->child = nullptr;
    self->orientation = GTK_ORIENTATION_VERTICAL;
    self->page = nullptr;
    self->bound_key = nullptr;
    self->animation = nullptr;
    self->progress = 1.0;
    self->closing = false;
    self->pending_open_anim = false;
    self->slide_anim = nullptr;
    self->slide_x = 0.0f;
    self->slide_y = 0.0f;
    self->slide_start_x = 0.0f;
    self->slide_start_y = 0.0f;

    gtk_widget_set_overflow(GTK_WIDGET(self), GTK_OVERFLOW_VISIBLE);
    gtk_widget_add_css_class(GTK_WIDGET(self), "orion-tab-anim-box");
}

static void
orion_tab_anim_box_class_init(OrionTabAnimBoxClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = orion_tab_anim_box_map;
    widget_class->unmap = orion_tab_anim_box_unmap;
    widget_class->measure = orion_tab_anim_box_measure;
    widget_class->size_allocate = orion_tab_anim_box_size_allocate;
    widget_class->snapshot = orion_tab_anim_box_snapshot;

    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->set_property = orion_tab_anim_box_set_property;
    object_class->get_property = orion_tab_anim_box_get_property;
    object_class->dispose = orion_tab_anim_box_dispose;
    object_class->finalize = orion_tab_anim_box_finalize;

    obj_properties[PROP_CHILD] = g_param_spec_object(
        "child",
        nullptr,
        nullptr,
        GTK_TYPE_WIDGET,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));

    obj_properties[PROP_ORIENTATION] = g_param_spec_enum(
        "orientation",
        nullptr,
        nullptr,
        GTK_TYPE_ORIENTATION,
        GTK_ORIENTATION_VERTICAL,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));

    obj_properties[PROP_PAGE] = g_param_spec_object(
        "page",
        nullptr,
        nullptr,
        ADW_TYPE_TAB_PAGE,
        static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));

    g_object_class_install_properties(object_class, N_PROPS, obj_properties);
}

GtkWidget*
orion_tab_anim_box_unwrap(GtkWidget* widget)
{
    if (widget && ORION_IS_TAB_ANIM_BOX(widget)) {
        GtkWidget* inner = orion_tab_anim_box_get_child(ORION_TAB_ANIM_BOX(widget));
        return inner ? inner : widget;
    }
    return widget;
}

GtkWidget*
orion_tab_anim_box_get_child(OrionTabAnimBox* self)
{
    g_return_val_if_fail(ORION_IS_TAB_ANIM_BOX(self), nullptr);
    return self->child;
}

void
orion_tab_anim_box_set_child(OrionTabAnimBox* self, GtkWidget* child)
{
    g_return_if_fail(ORION_IS_TAB_ANIM_BOX(self));
    if (self->child == child) return;

    g_clear_pointer(&self->child, gtk_widget_unparent);
    if (child) {
        self->child = child;
        gtk_widget_set_parent(child, GTK_WIDGET(self));
        orion_tab_anim_box_sync_dragging_class(self);
    }

    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_CHILD]);
}

GtkOrientation
orion_tab_anim_box_get_orientation(OrionTabAnimBox* self)
{
    g_return_val_if_fail(ORION_IS_TAB_ANIM_BOX(self), GTK_ORIENTATION_VERTICAL);
    return self->orientation;
}

void
orion_tab_anim_box_set_orientation(OrionTabAnimBox* self, GtkOrientation orientation)
{
    g_return_if_fail(ORION_IS_TAB_ANIM_BOX(self));
    if (self->orientation == orientation) return;

    self->orientation = orientation;
    gtk_widget_queue_resize(GTK_WIDGET(self));
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_ORIENTATION]);
}

AdwTabPage*
orion_tab_anim_box_get_page(OrionTabAnimBox* self)
{
    g_return_val_if_fail(ORION_IS_TAB_ANIM_BOX(self), nullptr);
    return self->page;
}

void
orion_tab_anim_box_set_page(OrionTabAnimBox* self, AdwTabPage* page)
{
    g_return_if_fail(ORION_IS_TAB_ANIM_BOX(self));
    if (self->page == page) return;

    // Cancel any stale animation from the previously bound/recycled item.
    orion_tab_anim_box_stop_slide(self);
    orion_tab_anim_box_stop_animation(self);
    orion_tab_anim_box_unregister(self);

    g_set_object(&self->page, page);
    self->closing = false;
    self->pending_open_anim = false;
    gtk_widget_set_can_target(GTK_WIDGET(self), TRUE);

    if (!page) {
        orion_tab_anim_box_sync_dragging_class(self);
        orion_tab_anim_box_set_progress(self, 1.0);
        g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_PAGE]);
        return;
    }

    GObject* key = tab_key_from_page(page);
    orion_tab_anim_box_register(self, key);
    orion_tab_anim_box_sync_dragging_class(self);

    if (is_key_closing(key)) {
        self->closing = true;
        gtk_widget_set_can_target(GTK_WIDGET(self), FALSE);
        orion_tab_anim_box_set_progress(self, 0.0);
    } else if (has_fresh_opening_flag(key)) {
        if (gtk_widget_get_mapped(GTK_WIDGET(self))) {
            consume_fresh_opening_flag(key);
            orion_tab_anim_box_start_open(self);
        } else {
            // Defer starting until map() so it doesn't flash at 100% before animating
            // and doesn't consume the flag from a hidden/unmapped tab view.
            self->pending_open_anim = true;
            orion_tab_anim_box_set_progress(self, 0.0);
        }
    } else {
        orion_tab_anim_box_set_progress(self, 1.0);
    }

    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_PAGE]);
}

void
orion_tab_anim_mark_opening_object(GObject* tab_object)
{
    if (!tab_object) return;
    const gint64 now_us = g_get_monotonic_time();
    g_object_set_data(tab_object, kOpeningTimestampKey, GSIZE_TO_POINTER(static_cast<gsize>(now_us)));
}

bool
orion_tab_anim_is_closing(AdwTabPage* page)
{
    return is_key_closing(tab_key_from_page(page));
}

void
orion_tab_anim_mark_closing(AdwTabPage* page)
{
    GObject* key = tab_key_from_page(page);
    if (!key) return;
    g_object_set_data(key, kOpeningTimestampKey, nullptr);
    g_object_set_data(key, kClosingFlagKey, GINT_TO_POINTER(1));
}

void
orion_tab_anim_animate_close(AdwTabPage* page, std::function<void()> on_done)
{
    GObject* key = tab_key_from_page(page);
    if (!key) {
        if (on_done) on_done();
        return;
    }

    orion_tab_anim_mark_closing(page);

    auto& reg = tab_anim_registry();
    auto it = reg.find(key);
    if (it == reg.end() || it->second.empty()) {
        if (on_done) on_done();
        return;
    }

    // Collect drawable bound boxes that actually support animation.
    std::vector<OrionTabAnimBox*> targets;
    targets.reserve(it->second.size());
    for (OrionTabAnimBox* box : it->second) {
        if (box && gtk_widget_is_drawable(GTK_WIDGET(box)) && adw_get_enable_animations(GTK_WIDGET(box))) {
            targets.push_back(box);
        } else if (box) {
            box->closing = true;
            gtk_widget_set_can_target(GTK_WIDGET(box), FALSE);
        }
    }

    if (targets.empty()) {
        if (on_done) on_done();
        return;
    }

    auto completion = std::make_shared<CloseCompletion>();
    completion->callback = std::move(on_done);
    completion->pending = static_cast<int>(targets.size());

    for (OrionTabAnimBox* box : targets) {
        orion_tab_anim_box_start_close(box, completion);
    }
}

void
orion_tab_anim_snapshot_positions(GtkWidget* root)
{
    auto& snaps = flip_snapshots();
    const gint64 now_us = g_get_monotonic_time();

    // Prune expired snapshots.
    for (auto it = snaps.begin(); it != snaps.end(); ) {
        auto& vec = it->second;
        vec.erase(
            std::remove_if(vec.begin(), vec.end(), [now_us](const FlipSnapshot& s) {
                const gint64 age = now_us - s.timestamp_us;
                return age < 0 || age > kFlipSnapshotExpiryUs;
            }),
            vec.end());
        if (vec.empty()) {
            it = snaps.erase(it);
        } else {
            ++it;
        }
    }

    for (const auto& [key, boxes] : tab_anim_registry()) {
        if (!key) continue;
        for (OrionTabAnimBox* box : boxes) {
            if (!box || box->closing || !gtk_widget_is_drawable(GTK_WIDGET(box))) continue;
            GtkRoot* box_root = gtk_widget_get_root(GTK_WIDGET(box));
            if (!box_root) continue;
            if (root && GTK_WIDGET(box_root) != root) continue;
            if (!adw_get_enable_animations(GTK_WIDGET(box))) continue;

            GtkWidget* container = flip_container_for_box(box);
            if (!container) continue;

            graphene_point_t zero = GRAPHENE_POINT_INIT(0.0f, 0.0f);
            graphene_point_t pt = GRAPHENE_POINT_INIT(0.0f, 0.0f);
            if (!gtk_widget_compute_point(GTK_WIDGET(box), container, &zero, &pt)) continue;

            auto& vec = snaps[key];
            bool updated = false;
            for (auto& existing : vec) {
                if (existing.container == container) {
                    existing.x = pt.x + box->slide_x;
                    existing.y = pt.y + box->slide_y;
                    existing.timestamp_us = now_us;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                vec.push_back(FlipSnapshot{
                    .container = container,
                    .x = pt.x + box->slide_x,
                    .y = pt.y + box->slide_y,
                    .timestamp_us = now_us,
                });
            }
            gtk_widget_queue_draw(GTK_WIDGET(box));
        }
    }
}

void
orion_tab_anim_set_dragged_page(AdwTabPage* page)
{
    GObject* new_key = tab_key_from_page(page);
    if (g_dragged_tab_key == new_key) return;

    GObject* old_key = g_dragged_tab_key;
    g_dragged_tab_key = new_key;

    auto& reg = tab_anim_registry();
    if (old_key) {
        auto it = reg.find(old_key);
        if (it != reg.end()) {
            for (OrionTabAnimBox* box : it->second) {
                if (box) orion_tab_anim_box_sync_dragging_class(box);
            }
        }
    }
    if (new_key) {
        auto it = reg.find(new_key);
        if (it != reg.end()) {
            for (OrionTabAnimBox* box : it->second) {
                if (box) orion_tab_anim_box_sync_dragging_class(box);
            }
        }
    }
}
