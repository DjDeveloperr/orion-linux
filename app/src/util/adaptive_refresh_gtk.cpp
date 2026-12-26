#include "util/adaptive_refresh_gtk.h"

#include "util/adaptive_refresh.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>

#if defined(DEW_HAS_WAYLAND_CONTENT_TYPE) && DEW_HAS_WAYLAND_CONTENT_TYPE
#include <gdk/wayland/gdkwayland.h>
#include <wayland-client.h>
#include "content-type-v1-client-protocol.h"
#endif

namespace dew::adaptive_refresh {

namespace {

#if defined(DEW_HAS_WAYLAND_CONTENT_TYPE) && DEW_HAS_WAYLAND_CONTENT_TYPE

constexpr const char* kDisplayContentTypeKey = "dew-adaptive-refresh-wp-content-type";

struct WaylandContentTypeDisplay {
    bool probed = false;
    struct wp_content_type_manager_v1* manager = nullptr;
};

struct RegistryBindContext {
    struct wp_content_type_manager_v1* manager = nullptr;
};

void
on_registry_global(
    void* data,
    struct wl_registry* registry,
    uint32_t name,
    const char* interface,
    uint32_t version) noexcept
{
    auto* ctx = static_cast<RegistryBindContext*>(data);
    if (!ctx || ctx->manager || !interface) {
        return;
    }
    if (std::strcmp(interface, wp_content_type_manager_v1_interface.name) == 0) {
        const uint32_t bind_ver = (version >= 1) ? 1U : version;
        ctx->manager = static_cast<struct wp_content_type_manager_v1*>(
            wl_registry_bind(registry, name, &wp_content_type_manager_v1_interface, bind_ver));
    }
}

void
on_registry_global_remove(void* /*data*/, struct wl_registry* /*registry*/, uint32_t /*name*/) noexcept
{
}

const struct wl_registry_listener kRegistryListener = {
    on_registry_global,
    on_registry_global_remove,
};

void
destroy_wayland_content_type_display(gpointer data) noexcept
{
    auto* holder = static_cast<WaylandContentTypeDisplay*>(data);
    if (!holder) {
        return;
    }
    if (holder->manager) {
        wp_content_type_manager_v1_destroy(holder->manager);
        holder->manager = nullptr;
    }
    delete holder;
}

struct wp_content_type_manager_v1*
get_or_bind_content_type_manager(GdkDisplay* display) noexcept
{
    if (!display || !GDK_IS_WAYLAND_DISPLAY(display)) {
        return nullptr;
    }

    auto* holder = static_cast<WaylandContentTypeDisplay*>(
        g_object_get_data(G_OBJECT(display), kDisplayContentTypeKey));
    if (!holder) {
        holder = new WaylandContentTypeDisplay{};
        g_object_set_data_full(
            G_OBJECT(display),
            kDisplayContentTypeKey,
            holder,
            destroy_wayland_content_type_display);
    }

    if (holder->probed) {
        return holder->manager;
    }
    holder->probed = true;

    // Zero-roundtrip check before touching wl_registry.
    if (!gdk_wayland_display_query_registry(display, wp_content_type_manager_v1_interface.name)) {
        return nullptr;
    }

    struct wl_display* wl_display = gdk_wayland_display_get_wl_display(display);
    if (!wl_display) {
        return nullptr;
    }

    // Bind via a dedicated wl_event_queue so we never dispatch GDK's default
    // Wayland queue re-entrantly inside a GTK realize callback.
    struct wl_event_queue* queue = wl_display_create_queue(wl_display);
    if (!queue) {
        return nullptr;
    }

    auto* display_wrapper = static_cast<struct wl_display*>(wl_proxy_create_wrapper(wl_display));
    if (!display_wrapper) {
        wl_event_queue_destroy(queue);
        return nullptr;
    }
    wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(display_wrapper), queue);

