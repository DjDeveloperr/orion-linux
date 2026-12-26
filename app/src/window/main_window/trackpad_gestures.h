#pragma once

#include <gtk/gtk.h>
#include <adwaita.h>
#include <cstdint>
#include <memory>

typedef struct _MainWindow MainWindow;
typedef struct _OrionLiquidGlassView OrionLiquidGlassView;

namespace orion::gtk {

struct TrackpadGestureWidgets {
    MainWindow* window = nullptr;
    OrionLiquidGlassView* liquid_glass_view = nullptr;
    AdwTabOverview* tab_overview = nullptr;
    GtkWidget* tab_switcher = nullptr;
    GtkOverlay* page_content_overlay = nullptr;
    GtkWidget* page_tabview_box = nullptr;
    GtkWidget* swipe_back_pill = nullptr;
    GtkWidget* swipe_forward_pill = nullptr;
    GtkWidget* pull_refresh_pill = nullptr;
    GtkRevealer* zoom_hud_revealer = nullptr;
    GtkLabel* zoom_hud_label = nullptr;
};

// Manages native macOS-style trackpad gestures for a MainWindow:
// 1. Two-finger horizontal swipe back / forward with horizontal-scroll-edge probing
//    and a monochrome Safari/Arc-style edge swipe indicator pill.
// 2. Two-finger pinch-to-zoom (harmonized with WebKitGTK 6.0's native visual
//    magnification, with safe fallback and auto-fading monochrome zoom HUD).
// 3. Tasteful, strictly non-conflicting pinch-in at 1.0x to open Tab Overview
//    and pinch-out inside Tab Overview to close it.
class TrackpadGestures {
public:
    explicit TrackpadGestures(const TrackpadGestureWidgets& widgets);
    ~TrackpadGestures();

    TrackpadGestures(const TrackpadGestures&) = delete;
    TrackpadGestures& operator=(const TrackpadGestures&) = delete;

    // Must be called when the active tab or displayed webview changes.
    void sync_active_webview();

    // Cancels any active swipe tracking / indicator animation (e.g. on tab switch).
    void cancel_active_swipe();

    // Shows the auto-fading monochrome zoom HUD badge (e.g. "125%").
    void show_zoom_hud(int64_t zoom_percent);

    // Positions the edge swipe pills inside page_content_overlay.
    gboolean get_overlay_child_position(GtkOverlay* overlay, GtkWidget* widget, GdkRectangle* allocation);

    // Cleanly disconnects controllers, timers, weak refs, and cancellables before widget teardown.
    void dispose();

private:
    enum class SwipeState {
        Idle,
        Probing,
        LockedScroll,
        SwipingBack,
        SwipingForward,
    };

    enum class PillAnimMode {
        None,
        SpringBack,
        FadeOut,
    };

    struct ProbeContext {
        std::weak_ptr<bool> alive;
        TrackpadGestures* self = nullptr;
        uint64_t generation = 0;
    };

    // Event callbacks
    static void on_motion(GtkEventControllerMotion* ctrl, gdouble x, gdouble y, gpointer user_data);
    static void on_overview_motion(GtkEventControllerMotion* ctrl, gdouble x, gdouble y, gpointer user_data);
    static void on_scroll_begin(GtkEventControllerScroll* ctrl, gpointer user_data);
    static gboolean on_scroll(GtkEventControllerScroll* ctrl, gdouble dx, gdouble dy, gpointer user_data);
    static void on_scroll_end(GtkEventControllerScroll* ctrl, gpointer user_data);
    static void on_scroll_decelerate(GtkEventControllerScroll* ctrl, gdouble vel_x, gdouble vel_y, gpointer user_data);
    static gboolean on_pinch_event(GtkEventControllerLegacy* ctrl, GdkEvent* event, gpointer user_data);

    static gboolean on_pill_anim_tick(GtkWidget* widget, GdkFrameClock* frame_clock, gpointer user_data);
    static gboolean on_pinch_reset_tick(GtkWidget* widget, GdkFrameClock* frame_clock, gpointer user_data);
    static gboolean on_rubber_spring_tick(GtkWidget* widget, GdkFrameClock* frame_clock, gpointer user_data);
    static gboolean on_swipe_inactivity_timeout(gpointer user_data);
    static gboolean on_zoom_hud_hide_timeout(gpointer user_data);
    static gboolean on_bar_color_retry_timeout(gpointer user_data);

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    static void on_scroll_edge_probe_finished(GObject* source_object, GAsyncResult* res, gpointer user_data);
    static void on_bar_color_probe_finished(GObject* source_object, GAsyncResult* res, gpointer user_data);
    static void on_webview_magnification_notify(GObject* obj, GParamSpec* pspec, gpointer user_data);
    static void on_webview_load_changed(GObject* obj, int load_event, gpointer user_data);
    static void on_webview_uri_notify(GObject* obj, GParamSpec* pspec, gpointer user_data);
#endif

    // Internal helpers
    bool can_handle_page_gesture() const;
    bool is_touchpad_scroll_event(GtkEventController* ctrl) const;
    void begin_scroll_gesture(double widget_x, double widget_y, bool has_pos);
    bool try_enter_horizontal_swipe();
    void finish_scroll_gesture();
    void update_swipe_visuals();
    void start_pill_animation(PillAnimMode mode, bool is_back);
    void stop_pill_animation();
    void hide_swipe_pills();
    void arm_inactivity_timer();
    void clear_inactivity_timer();
    void disconnect_observed_webview();
    void start_scroll_edge_probe(double widget_x, double widget_y, bool reset_ready = true);
    void probe_page_top_bar_color(bool schedule_followup = false);
    void clear_bar_color_retry_timer();

