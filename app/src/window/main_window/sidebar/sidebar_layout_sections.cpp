#define ENABLE_VERBOSE_LOGS 0

#include "sidebar_layout_sections.h"

#include <algorithm>
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <libintl.h>

#include <common/src/defer.h>
#include <common/src/log.h>
#include <common/src/uri.h>
#include <core/core_api.h>

#include "sidebar_current_window_tabs_view.h"
#include "util/design_util.h"
#include "util/favorites_util.h"
#include "util/menu_util.h"
#include "util/favicon_util.h"
#include "util/ref_util.h"
#include "window/main_window/main_window.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_container.h"

namespace {

constexpr const char* k_state_key = "orion-sidebar-layout-state";
constexpr const char* k_tile_url_key = "orion-favorite-url";
constexpr const char* k_tile_host_key = "orion-favorite-host";
constexpr const char* k_tile_bookmark_id_key = "orion-favorite-bookmark-id";
// On an AdwTabPage: the host of the favourite tile that opened it and shows it (instead of Today).
// Kept on the page, so it is per tab group and goes away with the tab.
constexpr const char* k_page_favorite_host_key = "orion-favorite-tile-host";
// A tile asked for a new tab; the next page attached within this time is the tile's tab.
constexpr gint64 k_pending_favorite_timeout_us = 10 * G_USEC_PER_SEC;
struct FavoriteSite {
    std::string url;
    std::string title;
    orion::BookmarkId bookmark_id{0}; // the Bookmarks Bar entry the tile shows

    bool operator==(const FavoriteSite&) const = default;
};

// Collects up to max_favorite_tiles sites, one per host.
class FavoriteSiteList {
public:
    bool full() const { return m_sites.size() >= orion::design::max_favorite_tiles; }

    void add(const std::string& url, const std::string& title, orion::BookmarkId bookmark_id)
    {
        if (full() || url.empty()) return;
        std::string host = orion::design::host_of(url);
        if (!host.empty() && !m_hosts.insert(host).second) return;
        m_sites.push_back({url, title.empty() ? orion::design::short_site_name(host) : title, bookmark_id});
    }

    const std::vector<FavoriteSite>& sites() const { return m_sites; }

private:
    std::vector<FavoriteSite> m_sites;
    std::set<std::string> m_hosts;
};

// Per-sidebar state, stored on the Sidebar object while the sidebar layout is active.
struct SidebarLayoutState {
    orion::ObserverId bookmarks_observer{};
    orion::ObserverId windows_observer{};

    std::vector<FavoriteSite> favorite_sites; // what the tiles currently show
    bool favorites_loaded = false;            // favorite_sites holds a loaded list (may be empty)
    std::string pending_favorite_host;        // tile whose new tab has not been attached yet
    gint64 pending_favorite_since = 0;
    uint64_t favorites_generation = 0;        // drops replies of superseded reloads
    uint64_t space_dots_generation = 0;

    GWeakRef window;          // MainWindow, for notify::window-id
    GWeakRef tab_view;        // AdwTabView of the current tab group
    GWeakRef selected_container; // OrionWebviewTabContainer of the selected tab
    GWeakRef pinned_model;    // model of the pinned tabs grid view
    GWeakRef favicon_db;      // WebKitFaviconDatabase, for favicon-changed

    SidebarLayoutState()
    {
        g_weak_ref_init(&window, nullptr);
        g_weak_ref_init(&tab_view, nullptr);
        g_weak_ref_init(&selected_container, nullptr);
        g_weak_ref_init(&pinned_model, nullptr);
        g_weak_ref_init(&favicon_db, nullptr);
    }

    ~SidebarLayoutState()
    {
        g_weak_ref_clear(&window);
        g_weak_ref_clear(&tab_view);
        g_weak_ref_clear(&selected_container);
        g_weak_ref_clear(&pinned_model);
        g_weak_ref_clear(&favicon_db);
    }

    SidebarLayoutState(const SidebarLayoutState&) = delete;
    SidebarLayoutState& operator=(const SidebarLayoutState&) = delete;
};

// Process-wide, so a reply meant for a detached state never matches the state that replaced it
uint64_t
next_generation()
{
    static uint64_t generation = 0;
    return ++generation;
}

SidebarLayoutState*
get_state(Sidebar* sidebar)
{
    return static_cast<SidebarLayoutState*>(g_object_get_data(G_OBJECT(sidebar), k_state_key));
}

// Disconnects handler (connected with sidebar as user data) from the object in ref and forgets it.
void
disconnect_from(GWeakRef* ref, Sidebar* sidebar, std::initializer_list<gpointer> handlers)
{
    GObject* object = G_OBJECT(g_weak_ref_get(ref));
    if (object) {
        for (gpointer handler : handlers) {
            g_signal_handlers_disconnect_by_func(object, handler, sidebar);
        }
        g_object_unref(object);
    }
    g_weak_ref_set(ref, nullptr);
}

void on_window_id_changed(GObject* window, GParamSpec* pspec, gpointer user_data);
void on_pinned_items_changed(GListModel* model, guint position, guint removed, guint added, gpointer user_data);
void on_selected_tab_uri_changed(GObject* container, GParamSpec* pspec, gpointer user_data);
void on_selected_page_changed(AdwTabView* tab_view, GParamSpec* pspec, gpointer user_data);
void on_n_pages_changed(AdwTabView* tab_view, GParamSpec* pspec, gpointer user_data);
void on_pinned_grid_model_changed(GtkGridView* grid_view, GParamSpec* pspec, gpointer user_data);
void on_page_attached(AdwTabView* tab_view, AdwTabPage* page, int position, gpointer user_data);

void
clear_box_or_grid(GtkWidget* container)
{
    GtkWidget* child = gtk_widget_get_first_child(container);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        if (GTK_IS_GRID(container)) {
            gtk_grid_remove(GTK_GRID(container), child);
        } else {
            gtk_box_remove(GTK_BOX(container), child);
        }
        child = next;
    }
}