    RegistryBindContext ctx{};
    struct wl_registry* registry = wl_display_get_registry(display_wrapper);
    if (registry) {
        wl_registry_add_listener(registry, &kRegistryListener, &ctx);
        wl_display_roundtrip_queue(wl_display, queue);
        wl_registry_destroy(registry);
    }

    if (ctx.manager) {
        // wp_content_type_manager_v1 has no server events; return it to default queue
        // before destroying the temporary queue.
        wl_proxy_set_queue(reinterpret_cast<struct wl_proxy*>(ctx.manager), nullptr);
        holder->manager = ctx.manager;
    }

    wl_proxy_wrapper_destroy(display_wrapper);
    wl_event_queue_destroy(queue);
    return holder->manager;
}

#endif // DEW_HAS_WAYLAND_CONTENT_TYPE

struct WindowState {
    GtkWindow* window = nullptr;
    GtkEventController* legacy_controller = nullptr;

    gulong legacy_event_sig = 0;
    gulong is_active_sig = 0;
    gulong fullscreen_sig = 0;
    gulong maximized_sig = 0;
    gulong width_sig = 0;
    gulong height_sig = 0;
    gulong realize_sig = 0;
    gulong unrealize_sig = 0;
    gulong tab_view_sig = 0;

    GWeakRef tab_view_ref{};
    gulong tab_view_audio_sig = 0;

    GWeakRef low_power_action_ref{};
    gulong low_power_sig = 0;

    WindowState() noexcept
    {
        g_weak_ref_init(&tab_view_ref, nullptr);
        g_weak_ref_init(&low_power_action_ref, nullptr);
    }

    ~WindowState() noexcept
    {
        g_weak_ref_clear(&tab_view_ref);
        g_weak_ref_clear(&low_power_action_ref);
    }

    WindowState(const WindowState&) = delete;
    WindowState& operator=(const WindowState&) = delete;

