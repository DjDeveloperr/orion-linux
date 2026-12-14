#pragma once

// Sections of the sidebar that exist only in the sidebar layout (TabLayout::vertical), ported from
// orion-windows Views/MainWindowContent.SidebarLayout.cs:
//  - favourite tiles (bookmarks bar sites, then most visited hosts, then starter sites)
//  - the pinned tabs as titled rows under a "Pinned" label
//  - the space (tab group) dots in the footer
// Sidebar toggles which widgets are visible (sidebar_set_sidebar_layout); this file fills them and
// keeps them in step with bookmarks, history, tab groups and the current tab.

#include <gtk/gtk.h>

#include "sidebar.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"

// Builds the favourites and space dots and starts observing changes. Safe to call again.
void sidebar_layout_sections_attach(Sidebar* sidebar);
// Stops observing and empties the sections.
void sidebar_layout_sections_detach(Sidebar* sidebar);
// The window shows another tab view (startup, switching tab groups).
void sidebar_layout_sections_on_tab_view_changed(Sidebar* sidebar, OrionWebviewTabView* tab_view);
// Re-creates the pinned tab rows (after switching between the icon grid and titled rows).
void sidebar_layout_sections_rebuild_pinned_rows(Sidebar* sidebar);

// True if a favourite tile opened this page and shows it: Today leaves it out (sidebar layout only).
gboolean sidebar_layout_sections_page_is_favorite(AdwTabPage* page);

// Template callback for the title label of a pinned tab item.
void on_pinned_tab_title_notify_root(GtkLabel* label, GParamSpec* pspec, gpointer user_data);