// True when widget itself or any ancestor inside sidebar is explicitly hidden.
// Works even before sidebar itself is mapped/shown by AdwOverlaySplitView.
bool
is_container_hidden_in_sidebar(GtkWidget* widget, GtkWidget* sidebar)
{
    if (!widget) return true;
    for (GtkWidget* w = widget; w && w != sidebar; w = gtk_widget_get_parent(w)) {
        if (!gtk_widget_get_visible(w)) {
            return true;
        }
    }
    return false;
}

std::string
page_url(AdwTabPage* page)
{
    GtkWidget* child = adw_tab_page_get_child(page);
    if (!child || !ORION_IS_WEBVIEW_TAB_CONTAINER(child)) return "";
    return orion_webview_tab_container_get_uri(ORION_WEBVIEW_TAB_CONTAINER(child)).uri();
}

AdwTabView*
current_adw_tab_view(Sidebar* sidebar)
{
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(sidebar));
    if (!win) return nullptr;
    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    return view ? orion_webview_tab_view_get_actual_view(view) : nullptr;
}

//------------------------------------------------------------------------------
// Favourite tiles
//------------------------------------------------------------------------------

const char*
page_favorite_host(AdwTabPage* page)
{
    return static_cast<const char*>(g_object_get_data(G_OBJECT(page), k_page_favorite_host_key));
}

// The tab the tile for host opened in this tab group, if it is still open
AdwTabPage*
favorite_page_for(AdwTabView* tab_view, const std::string& host)
{
    if (!tab_view || host.empty()) return nullptr;
    int n = adw_tab_view_get_n_pages(tab_view);
    for (int i = 0; i < n; i++) {
        AdwTabPage* page = adw_tab_view_get_nth_page(tab_view, i);
        const char* owner = page_favorite_host(page);
        if (owner && host == owner) return page;
    }
    return nullptr;
}

// Like Windows: a tile is "active" while its tab is the selected one and "open" while its tab exists.
void
favorites_refresh_states(Sidebar* sidebar)
{
    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    AdwTabView* tab_view = current_adw_tab_view(sidebar);

    std::string selected_host;
    std::set<std::string> open_hosts;
    if (tab_view) {
        AdwTabPage* selected = adw_tab_view_get_selected_page(tab_view);
        int n = adw_tab_view_get_n_pages(tab_view);
        for (int i = 0; i < n; i++) {
            AdwTabPage* page = adw_tab_view_get_nth_page(tab_view, i);
            const char* owner = page_favorite_host(page);
            if (!owner) continue;
            if (page == selected) {
                selected_host = owner;
            } else {
                open_hosts.insert(owner);
            }
        }
    }

    for (GtkWidget* tile = gtk_widget_get_first_child(GTK_WIDGET(widgets.favorites_grid));
         tile;
         tile = gtk_widget_get_next_sibling(tile))
    {
        const char* host = static_cast<const char*>(g_object_get_data(G_OBJECT(tile), k_tile_host_key));
        bool active = host && *host && selected_host == host;
        bool open = !active && host && *host && open_hosts.count(host);
        if (active) gtk_widget_add_css_class(tile, "active"); else gtk_widget_remove_css_class(tile, "active");
        if (open) gtk_widget_add_css_class(tile, "open"); else gtk_widget_remove_css_class(tile, "open");
    }
}