    // iOS/macOS vertical rubberband overscroll bounce helpers
    double viewport_height() const;
    bool handle_vertical_rubberband(double dx, double dy);
    void apply_overscroll_offsets();
    void apply_rubber_offset(double offset_y);
    void update_pull_refresh_visuals();
    void hide_pull_refresh_pill();
    void start_rubber_spring(double initial_velocity_y);
    void stop_rubber_spring();
    void reset_rubberband_immediately();

    gboolean handle_pinch_begin();
    gboolean handle_pinch_update(double scale);
    gboolean handle_pinch_end();
    AdwTabPage* pick_overview_page_at_cursor() const;
    void select_overview_pinch_target_and_close();
    void start_pinch_reset_animation();
    void stop_pinch_reset_animation();

    TrackpadGestureWidgets m_widgets;
    std::shared_ptr<bool> m_alive;
    bool m_disposed = false;

    // Last known pointer position in page_tabview_box & tab_overview coordinates
    double m_cursor_x = 0.0;
    double m_cursor_y = 0.0;
    bool m_has_cursor_pos = false;
    double m_overview_cursor_x = 0.0;
    double m_overview_cursor_y = 0.0;
    bool m_has_overview_cursor_pos = false;

    // Horizontal swipe state
    SwipeState m_swipe_state = SwipeState::Idle;
    double m_accum_dx = 0.0;
    double m_accum_dy = 0.0;
    double m_swipe_raw_distance = 0.0;
    double m_last_swipe_vel_x = 0.0;
    gint64 m_gesture_start_us = 0;
    gint64 m_last_swipe_event_us = 0;

    // Async JS scroll-edge probe state
    uint64_t m_probe_generation = 0;
    bool m_probe_ready = false;
    bool m_probe_in_flight = false;
    bool m_probe_can_scroll_left = false;
    bool m_probe_can_scroll_right = false;
    bool m_probe_overscroll_blocked = false;
    bool m_probe_can_scroll_up = true;
    bool m_probe_can_scroll_down = true;
    bool m_probe_overscroll_y_blocked = false;
    gint64 m_last_probe_us = 0;
    GCancellable* m_probe_cancellable = nullptr;

    // Vertical rubberband overscroll bounce & pull-to-refresh state
    bool m_rubber_active = false;
    int m_rubber_edge_sign = 0; // +1 = top edge (content pulled down), -1 = bottom edge (content pulled up)
    bool m_pull_refresh_active = false;
    bool m_pull_refresh_armed = false;
    bool m_refresh_spin_out = false;
    double m_refresh_angle_deg = 0.0;
    double m_refresh_spin_vel_deg = 0.0;
    GtkWidget* m_pull_refresh_icon = nullptr;
    double m_rubber_raw_y = 0.0;
    double m_rubber_y = 0.0;
    double m_rubber_vel_y = 0.0;
    double m_last_scroll_vel_y = 0.0;
    gint64 m_last_scroll_event_us = 0;
    gint64 m_rubber_spring_last_us = 0;
    guint m_rubber_tick_id = 0;

    // Swipe pill visual & animation state
    bool m_pill_is_back = true;
    int m_pending_nav_dir = 0; // -1 = back, +1 = forward (executed cleanly after release slide finishes)
    double m_pill_travel = 0.0;
    double m_pill_opacity = 0.0;
    double m_pill_scale = 1.0;
    double m_swipe_page_offset_x = 0.0;
    PillAnimMode m_pill_anim_mode = PillAnimMode::None;
    gint64 m_pill_anim_start_us = 0;
    double m_pill_anim_start_travel = 0.0;
    double m_pill_anim_start_opacity = 0.0;
    double m_pill_anim_start_scale = 1.0;
    double m_pill_anim_start_page_x = 0.0;
    guint m_pill_tick_id = 0;
    guint m_swipe_inactivity_timer_id = 0;

    // Pinch-to-zoom & Tab Overview gesture state
    bool m_pinch_active = false;
    bool m_pinch_started_in_overview = false;
    bool m_pinch_native_mag_seen = false;
    bool m_pinch_fallback_active = false;
    bool m_pinch_overview_tracking = false;
    bool m_pinch_overview_triggered = false;
    bool m_applying_fallback_mag = false;
    int m_pinch_event_count = 0;
    double m_pinch_start_mag = 1.0;
    double m_pinch_max_scale = 1.0;
    double m_pinch_visual_scale = 1.0;
    guint m_pinch_anim_tick_id = 0;
    gint64 m_pinch_anim_start_us = 0;
    double m_pinch_anim_start_scale = 1.0;
    GWeakRef m_pinch_target_page_ref;

    // Zoom HUD timer
    guint m_zoom_hud_timer_id = 0;

    // Observed WebKitWebView for notify::magnification, load-changed, and notify::uri
    GWeakRef m_observed_webview_ref;
    gulong m_observed_mag_handler_id = 0;
    gulong m_observed_load_changed_id = 0;
    gulong m_observed_uri_notify_id = 0;
    uint64_t m_bar_color_generation = 0;
    GCancellable* m_bar_color_cancellable = nullptr;
    guint m_bar_color_retry_timer_id = 0;
};

} // namespace orion::gtk
