#pragma once

#include <gtk/gtk.h>

namespace dew::adaptive_refresh {

// Attaches global input, focus, media-playback, low-power-mode, and Wayland
// wp_content_type_v1 tracking to all windows belonging to `app`.
// Must be called on the GTK main thread.
void attach_to_application(GtkApplication* app) noexcept;

// Disconnects all observers and releases per-window Wayland content-type objects.
// Must be called on the GTK main thread before application teardown.
void detach_from_application(GtkApplication* app) noexcept;

// Optional per-window media playback hint (e.g., muted video) that keeps
// adaptive pacing >= 60Hz and updates Wayland wp_content_type_v1.
void set_window_media_hint(GtkWindow* window, bool playing) noexcept;

} // namespace dew::adaptive_refresh