void
favorite_tile_load_icon(OrionWindow* win, GtkWidget* badge, GtkWidget* initial, GtkWidget* image, const std::string& url)
{
    orion::gtk::WeakRefWrapper badge_weak(badge);
    orion::gtk::WeakRefWrapper initial_weak(initial);
    orion::gtk::WeakRefWrapper image_weak(image);

    orion::gtk::load_favicon_for_url(win, url,
        [badge_weak, initial_weak, image_weak](GIcon* icon) {
            if (!icon) return;
            auto badge_obj = badge_weak.lock();
            auto initial_obj = initial_weak.lock();
            auto image_obj = image_weak.lock();
            if (!badge_obj || !initial_obj || !image_obj) return;

            gtk_image_set_from_gicon(GTK_IMAGE(image_obj.get()), icon);
            gtk_widget_set_visible(GTK_WIDGET(image_obj.get()), TRUE);
            gtk_widget_set_visible(GTK_WIDGET(initial_obj.get()), FALSE);
            gtk_widget_add_css_class(GTK_WIDGET(badge_obj.get()), "has-favicon");
        });
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
void
on_webkit_favicon_changed(WebKitFaviconDatabase* db, const gchar* page_uri, const gchar* favicon_uri, gpointer user_data)
{
    if (!page_uri || !*page_uri) return;
    Sidebar* sidebar = APP_SIDEBAR(user_data);
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(sidebar));
    if (!win) return;

    std::string changed_host = orion::design::host_of(page_uri);
    if (changed_host.empty()) return;

    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    if (!widgets.favorites_grid) return;

    // Otherwise the loader answers from its memory cache with the old icon
    orion::gtk::forget_favicon_for_url(page_uri);

    for (GtkWidget* tile = gtk_widget_get_first_child(GTK_WIDGET(widgets.favorites_grid));
         tile;
         tile = gtk_widget_get_next_sibling(tile))
    {
        const char* tile_host = static_cast<const char*>(g_object_get_data(G_OBJECT(tile), k_tile_host_key));
        const char* tile_url = static_cast<const char*>(g_object_get_data(G_OBJECT(tile), k_tile_url_key));
        if (!tile_host || changed_host != tile_host || !tile_url) continue;

        GtkWidget* badge = gtk_button_get_child(GTK_BUTTON(tile));
        if (!badge) continue;
        GtkWidget* initial = gtk_widget_get_first_child(badge);
        GtkWidget* image = initial ? gtk_widget_get_next_sibling(initial) : nullptr;
        if (initial && image) {
            favorite_tile_load_icon(ORION_WINDOW(win), badge, initial, image, page_uri);
        }
    }
}
#endif

// Opens the tile's site (MainWindowContent.SidebarLayout.cs OpenFavoriteTile on Windows):
//  1. the tab this tile opened before: switch to it;
//  2. another tab already on the site (in Today or Pinned): switch to it, it stays where it is listed;
//  3. otherwise a new tab that the tile owns: it is shown by the tile, not in Today.
// Middle-click opens the site in a background tab of its own, listed in Today.
void
favorite_tile_open(GtkWidget* tile, bool in_background)
{
    MainWindow* win = orion::gtk::get_root_main_window(tile);
    if (!win) return;
    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    if (!view) return;
    GtkWidget* sidebar = gtk_widget_get_ancestor(tile, APP_SIDEBAR_TYPE);
    SidebarLayoutState* state = sidebar ? get_state(APP_SIDEBAR(sidebar)) : nullptr;

    const char* url = static_cast<const char*>(g_object_get_data(G_OBJECT(tile), k_tile_url_key));
    const char* host_data = static_cast<const char*>(g_object_get_data(G_OBJECT(tile), k_tile_host_key));
    std::string host = host_data ? host_data : "";
    if (!url) return;

    OrionWebviewTabViewNewTabOptions options{};
    options.ignore_when_opening_setting = true;

    if (in_background) {
        orion_webview_tab_view_new_tab_with_uri(view, url, options);
        return;
    }

    AdwTabView* tab_view = orion_webview_tab_view_get_actual_view(view);
    if (AdwTabPage* owned = favorite_page_for(tab_view, host)) {
        orion_webview_tab_view_set_selected_page(view, owned);
        return;
    }

    if (!host.empty()) {
        int n = adw_tab_view_get_n_pages(tab_view);
        for (int i = 0; i < n; i++) {
            AdwTabPage* page = adw_tab_view_get_nth_page(tab_view, i);
            if (orion::design::host_of(page_url(page)) == host) {
                orion_webview_tab_view_set_selected_page(view, page);
                return;
            }
        }
    }

    // The tab is created asynchronously (core first); on_page_attached claims it for the tile
    if (state && !host.empty()) {
        state->pending_favorite_host = host;
        state->pending_favorite_since = g_get_monotonic_time();
    }
    options.autoselect = true;
    orion_webview_tab_view_new_tab_with_uri(view, url, options);
}

// Tabs whose tile is gone (favourite removed or its bookmark edited) go back to Today
void
favorites_release_stale_tabs(Sidebar* sidebar)
{
    SidebarLayoutState* state = get_state(sidebar);
    AdwTabView* tab_view = current_adw_tab_view(sidebar);
    // Before the tiles are loaded, every tab would look stale
    if (!state || !tab_view || !state->favorites_loaded) return;

    std::set<std::string> tile_hosts;
    for (const FavoriteSite& site : state->favorite_sites) {
        tile_hosts.insert(orion::design::host_of(site.url));
    }

    bool released = false;
    int n = adw_tab_view_get_n_pages(tab_view);
    for (int i = 0; i < n; i++) {
        AdwTabPage* page = adw_tab_view_get_nth_page(tab_view, i);
        const char* owner = page_favorite_host(page);
        if (owner && !tile_hosts.count(owner)) {
            g_object_set_data(G_OBJECT(page), k_page_favorite_host_key, NULL);
            released = true;
        }
    }
    if (released) {
        sidebar_tabs_list_view_refilter(sidebar);
    }
}