    bool is_active = false;
    bool audio_playing = false;
    bool manual_media_hint = false;
    bool low_power_mode = false;

#if defined(DEW_HAS_WAYLAND_CONTENT_TYPE) && DEW_HAS_WAYLAND_CONTENT_TYPE
    struct wl_surface* bound_wl_surface = nullptr;
    struct wp_content_type_v1* content_type = nullptr;
    uint32_t last_content_type = WP_CONTENT_TYPE_V1_TYPE_NONE;
#endif
};

struct AppTracker {
    GtkApplication* app = nullptr;
    gulong window_added_sig = 0;
    gulong window_removed_sig = 0;
    std::unordered_map<GtkWindow*, std::unique_ptr<WindowState>> windows;
};

AppTracker&
tracker() noexcept
{
    static AppTracker instance{};
    return instance;
}

void
clear_window_content_type(WindowState* ws) noexcept
{
#if defined(DEW_HAS_WAYLAND_CONTENT_TYPE) && DEW_HAS_WAYLAND_CONTENT_TYPE
    if (ws->content_type) {
        wp_content_type_v1_destroy(ws->content_type);
        ws->content_type = nullptr;
    }
    ws->bound_wl_surface = nullptr;
    ws->last_content_type = WP_CONTENT_TYPE_V1_TYPE_NONE;
#else
    (void)ws;
#endif
}

void
sync_window_content_type(WindowState* ws) noexcept
{
#if defined(DEW_HAS_WAYLAND_CONTENT_TYPE) && DEW_HAS_WAYLAND_CONTENT_TYPE
    if (!ws || !ws->window || !gtk_widget_get_realized(GTK_WIDGET(ws->window))) {
        return;
    }

    GdkSurface* surface = gtk_native_get_surface(GTK_NATIVE(ws->window));
    if (!surface || !GDK_IS_WAYLAND_SURFACE(surface)) {
        clear_window_content_type(ws);
        return;
    }

    struct wl_surface* wl_surf = gdk_wayland_surface_get_wl_surface(surface);
    if (!wl_surf) {
        clear_window_content_type(ws);
        return;
    }

    if (ws->bound_wl_surface != wl_surf) {
        clear_window_content_type(ws);
        GdkDisplay* display = gtk_widget_get_display(GTK_WIDGET(ws->window));
        struct wp_content_type_manager_v1* manager = get_or_bind_content_type_manager(display);
        if (!manager) {
            return;
        }
        ws->content_type = wp_content_type_manager_v1_get_surface_content_type(manager, wl_surf);
        ws->bound_wl_surface = wl_surf;
        ws->last_content_type = WP_CONTENT_TYPE_V1_TYPE_NONE;
    }

    if (!ws->content_type) {
        return;
    }

    const bool video_active = ws->audio_playing || ws->manual_media_hint;
    const uint32_t desired = video_active ? WP_CONTENT_TYPE_V1_TYPE_VIDEO : WP_CONTENT_TYPE_V1_TYPE_NONE;
    if (desired != ws->last_content_type) {
        wp_content_type_v1_set_content_type(ws->content_type, desired);
        ws->last_content_type = desired;
        gdk_wayland_surface_force_next_commit(surface);
    }
#else
    (void)ws;
#endif
}

void
recompute_global_state() noexcept
{
    auto& tr = tracker();
    bool any_active = false;
    bool any_media = false;
    bool any_low_power = false;

    for (const auto& [win, ws] : tr.windows) {
        (void)win;
        if (ws->is_active) {
            any_active = true;
        }
        if (ws->audio_playing || ws->manual_media_hint) {
            any_media = true;
        }
        if (ws->low_power_mode) {
            any_low_power = true;
        }
    }

    // If no windows exist yet (cold startup), keep active=true until windows attach.
    set_window_active(tr.windows.empty() ? true : any_active);
    set_media_playing(any_media);
    set_low_power_mode(any_low_power);
}

void
disconnect_tab_view(WindowState* ws) noexcept
{
    if (!ws) {
        return;
    }
    if (auto* tv = static_cast<GObject*>(g_weak_ref_get(&ws->tab_view_ref))) {
        if (ws->tab_view_audio_sig != 0) {
            g_signal_handler_disconnect(tv, ws->tab_view_audio_sig);
        }
        g_object_unref(tv);
    }
    ws->tab_view_audio_sig = 0;
    g_weak_ref_set(&ws->tab_view_ref, nullptr);
    ws->audio_playing = false;
}

void
on_tab_view_audio_notify(GObject* tab_view, GParamSpec* /*pspec*/, gpointer user_data) noexcept
{
    auto* ws = static_cast<WindowState*>(user_data);
    if (!ws) {
        return;
    }
    auto* current_tv = static_cast<GObject*>(g_weak_ref_get(&ws->tab_view_ref));
    const bool matches = (current_tv == tab_view);
    if (current_tv) {
        g_object_unref(current_tv);
    }
    if (!matches) {
        return;
    }
    gboolean playing = FALSE;
    g_object_get(tab_view, "any-tab-playing-audio", &playing, nullptr);
    ws->audio_playing = (playing != FALSE);
    sync_window_content_type(ws);
    recompute_global_state();
}

void
sync_window_tab_view(WindowState* ws) noexcept
{
    if (!ws || !ws->window) {
        return;
    }
    GObjectClass* klass = G_OBJECT_GET_CLASS(ws->window);
    if (!klass || !g_object_class_find_property(klass, "tab-view")) {
        return;
    }

    GObject* new_tab_view = nullptr;
    g_object_get(ws->window, "tab-view", &new_tab_view, nullptr);
    auto* current_tv = static_cast<GObject*>(g_weak_ref_get(&ws->tab_view_ref));
    const bool same = (new_tab_view == current_tv);
    if (current_tv) {
        g_object_unref(current_tv);
    }
    if (same) {
        if (new_tab_view) {
            g_object_unref(new_tab_view);
        }
        return;
    }

    disconnect_tab_view(ws);

    if (new_tab_view) {
        GObjectClass* tv_klass = G_OBJECT_GET_CLASS(new_tab_view);
        if (tv_klass && g_object_class_find_property(tv_klass, "any-tab-playing-audio")) {
            g_weak_ref_set(&ws->tab_view_ref, new_tab_view);
            ws->tab_view_audio_sig = g_signal_connect(
                new_tab_view,
                "notify::any-tab-playing-audio",
                G_CALLBACK(on_tab_view_audio_notify),
                ws);
            gboolean playing = FALSE;
            g_object_get(new_tab_view, "any-tab-playing-audio", &playing, nullptr);
            ws->audio_playing = (playing != FALSE);
        }
        g_object_unref(new_tab_view);
    }

    sync_window_content_type(ws);
    recompute_global_state();
}

void
on_window_tab_view_notify(GObject* /*window*/, GParamSpec* /*pspec*/, gpointer user_data) noexcept
{
    sync_window_tab_view(static_cast<WindowState*>(user_data));
}

void
sync_low_power_action_state(WindowState* ws) noexcept
{
    if (!ws) {
        return;
    }
    auto* lpm = static_cast<GAction*>(g_weak_ref_get(&ws->low_power_action_ref));
    if (!lpm) {
        return;
    }
    GVariant* state = g_action_get_state(lpm);
    g_object_unref(lpm);
    if (state) {
        if (g_variant_is_of_type(state, G_VARIANT_TYPE_BOOLEAN)) {
            ws->low_power_mode = (g_variant_get_boolean(state) != FALSE);
        }
        g_variant_unref(state);
    }
    recompute_global_state();
}

void
on_low_power_action_state_notify(GObject* /*action*/, GParamSpec* /*pspec*/, gpointer user_data) noexcept
{
    sync_low_power_action_state(static_cast<WindowState*>(user_data));
}

gboolean
on_window_legacy_event(GtkEventControllerLegacy* /*controller*/, GdkEvent* event, gpointer /*user_data*/) noexcept
{
    if (!event) {
        return FALSE;
    }

    const GdkEventType type = gdk_event_get_event_type(event);
    switch (type) {
        case GDK_MOTION_NOTIFY:
        case GDK_BUTTON_PRESS:
        case GDK_BUTTON_RELEASE:
        case GDK_KEY_PRESS:
        case GDK_KEY_RELEASE:
        case GDK_SCROLL:
        case GDK_TOUCH_BEGIN:
        case GDK_TOUCH_UPDATE:
        case GDK_TOUCH_END:
        case GDK_PROXIMITY_IN:
        case GDK_DRAG_MOTION:
        case GDK_PAD_BUTTON_PRESS:
        case GDK_PAD_RING:
        case GDK_PAD_STRIP:
            notify_input();
            break;

        case GDK_TOUCHPAD_SWIPE:
        case GDK_TOUCHPAD_PINCH:
        case GDK_TOUCHPAD_HOLD: {
            const GdkTouchpadGesturePhase phase = gdk_touchpad_event_get_gesture_phase(event);
            if (phase == GDK_TOUCHPAD_GESTURE_PHASE_BEGIN || phase == GDK_TOUCHPAD_GESTURE_PHASE_UPDATE) {
                set_gesture_active(true);
            } else if (phase == GDK_TOUCHPAD_GESTURE_PHASE_END || phase == GDK_TOUCHPAD_GESTURE_PHASE_CANCEL) {
                set_gesture_active(false);
                notify_input();
            }
            break;
        }

        default:
            break;
    }

    return FALSE;
}

void
on_window_is_active_notify(GObject* /*window*/, GParamSpec* /*pspec*/, gpointer user_data) noexcept
{
    auto* ws = static_cast<WindowState*>(user_data);
    if (!ws || !ws->window) {
        return;
    }
    ws->is_active = (gtk_window_is_active(ws->window) != FALSE);
    if (ws->is_active) {
        notify_input();
    }
    recompute_global_state();
}

void
on_window_layout_change_notify(GObject* /*window*/, GParamSpec* /*pspec*/, gpointer /*user_data*/) noexcept
{
    notify_input();
}

void
on_window_realize(GtkWidget* /*widget*/, gpointer user_data) noexcept
{
    auto* ws = static_cast<WindowState*>(user_data);
    sync_window_content_type(ws);
    notify_input();
}

void
on_window_unrealize(GtkWidget* /*widget*/, gpointer user_data) noexcept
{
    clear_window_content_type(static_cast<WindowState*>(user_data));
}

void
teardown_window_state(WindowState* ws, bool remove_controller) noexcept
{
    if (!ws) {
        return;
    }

    clear_window_content_type(ws);
    disconnect_tab_view(ws);

    if (auto* lpm = static_cast<GAction*>(g_weak_ref_get(&ws->low_power_action_ref))) {
        if (ws->low_power_sig != 0) {
            g_signal_handler_disconnect(lpm, ws->low_power_sig);
        }
        g_object_unref(lpm);
    }
    ws->low_power_sig = 0;
    g_weak_ref_set(&ws->low_power_action_ref, nullptr);

    if (ws->window) {
        auto disconnect = [win = ws->window](gulong& sig) {
            if (sig != 0) {
                g_signal_handler_disconnect(win, sig);
                sig = 0;
            }
        };
        disconnect(ws->is_active_sig);
        disconnect(ws->fullscreen_sig);
        disconnect(ws->maximized_sig);
        disconnect(ws->width_sig);
        disconnect(ws->height_sig);
        disconnect(ws->realize_sig);
        disconnect(ws->unrealize_sig);
        disconnect(ws->tab_view_sig);

        if (ws->legacy_controller) {
            if (ws->legacy_event_sig != 0) {
                g_signal_handler_disconnect(ws->legacy_controller, ws->legacy_event_sig);
                ws->legacy_event_sig = 0;
            }
            if (remove_controller) {
                gtk_widget_remove_controller(GTK_WIDGET(ws->window), ws->legacy_controller);
            }
            ws->legacy_controller = nullptr;
        }
    }
}

void
track_window(GtkWindow* window) noexcept
{
    if (!window) {
        return;
    }
    auto& tr = tracker();
    if (tr.windows.find(window) != tr.windows.end()) {
        return;
    }

    auto ws = std::make_unique<WindowState>();
    ws->window = window;
    ws->is_active = (gtk_window_is_active(window) != FALSE);

    // Single capture-phase controller intercepts all pointer/scroll/touchpad/keyboard
    // input before any child widget or WebKitWebView consumes it.
    ws->legacy_controller = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(ws->legacy_controller, GTK_PHASE_CAPTURE);
    ws->legacy_event_sig = g_signal_connect(
        ws->legacy_controller,
        "event",
        G_CALLBACK(on_window_legacy_event),
        ws.get());
    gtk_widget_add_controller(GTK_WIDGET(window), ws->legacy_controller);

    ws->is_active_sig = g_signal_connect(
        window, "notify::is-active", G_CALLBACK(on_window_is_active_notify), ws.get());
    ws->fullscreen_sig = g_signal_connect(
        window, "notify::fullscreened", G_CALLBACK(on_window_layout_change_notify), ws.get());
    ws->maximized_sig = g_signal_connect(
        window, "notify::maximized", G_CALLBACK(on_window_layout_change_notify), ws.get());
    ws->width_sig = g_signal_connect(
        window, "notify::default-width", G_CALLBACK(on_window_layout_change_notify), ws.get());
    ws->height_sig = g_signal_connect(
        window, "notify::default-height", G_CALLBACK(on_window_layout_change_notify), ws.get());
    ws->realize_sig = g_signal_connect(
        window, "realize", G_CALLBACK(on_window_realize), ws.get());
    ws->unrealize_sig = g_signal_connect(
        window, "unrealize", G_CALLBACK(on_window_unrealize), ws.get());

    if (GObjectClass* klass = G_OBJECT_GET_CLASS(window)) {
        if (g_object_class_find_property(klass, "tab-view")) {
            ws->tab_view_sig = g_signal_connect(
                window, "notify::tab-view", G_CALLBACK(on_window_tab_view_notify), ws.get());
        }
    }

    if (G_IS_ACTION_MAP(window)) {
        if (GAction* lpm = g_action_map_lookup_action(G_ACTION_MAP(window), "low-power-mode")) {
            g_weak_ref_set(&ws->low_power_action_ref, lpm);
            ws->low_power_sig = g_signal_connect(
                lpm, "notify::state", G_CALLBACK(on_low_power_action_state_notify), ws.get());
        }
    }

    WindowState* raw = ws.get();
    tr.windows.emplace(window, std::move(ws));

    sync_window_tab_view(raw);
    sync_low_power_action_state(raw);
    if (gtk_widget_get_realized(GTK_WIDGET(window))) {
        sync_window_content_type(raw);
    }
    notify_input();
    recompute_global_state();
}

void
untrack_window(GtkWindow* window) noexcept
{
    auto& tr = tracker();
    auto it = tr.windows.find(window);
    if (it == tr.windows.end()) {
        return;
    }
    teardown_window_state(it->second.get(), true);
    tr.windows.erase(it);
    recompute_global_state();
}

void
on_app_window_added(GtkApplication* /*app*/, GtkWindow* window, gpointer /*user_data*/) noexcept
{
    track_window(window);
}

void
on_app_window_removed(GtkApplication* /*app*/, GtkWindow* window, gpointer /*user_data*/) noexcept
{
    untrack_window(window);
}

} // namespace