void
on_favorite_tile_clicked(GtkButton* tile, gpointer user_data)
{
    favorite_tile_open(GTK_WIDGET(tile), false);
}

void
on_favorite_tile_middle_released(GtkGestureClick* gesture, int n_press, double x, double y, gpointer user_data)
{
    favorite_tile_open(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture)), true);
}

// Popovers parented to a tile must be unparented before the tile goes (tiles are rebuilt when the
// favourites change, which a menu item of the popover itself can trigger).
void
unparent_tile_popover(GtkWidget* popover)
{
    if (gtk_widget_get_parent(popover)) {
        gtk_widget_unparent(popover);
    }
}

gboolean
unparent_tile_popover_idle(gpointer popover)
{
    unparent_tile_popover(GTK_WIDGET(popover));
    g_object_unref(popover);
    return G_SOURCE_REMOVE;
}

void
on_tile_popover_closed(GtkPopover* popover, gpointer user_data)
{
    // After the menu item's action ran
    g_idle_add(unparent_tile_popover_idle, g_object_ref(popover));
}

void
on_tile_destroy(GtkWidget* tile, gpointer popover)
{
    unparent_tile_popover(GTK_WIDGET(popover));
}

// Right-click on a tile: Copy Link, Remove from Favorites
void
on_favorite_tile_secondary_released(GtkGestureClick* gesture, int n_press, double x, double y, gpointer user_data)
{
    GtkWidget* tile = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
    const char* url = static_cast<const char*>(g_object_get_data(G_OBJECT(tile), k_tile_url_key));
    const gint64* bookmark_id = static_cast<const gint64*>(g_object_get_data(G_OBJECT(tile), k_tile_bookmark_id_key));
    if (!url || !*url || !bookmark_id) return;

    GMenu* menu = g_menu_new();
    defer([menu]{ g_object_unref(menu); });
    GMenu* link_section = g_menu_new();
    defer([link_section]{ g_object_unref(link_section); });
    GMenu* favorite_section = g_menu_new();
    defer([favorite_section]{ g_object_unref(favorite_section); });
    orion::gtk::menu_append_action_with_string_target(link_section, _("Copy Link"), "win.clipboard-copy", url);
    // Only this tile's bookmark: a page bookmark must not take its site's favourite with it
    orion::gtk::menu_append_action_with_int64_target(favorite_section, _("Remove from Favorites"),
        "win.remove-favorite-bookmark", *bookmark_id);
    g_menu_append_section(menu, NULL, G_MENU_MODEL(link_section));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(favorite_section));

    GtkWidget* popover = gtk_popover_menu_new_from_model(G_MENU_MODEL(menu));
    gtk_widget_set_parent(popover, tile);
    g_signal_connect(popover, "closed", G_CALLBACK(on_tile_popover_closed), NULL);
    g_signal_connect_object(tile, "destroy", G_CALLBACK(on_tile_destroy), popover, G_CONNECT_DEFAULT);

    GdkRectangle rect{static_cast<int>(x), static_cast<int>(y), 1, 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(popover), &rect);
    gtk_popover_set_has_arrow(GTK_POPOVER(popover), FALSE);
    gtk_popover_popup(GTK_POPOVER(popover));
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
}

GtkWidget*
favorite_tile_new(MainWindow* win, const FavoriteSite& site)
{
    GtkWidget* tile = gtk_button_new();
    gtk_widget_add_css_class(tile, "orion-favorite-tile");
    gtk_widget_set_hexpand(tile, TRUE);
    gtk_widget_set_tooltip_text(tile, site.title.c_str());
    gtk_accessible_update_property(GTK_ACCESSIBLE(tile), GTK_ACCESSIBLE_PROPERTY_LABEL, site.title.c_str(), -1);
    g_object_set_data_full(G_OBJECT(tile), k_tile_url_key, g_strdup(site.url.c_str()), g_free);
    g_object_set_data_full(G_OBJECT(tile), k_tile_host_key,
        g_strdup(orion::design::host_of(site.url).c_str()), g_free);
    g_object_set_data_full(G_OBJECT(tile), k_tile_bookmark_id_key, g_memdup2(&site.bookmark_id.value, sizeof(gint64)), g_free);

    // Coloured initial badge; the favicon replaces it once loaded
    GtkWidget* badge = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_halign(badge, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(badge, "orion-site-badge");
    gtk_widget_add_css_class(badge, orion::design::badge_css_class(site.url, site.title).c_str());

    GtkWidget* initial = gtk_label_new(orion::design::badge_initial(site.title, site.url).c_str());
    gtk_widget_set_hexpand(initial, TRUE);
    gtk_widget_set_halign(initial, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(badge), initial);

    GtkWidget* image = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(image), 18);
    gtk_widget_set_hexpand(image, TRUE);
    gtk_widget_set_halign(image, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(image, FALSE);
    gtk_box_append(GTK_BOX(badge), image);

    gtk_button_set_child(GTK_BUTTON(tile), badge);
    g_signal_connect(tile, "clicked", G_CALLBACK(on_favorite_tile_clicked), NULL);

    GtkGesture* middle_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle_click), GDK_BUTTON_MIDDLE);
    g_signal_connect(middle_click, "released", G_CALLBACK(on_favorite_tile_middle_released), NULL);
    gtk_widget_add_controller(tile, GTK_EVENT_CONTROLLER(middle_click));

    GtkGesture* secondary_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(secondary_click), GDK_BUTTON_SECONDARY);
    g_signal_connect(secondary_click, "released", G_CALLBACK(on_favorite_tile_secondary_released), NULL);
    gtk_widget_add_controller(tile, GTK_EVENT_CONTROLLER(secondary_click));

    favorite_tile_load_icon(ORION_WINDOW(win), badge, initial, image, site.url);
    return tile;
}

void
favorites_show(Sidebar* sidebar, const std::vector<FavoriteSite>& sites)
{
    SidebarLayoutState* state = get_state(sidebar);
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(sidebar));
    if (!state || !win) return;

    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    GtkWidget* grid = GTK_WIDGET(widgets.favorites_grid);

    // Unchanged list (eg. a bookmark outside the bookmarks bar was edited): keep tiles and favicons
    state->favorites_loaded = true;
    if (sites != state->favorite_sites || !gtk_widget_get_first_child(grid)) {
        state->favorite_sites = sites;
        clear_box_or_grid(grid);
        for (size_t i = 0; i < sites.size(); i++) {
            GtkWidget* tile = favorite_tile_new(win, sites[i]);
            int column = static_cast<int>(i) % orion::design::favorite_tile_columns;
            int row = static_cast<int>(i) / orion::design::favorite_tile_columns;
            gtk_grid_attach(GTK_GRID(grid), tile, column, row, 1, 1);
        }
    }

    // Chrome-style vertical tabs mode does not show the 4x2 favorites tile grid
    gtk_widget_set_visible(grid, FALSE);
    favorites_release_stale_tabs(sidebar);
    favorites_refresh_states(sidebar);
}

// Tiles are the Bookmarks Bar's web bookmarks, one per site, in bar order. Unlike Windows there is
// no fill-up from history: only sites someone chose (or the defaults a profile starts with) appear.
void
favorites_reload(Sidebar* sidebar)
{
    SidebarLayoutState* state = get_state(sidebar);
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(sidebar));
    if (!state || !win) return;

    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    if (is_container_hidden_in_sidebar(GTK_WIDGET(widgets.favorites_grid), GTK_WIDGET(sidebar))) {
        return;
    }

    uint64_t generation = state->favorites_generation = next_generation();
    orion::gtk::WeakRefWrapper sidebar_weak(sidebar);
    orion::favorites::load(main_window_get_current_profile_id(win),
        [sidebar_weak, generation](orion::BookmarkFolderId, std::vector<orion::BookmarkDto> bookmarks) {
            auto sidebar_strong = sidebar_weak.lock();
            if (!sidebar_strong) return;
            Sidebar* sidebar = APP_SIDEBAR(sidebar_strong.get());
            SidebarLayoutState* state = get_state(sidebar);
            if (!state || state->favorites_generation != generation) return;

            FavoriteSiteList list;
            for (const orion::BookmarkDto& bookmark : bookmarks) {
                if (orion::design::is_web_url(bookmark.address)) {
                    list.add(bookmark.address, bookmark.name, bookmark.id);
                }
            }
            favorites_show(sidebar, list.sites());
        });
}

//------------------------------------------------------------------------------
// Space dots
//------------------------------------------------------------------------------

void
on_space_dot_clicked(GtkButton* button, gpointer user_data)
{
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(button));
    if (!win) return;
    orion::WindowId window_id(GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(button), "orion-window-id")));
    if (window_id != main_window_get_window_id(win)) {
        main_window_switch_to_window_id_in_place(win, window_id);
    }
}