void
attach_to_application(GtkApplication* app) noexcept
{
    if (!app) {
        return;
    }
    auto& tr = tracker();
    if (tr.app == app) {
        return;
    }
    if (tr.app) {
        detach_from_application(tr.app);
    }

    // Ensure the global controller is initialized on startup.
    (void)global_controller();

    tr.app = app;
    tr.window_added_sig = g_signal_connect(
        app, "window-added", G_CALLBACK(on_app_window_added), nullptr);
    tr.window_removed_sig = g_signal_connect(
        app, "window-removed", G_CALLBACK(on_app_window_removed), nullptr);

    for (GList* l = gtk_application_get_windows(app); l != nullptr; l = l->next) {
        if (GTK_IS_WINDOW(l->data)) {
            track_window(GTK_WINDOW(l->data));
        }
    }
}

void
detach_from_application(GtkApplication* app) noexcept
{
    auto& tr = tracker();
    if (!tr.app || (app && tr.app != app)) {
        return;
    }

    if (tr.window_added_sig != 0) {
        g_signal_handler_disconnect(tr.app, tr.window_added_sig);
        tr.window_added_sig = 0;
    }
    if (tr.window_removed_sig != 0) {
        g_signal_handler_disconnect(tr.app, tr.window_removed_sig);
        tr.window_removed_sig = 0;
    }

    for (auto& [win, ws] : tr.windows) {
        (void)win;
        teardown_window_state(ws.get(), true);
    }
    tr.windows.clear();
    tr.app = nullptr;

    set_gesture_active(false);
    set_media_playing(false);
    set_low_power_mode(false);
    set_window_active(true);
}

void
set_window_media_hint(GtkWindow* window, bool playing) noexcept
{
    auto& tr = tracker();
    auto it = tr.windows.find(window);
    if (it == tr.windows.end()) {
        set_media_playing(playing);
        return;
    }
    if (it->second->manual_media_hint != playing) {
        it->second->manual_media_hint = playing;
        sync_window_content_type(it->second.get());
        recompute_global_state();
    }
}

} // namespace dew::adaptive_refresh