GtkWidget*
space_dot_new(const orion::WindowDto& window, bool active)
{
    std::string name = window.name.empty() ? _("Tab Group") : window.name;

    GtkWidget* button = gtk_button_new();
    gtk_widget_add_css_class(button, "orion-chrome-icon-button");
    gtk_widget_add_css_class(button, "orion-space-dot");
    if (active) gtk_widget_add_css_class(button, "active");
    gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(button, name.c_str());
    std::string accessible_name = std::string(_("Tab Group")) + " " + name;
    gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, accessible_name.c_str(), -1);
    // Window ids are small positive integers
    g_object_set_data(G_OBJECT(button), "orion-window-id", GSIZE_TO_POINTER(static_cast<gsize>(window.id.value)));

    GtkWidget* mark = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_halign(mark, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(mark, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(mark, "orion-space-dot-mark");
    gtk_widget_add_css_class(mark, orion::design::space_css_class(window.id.value).c_str());
    gtk_button_set_child(GTK_BUTTON(button), mark);

    g_signal_connect(button, "clicked", G_CALLBACK(on_space_dot_clicked), NULL);
    return button;
}

void
space_dots_show(Sidebar* sidebar, const std::vector<orion::WindowDto>& windows)
{
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(sidebar));
    if (!win) return;
    orion::WindowId current = main_window_get_window_id(win);

    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    GtkWidget* box = GTK_WIDGET(widgets.space_dots_box);
    clear_box_or_grid(box);

    GtkWidget* active_dot = nullptr;
    for (const orion::WindowDto& window : windows) {
        bool active = window.id == current;
        GtkWidget* dot = space_dot_new(window, active);
        gtk_box_append(GTK_BOX(box), dot);
        if (active) active_dot = dot;
    }

    GtkWidget* add = gtk_button_new_from_icon_name("ph-plus-symbolic");
    gtk_widget_add_css_class(add, "orion-chrome-icon-button");
    gtk_widget_add_css_class(add, "orion-space-dot");
    gtk_widget_add_css_class(add, "orion-space-add");
    gtk_widget_set_valign(add, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(add, _("New Tab Group"));
    gtk_actionable_set_action_name(GTK_ACTIONABLE(add), "win.new-saved-window");
    gtk_box_append(GTK_BOX(box), add);

    // Many spaces scroll inside the footer; keep the current one in view
    if (active_dot) {
        GtkWidget* viewport = gtk_widget_get_parent(box);
        if (viewport && GTK_IS_VIEWPORT(viewport)) {
            gtk_viewport_scroll_to(GTK_VIEWPORT(viewport), active_dot, NULL);
        }
    }
}

void
space_dots_reload(Sidebar* sidebar)
{
    SidebarLayoutState* state = get_state(sidebar);
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(sidebar));
    if (!state || !win) return;

    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    if (is_container_hidden_in_sidebar(GTK_WIDGET(widgets.space_dots_box), GTK_WIDGET(sidebar))) {
        return;
    }

    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    uint64_t generation = state->space_dots_generation = next_generation();
    orion::gtk::WeakRefWrapper sidebar_weak(sidebar);

    orion::GetWindowIdsQuery query{};
    query.profile_id = profile_id;
    global_core_api->get_window_ids(query, [sidebar_weak, generation](orion::GetWindowIdsReply reply) {
        VERIFY_LOG(reply.err);
        if (reply.err) return;
        global_core_api->get_windows(reply.ids, [sidebar_weak, generation](orion::GetWindowsReply reply) {
            VERIFY_LOG(reply.err);
            if (reply.err) return;
            auto sidebar_strong = sidebar_weak.lock();
            if (!sidebar_strong) return;
            Sidebar* sidebar = APP_SIDEBAR(sidebar_strong.get());
            SidebarLayoutState* state = get_state(sidebar);
            if (!state || state->space_dots_generation != generation) return;

            space_dots_show(sidebar, reply.windows);
        });
    });
}

void
on_window_id_changed(GObject* window, GParamSpec* pspec, gpointer user_data)
{
    space_dots_reload(APP_SIDEBAR(user_data));
}

//------------------------------------------------------------------------------
// Pinned tabs
//------------------------------------------------------------------------------

void
pinned_label_update(Sidebar* sidebar)
{
    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    GListModel* model = G_LIST_MODEL(gtk_grid_view_get_model(widgets.pinned_tabs_grid_view));
    bool has_pinned = model && g_list_model_get_n_items(model) > 0;
    gboolean is_vertical = sidebar_get_sidebar_layout(sidebar);
    gtk_widget_set_visible(GTK_WIDGET(widgets.pinned_section_label), is_vertical && has_pinned);
    gtk_widget_set_visible(GTK_WIDGET(widgets.pinned_tabs_grid_view), !is_vertical || has_pinned);
}

void
on_pinned_items_changed(GListModel* model, guint position, guint removed, guint added, gpointer user_data)
{
    pinned_label_update(APP_SIDEBAR(user_data));
}

void
observe_pinned_model(Sidebar* sidebar)
{
    SidebarLayoutState* state = get_state(sidebar);
    if (!state) return;

    disconnect_from(&state->pinned_model, sidebar, {(gpointer)on_pinned_items_changed});

    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    GtkSelectionModel* model = gtk_grid_view_get_model(widgets.pinned_tabs_grid_view);
    if (model) {
        g_weak_ref_set(&state->pinned_model, model);
        g_signal_connect_object(model, "items-changed", G_CALLBACK(on_pinned_items_changed), sidebar, G_CONNECT_DEFAULT);
    }
    pinned_label_update(sidebar);
}

void
on_pinned_grid_model_changed(GtkGridView* grid_view, GParamSpec* pspec, gpointer user_data)
{
    observe_pinned_model(APP_SIDEBAR(user_data));
}

//------------------------------------------------------------------------------
// Current tab view
//------------------------------------------------------------------------------

void
on_selected_tab_uri_changed(GObject* container, GParamSpec* pspec, gpointer user_data)
{
    favorites_refresh_states(APP_SIDEBAR(user_data));
}

void
observe_selected_container(Sidebar* sidebar, AdwTabView* tab_view)
{
    SidebarLayoutState* state = get_state(sidebar);
    if (!state) return;

    disconnect_from(&state->selected_container, sidebar, {(gpointer)on_selected_tab_uri_changed});

    AdwTabPage* page = tab_view ? adw_tab_view_get_selected_page(tab_view) : nullptr;
    GtkWidget* child = page ? adw_tab_page_get_child(page) : nullptr;
    if (child && ORION_IS_WEBVIEW_TAB_CONTAINER(child)) {
        g_weak_ref_set(&state->selected_container, child);
        g_signal_connect_object(child, "notify::uri", G_CALLBACK(on_selected_tab_uri_changed), sidebar, G_CONNECT_DEFAULT);
    }
}

void
on_selected_page_changed(AdwTabView* tab_view, GParamSpec* pspec, gpointer user_data)
{
    Sidebar* sidebar = APP_SIDEBAR(user_data);
    observe_selected_container(sidebar, tab_view);
    favorites_refresh_states(sidebar);
}

void
on_n_pages_changed(AdwTabView* tab_view, GParamSpec* pspec, gpointer user_data)
{
    favorites_refresh_states(APP_SIDEBAR(user_data));
}

void
on_page_attached(AdwTabView* tab_view, AdwTabPage* page, int position, gpointer user_data)
{
    Sidebar* sidebar = APP_SIDEBAR(user_data);
    SidebarLayoutState* state = get_state(sidebar);
    if (!state || state->pending_favorite_host.empty()) return;

    std::string host = std::move(state->pending_favorite_host);
    state->pending_favorite_host.clear();
    if (g_get_monotonic_time() - state->pending_favorite_since > k_pending_favorite_timeout_us) return;
    if (adw_tab_page_get_pinned(page) || favorite_page_for(tab_view, host)) return;

    g_object_set_data_full(G_OBJECT(page), k_page_favorite_host_key, g_strdup(host.c_str()), g_free);
    sidebar_tabs_list_view_refilter(sidebar);
    favorites_refresh_states(sidebar);
}

void
observe_tab_view(Sidebar* sidebar, AdwTabView* tab_view)
{
    SidebarLayoutState* state = get_state(sidebar);
    if (!state) return;

    disconnect_from(&state->tab_view, sidebar,
        {(gpointer)on_selected_page_changed, (gpointer)on_n_pages_changed, (gpointer)on_page_attached});
    state->pending_favorite_host.clear();
    if (tab_view) {
        g_weak_ref_set(&state->tab_view, tab_view);
        g_signal_connect_object(tab_view, "notify::selected-page", G_CALLBACK(on_selected_page_changed), sidebar, G_CONNECT_AFTER);
        g_signal_connect_object(tab_view, "notify::n-pages", G_CALLBACK(on_n_pages_changed), sidebar, G_CONNECT_AFTER);
        g_signal_connect_object(tab_view, "page-attached", G_CALLBACK(on_page_attached), sidebar, G_CONNECT_AFTER);
    }
    observe_selected_container(sidebar, tab_view);
    favorites_release_stale_tabs(sidebar);
    favorites_refresh_states(sidebar);
}

void
state_free(gpointer data)
{
    delete static_cast<SidebarLayoutState*>(data);
}

} // namespace

//------------------------------------------------------------------------------
// Public API
//------------------------------------------------------------------------------

void
sidebar_layout_sections_attach(Sidebar* sidebar)
{
    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(sidebar));
    if (!win) {
        orion::log_debug("sidebar_layout_sections_attach: sidebar is not in a main window yet");
        return;
    }

    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    const bool want_favorites = !is_container_hidden_in_sidebar(GTK_WIDGET(widgets.favorites_grid), GTK_WIDGET(sidebar));
    const bool want_space_dots = !is_container_hidden_in_sidebar(GTK_WIDGET(widgets.space_dots_box), GTK_WIDGET(sidebar));

    if (get_state(sidebar)) {
        // Already attached: only refresh visible sections (eg. the layout was re-applied)
        if (want_favorites) {
            favorites_reload(sidebar);
        }
        if (want_space_dots) {
            space_dots_reload(sidebar);
        }
        pinned_label_update(sidebar);
        return;
    }

    auto* state = new SidebarLayoutState();
    g_object_set_data_full(G_OBJECT(sidebar), k_state_key, state, state_free);
    orion::gtk::WeakRefWrapper sidebar_weak(sidebar);

    if (want_favorites) {
        state->bookmarks_observer = global_core_api->bookmarks_change().add_observer(
            [sidebar_weak](const orion::BookmarksChange& change) {
                auto sidebar_strong = sidebar_weak.lock();
                if (!sidebar_strong) return;
                favorites_reload(APP_SIDEBAR(sidebar_strong.get()));
            });

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        {
            WebExtensionWebViewFactory& factory = orion_window_get_webview_factory(ORION_WINDOW(win));
            WebKitNetworkSession* session = reinterpret_cast<WebKitNetworkSession*>(factory.network_session());
            WebKitFaviconDatabase* db = session
                ? webkit_website_data_manager_get_favicon_database(
                    webkit_network_session_get_website_data_manager(session))
                : nullptr;
            if (db) {
                g_weak_ref_set(&state->favicon_db, db);
                g_signal_connect_object(db, "favicon-changed", G_CALLBACK(on_webkit_favicon_changed), sidebar, G_CONNECT_AFTER);
            }
        }
#endif
    }

    if (want_space_dots) {
        state->windows_observer = global_core_api->windows_change().add_observer(
            [sidebar_weak](const orion::WindowsChange& change) {
                auto sidebar_strong = sidebar_weak.lock();
                if (!sidebar_strong) return;
                space_dots_reload(APP_SIDEBAR(sidebar_strong.get()));
            });

        g_weak_ref_set(&state->window, win);
        g_signal_connect_object(win, "notify::window-id", G_CALLBACK(on_window_id_changed), sidebar, G_CONNECT_AFTER);
    }

    g_signal_connect_object(widgets.pinned_tabs_grid_view, "notify::model",
        G_CALLBACK(on_pinned_grid_model_changed), sidebar, G_CONNECT_AFTER);
    observe_pinned_model(sidebar);

    if (want_favorites) {
        observe_tab_view(sidebar, current_adw_tab_view(sidebar));
        favorites_reload(sidebar);
    }
    if (want_space_dots) {
        space_dots_reload(sidebar);
    }
}

void
sidebar_layout_sections_detach(Sidebar* sidebar)
{
    SidebarLayoutState* state = get_state(sidebar);
    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);

    if (state) {
        global_core_api->bookmarks_change().clear_observer(&state->bookmarks_observer);
        global_core_api->windows_change().clear_observer(&state->windows_observer);

        disconnect_from(&state->window, sidebar, {(gpointer)on_window_id_changed});
        disconnect_from(&state->tab_view, sidebar,
            {(gpointer)on_selected_page_changed, (gpointer)on_n_pages_changed, (gpointer)on_page_attached});
        disconnect_from(&state->selected_container, sidebar, {(gpointer)on_selected_tab_uri_changed});
        disconnect_from(&state->pinned_model, sidebar, {(gpointer)on_pinned_items_changed});
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        disconnect_from(&state->favicon_db, sidebar, {(gpointer)on_webkit_favicon_changed});
#endif
        if (widgets.pinned_tabs_grid_view) {
            g_signal_handlers_disconnect_by_func(widgets.pinned_tabs_grid_view,
                (gpointer)on_pinned_grid_model_changed, sidebar);
        }

        // Frees the state
        g_object_set_data(G_OBJECT(sidebar), k_state_key, NULL);
    }

    if (widgets.favorites_grid) {
        clear_box_or_grid(GTK_WIDGET(widgets.favorites_grid));
        gtk_widget_set_visible(GTK_WIDGET(widgets.favorites_grid), FALSE);
    }
    if (widgets.space_dots_box) {
        clear_box_or_grid(GTK_WIDGET(widgets.space_dots_box));
    }
    if (widgets.pinned_section_label) {
        gtk_widget_set_visible(GTK_WIDGET(widgets.pinned_section_label), FALSE);
    }
    if (widgets.pinned_tabs_grid_view) {
        gtk_widget_set_visible(GTK_WIDGET(widgets.pinned_tabs_grid_view), TRUE);
    }
}

void
sidebar_layout_sections_on_tab_view_changed(Sidebar* sidebar, OrionWebviewTabView* tab_view)
{
    if (!get_state(sidebar)) return;
    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    if (is_container_hidden_in_sidebar(GTK_WIDGET(widgets.favorites_grid), GTK_WIDGET(sidebar))) {
        return;
    }
    observe_tab_view(sidebar, tab_view ? orion_webview_tab_view_get_actual_view(tab_view) : nullptr);
}

gboolean
sidebar_layout_sections_page_is_favorite(AdwTabPage* page)
{
    return page && page_favorite_host(page) != nullptr;
}

void
sidebar_layout_sections_rebuild_pinned_rows(Sidebar* sidebar)
{
    SidebarLayoutWidgets widgets = sidebar_get_layout_widgets(sidebar);
    GtkSelectionModel* model = gtk_grid_view_get_model(widgets.pinned_tabs_grid_view);
    if (model) {
        // Resetting the model re-creates the item widgets, which re-runs on_pinned_tab_title_notify_root
        g_object_ref(model);
        gtk_grid_view_set_model(widgets.pinned_tabs_grid_view, NULL);
        gtk_grid_view_set_model(widgets.pinned_tabs_grid_view, model);
        g_object_unref(model);
    }
    pinned_label_update(sidebar);
}

void
on_pinned_tab_title_notify_root(GtkLabel* label, GParamSpec* pspec, gpointer user_data)
{
    if (!gtk_widget_get_root(GTK_WIDGET(label))) return;

    GtkWidget* sidebar = gtk_widget_get_ancestor(GTK_WIDGET(label), APP_SIDEBAR_TYPE);
    gboolean show_title = sidebar && sidebar_get_sidebar_layout(APP_SIDEBAR(sidebar));
    gtk_widget_set_visible(GTK_WIDGET(label), show_title);
    if (show_title) {
        // Same title binding as the rows of the tab list
        on_tab_title_notify_root(label, pspec, user_data);
    }
}
