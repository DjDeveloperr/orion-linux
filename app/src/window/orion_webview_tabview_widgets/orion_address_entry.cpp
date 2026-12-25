#include <gtk/gtk.h>
#include "app.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <common/src/log.h>

#include "orion_address_entry.h"

#include "util/dialog_util.h"
#include "util/search_engines.h"
#include "util/url_or_search_detector.h"

#include "window/main_window/main_window.h"
#include "window/main_window/orion_window_iface.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"

#include "window/search_completion_popover.h"
#include "window/search_popover.h"
#include "window/set_default_search_engine_dialog.h"

namespace {

struct OmniboxSuggestion {
    std::string title;
    std::string url;
    bool is_bookmark = false;
    int score = 0;
    int64_t visited_at = 0;
};

struct OmniboxState {
    uint64_t generation = 0;
    guint debounce_source_id = 0;
    bool suppress_on_changed = false;
    bool pointer_pressed_inside = false;
    bool pointer_dragged = false;
    bool select_all_on_release = false;
    double press_x = 0.0;
    double press_y = 0.0;
    std::vector<OmniboxSuggestion> suggestions;
};

static bool
is_internal_newtab_uri(std::string_view uri)
{
    return uri.empty() ||
           uri == "orion://newtab/" ||
           uri == "orion://newtab" ||
           uri == "about:blank";
}

static std::string
display_uri_for_window(OrionWindow* win)
{
    if (!win) return "";
    std::string uri = orion_window_get_uri(win);
    if (is_internal_newtab_uri(uri)) {
        return "";
    }
    return uri;
}

static std::string
to_lower_ascii(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

static std::string
strip_scheme_and_www(std::string_view url)
{
    std::string_view s = url;
    if (s.starts_with("https://")) s.remove_prefix(8);
    else if (s.starts_with("http://")) s.remove_prefix(7);
    if (s.starts_with("www.")) s.remove_prefix(4);
    while (!s.empty() && s.back() == '/') {
        s.remove_suffix(1);
    }
    return std::string(s);
}

static int
score_suggestion(std::string_view query_lower, std::string_view title, std::string_view url, bool is_bookmark)
{
    std::string url_clean = to_lower_ascii(strip_scheme_and_www(url));
    std::string url_lower = to_lower_ascii(url);
    std::string title_lower = to_lower_ascii(title);

    int score = is_bookmark ? 40 : 0;
    if (url_clean.starts_with(query_lower)) {
        score += 200;
    } else if (url_lower.starts_with(query_lower)) {
        score += 180;
    } else if (title_lower.starts_with(query_lower)) {
        score += 140;
    } else {
        auto slash_pos = url_clean.find('/');
        std::string_view host = slash_pos == std::string::npos
            ? std::string_view(url_clean)
            : std::string_view(url_clean).substr(0, slash_pos);
        if (host.find(query_lower) != std::string_view::npos) {
            score += 110;
        } else if (url_lower.find(query_lower) != std::string::npos) {
            score += 70;
        } else if (title_lower.find(query_lower) != std::string_view::npos) {
            score += 50;
        }
    }
    return score;
}

static void
focus_active_webpage(OrionWindow* win)
{
    if (!win) return;
    if (MAIN_IS_WINDOW(win)) {
        if (OrionWebviewTabContent* content = main_window_get_current_tab_content(MAIN_WINDOW(win))) {
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
            if (WebKitWebView* webview = orion_webview_tab_content_get_webview(content)) {
                gtk_widget_grab_focus(GTK_WIDGET(webview));
                return;
            }
#endif
            gtk_widget_grab_focus(GTK_WIDGET(content));
            return;
        }
    }
    gtk_window_set_focus(GTK_WINDOW(win), NULL);
}

} // namespace

struct _OrionAddressEntryClass
{
    GtkEntryClass parent_class;
};

struct _OrionAddressEntry
{
    GtkEntry parent;

    GtkPopover* search_completion_popover;
    GtkPopover* search_popover;
    GtkPopover* omnibox_popover;
    GtkListBox* omnibox_list;

    OmniboxState* state;
    bool focus_within;
};

G_DEFINE_TYPE(OrionAddressEntry, orion_address_entry, GTK_TYPE_ENTRY)

static void
set_entry_text_silently(OrionAddressEntry* self, const std::string& text)
{
    if (!self->state) return;
    self->state->suppress_on_changed = true;
    gtk_editable_set_text(GTK_EDITABLE(self), text.c_str());
    self->state->suppress_on_changed = false;
}

static void
orion_address_entry_popdown(OrionAddressEntry* self)
{
    if (self->state) {
        self->state->generation++;
        g_clear_handle_id(&self->state->debounce_source_id, g_source_remove);
    }
    if (self->search_completion_popover) {
        gtk_popover_popdown(self->search_completion_popover);
    }
    if (self->search_popover) {
        gtk_popover_popdown(self->search_popover);
    }
    if (self->omnibox_popover && gtk_widget_get_visible(GTK_WIDGET(self->omnibox_popover))) {
        gtk_popover_popdown(self->omnibox_popover);
    }
    if (self->omnibox_list) {
        gtk_list_box_unselect_all(self->omnibox_list);
    }
}

static void
navigate_to_uri_and_unfocus(OrionAddressEntry* self, const std::string& raw_uri)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !ORION_IS_WINDOW(root)) return;
    OrionWindow* win = ORION_WINDOW(root);

    orion_address_entry_popdown(self);

    orion::Uri uri = orion::Uri::parse_user_input(raw_uri.c_str());
    if (!uri.uri().empty()) {
        set_entry_text_silently(self, is_internal_newtab_uri(uri.uri()) ? "" : uri.uri());
        g_object_set(win, "uri", uri.uri().c_str(), NULL);
    }
    focus_active_webpage(win);
}

static void
omnibox_clear_rows(OrionAddressEntry* self)
{
    if (!self->omnibox_list) return;
    GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(self->omnibox_list));
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_list_box_remove(self->omnibox_list, child);
        child = next;
    }
}

static GtkWidget*
build_omnibox_row(const OmniboxSuggestion& item)
{
    GtkWidget* row = gtk_list_box_row_new();
    gtk_widget_add_css_class(row, "orion-omnibox-row");

    GtkWidget* hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_start(hbox, 10);
    gtk_widget_set_margin_end(hbox, 10);
    gtk_widget_set_margin_top(hbox, 7);
    gtk_widget_set_margin_bottom(hbox, 7);

    GtkWidget* icon = gtk_image_new_from_icon_name(
        item.is_bookmark ? "ph-star-fill-symbolic" : "ph-globe-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 14);
    gtk_widget_add_css_class(icon, "orion-omnibox-icon");
    gtk_box_append(GTK_BOX(hbox), icon);

    GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(vbox, TRUE);

    std::string display_title = item.title.empty() ? strip_scheme_and_www(item.url) : item.title;
    GtkWidget* title_label = gtk_label_new(display_title.c_str());
    gtk_label_set_xalign(GTK_LABEL(title_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(title_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_single_line_mode(GTK_LABEL(title_label), TRUE);
    gtk_widget_add_css_class(title_label, "orion-omnibox-title");
    gtk_box_append(GTK_BOX(vbox), title_label);

    std::string display_url = strip_scheme_and_www(item.url);
    GtkWidget* url_label = gtk_label_new(display_url.c_str());
    gtk_label_set_xalign(GTK_LABEL(url_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(url_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_single_line_mode(GTK_LABEL(url_label), TRUE);
    gtk_widget_add_css_class(url_label, "orion-omnibox-url");
    gtk_box_append(GTK_BOX(vbox), url_label);

    gtk_box_append(GTK_BOX(hbox), vbox);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), hbox);
    return row;
}

static void
omnibox_present_suggestions(OrionAddressEntry* self, std::vector<OmniboxSuggestion> items)
{
    if (!self->focus_within || !self->state || !self->omnibox_popover || !self->omnibox_list) {
        return;
    }

    omnibox_clear_rows(self);
    self->state->suggestions = std::move(items);

    if (self->state->suggestions.empty()) {
        gtk_popover_popdown(self->omnibox_popover);
        return;
    }

    for (const auto& item : self->state->suggestions) {
        gtk_list_box_append(self->omnibox_list, build_omnibox_row(item));
    }
    gtk_list_box_unselect_all(self->omnibox_list);

    int entry_width = gtk_widget_get_width(GTK_WIDGET(self));
    int target_width = std::clamp(entry_width, 320, 920);
    gtk_widget_set_size_request(GTK_WIDGET(self->omnibox_list), target_width, -1);

    if (gtk_widget_get_native(GTK_WIDGET(self))) {
        gtk_popover_popup(self->omnibox_popover);
    }
}

static void
omnibox_run_query(OrionAddressEntry* self, const std::string& query_text, uint64_t generation)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !ORION_IS_WINDOW(root)) return;
    orion::ProfileId profile_id = orion_window_get_profile_id(ORION_WINDOW(root));
    if (profile_id == orion::ProfileId(0)) return;

    struct PendingResults {
        std::vector<orion::BookmarkDto> bookmarks;
        std::vector<orion::HistoryEntryDto> history;
        bool bookmarks_done = false;
        bool history_done = false;
    };

    auto pending = std::make_shared<PendingResults>();
    orion::gtk::WeakRefWrapper entry_weak(self);

    auto finish_if_ready = [entry_weak, pending, query_text, generation]() {
        if (!pending->bookmarks_done || !pending->history_done) return;
        auto strong = entry_weak.lock();
        if (!strong) return;
        OrionAddressEntry* entry = ORION_ADDRESS_ENTRY(strong.get());
        if (!entry->state || entry->state->generation != generation || !entry->focus_within) return;

        std::string query_lower = to_lower_ascii(query_text);
        std::vector<OmniboxSuggestion> merged;
        std::unordered_set<std::string> seen_urls;

        for (const auto& bm : pending->bookmarks) {
            if (bm.address.empty() || is_internal_newtab_uri(bm.address)) continue;
            if (!seen_urls.insert(bm.address).second) continue;
            OmniboxSuggestion s;
            s.title = bm.name;
            s.url = bm.address;
            s.is_bookmark = true;
            s.score = score_suggestion(query_lower, s.title, s.url, true);
            merged.push_back(std::move(s));
        }

        for (const auto& h : pending->history) {
            if (h.address.empty() || is_internal_newtab_uri(h.address)) continue;
            if (!seen_urls.insert(h.address).second) continue;
            OmniboxSuggestion s;
            s.title = h.website;
            s.url = h.address;
            s.is_bookmark = false;
            s.visited_at = h.visited_at.value;
            s.score = score_suggestion(query_lower, s.title, s.url, false);
            merged.push_back(std::move(s));
        }

        std::stable_sort(merged.begin(), merged.end(), [](const OmniboxSuggestion& a, const OmniboxSuggestion& b) {
            if (a.score != b.score) return a.score > b.score;
            return a.visited_at > b.visited_at;
        });

        constexpr size_t kMaxSuggestions = 8;
        if (merged.size() > kMaxSuggestions) {
            merged.resize(kMaxSuggestions);
        }

        omnibox_present_suggestions(entry, std::move(merged));
    };

    orion::GetBookmarksByQuery bm_query{
        .profile_id = profile_id,
        .search_filter = query_text,
    };
    global_core_api->get_bookmarks_by_query(bm_query, [pending, finish_if_ready](orion::GetBookmarksReply reply) {
        if (!reply.err) {
            pending->bookmarks = std::move(reply.bookmarks);
        }
        pending->bookmarks_done = true;
        finish_if_ready();
    });

    orion::GetHistoryEntryIdsQuery hist_query{
        .profile_id = profile_id,
        .visited_after = orion::UnixTimeUtc64(0),
        .visited_before = orion::UnixTimeUtc64(std::numeric_limits<int64_t>::max()),
        .search_filter = query_text,
    };
    global_core_api->get_history_entry_ids(hist_query, [pending, finish_if_ready](orion::GetHistoryEntryIdsReply reply) {
        if (reply.err || reply.ids.empty()) {
            pending->history_done = true;
            finish_if_ready();
            return;
        }

        constexpr size_t kMaxFetchIds = 48;
        std::vector<orion::HistoryEntryId> limited_ids = std::move(reply.ids);
        if (limited_ids.size() > kMaxFetchIds) {
            limited_ids.resize(kMaxFetchIds);
        }

        global_core_api->get_history_entries(limited_ids, [pending, finish_if_ready](orion::GetHistoryEntriesReply entries_reply) {
            if (!entries_reply.err) {
                pending->history = std::move(entries_reply.entries);
            }
            pending->history_done = true;
            finish_if_ready();
        });
    });
}

static void
on_omnibox_row_activated(GtkListBox* /*box*/, GtkListBoxRow* row, OrionAddressEntry* self)
{
    if (!row || !self->state) return;
    int idx = gtk_list_box_row_get_index(row);
    if (idx < 0 || static_cast<size_t>(idx) >= self->state->suggestions.size()) return;

    std::string url = self->state->suggestions[static_cast<size_t>(idx)].url;
    navigate_to_uri_and_unfocus(self, url);
}

static gboolean
on_key_pressed(GtkEventControllerKey* /*controller*/, guint keyval, guint /*keycode*/, GdkModifierType /*state*/, OrionAddressEntry* self)
{
    if (!self->state) return GDK_EVENT_PROPAGATE;

    bool popover_open = self->omnibox_popover &&
                        gtk_widget_get_visible(GTK_WIDGET(self->omnibox_popover)) &&
                        !self->state->suggestions.empty();

    if (keyval == GDK_KEY_Escape) {
        if (popover_open) {
            orion_address_entry_popdown(self);
            return GDK_EVENT_STOP;
        }
        GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
        if (root && ORION_IS_WINDOW(root)) {
            OrionWindow* win = ORION_WINDOW(root);
            set_entry_text_silently(self, display_uri_for_window(win));
            focus_active_webpage(win);
            return GDK_EVENT_STOP;
        }
        return GDK_EVENT_PROPAGATE;
    }

    if (popover_open && (keyval == GDK_KEY_Down || keyval == GDK_KEY_Up)) {
        int count = static_cast<int>(self->state->suggestions.size());
        GtkListBoxRow* selected = gtk_list_box_get_selected_row(self->omnibox_list);
        int cur = selected ? gtk_list_box_row_get_index(selected) : -1;
        int next = cur;
        if (keyval == GDK_KEY_Down) {
            next = (cur + 1 >= count) ? 0 : cur + 1;
        } else {
            next = (cur <= 0) ? count - 1 : cur - 1;
        }
        GtkListBoxRow* target = gtk_list_box_get_row_at_index(self->omnibox_list, next);
        if (target) {
            gtk_list_box_select_row(self->omnibox_list, target);
            const auto& chosen = self->state->suggestions[static_cast<size_t>(next)];
            set_entry_text_silently(self, chosen.url);
            gtk_editable_set_position(GTK_EDITABLE(self), -1);
        }
        return GDK_EVENT_STOP;
    }

    if (popover_open && (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter)) {
        GtkListBoxRow* selected = gtk_list_box_get_selected_row(self->omnibox_list);
        if (selected) {
            int idx = gtk_list_box_row_get_index(selected);
            if (idx >= 0 && static_cast<size_t>(idx) < self->state->suggestions.size()) {
                std::string url = self->state->suggestions[static_cast<size_t>(idx)].url;
                navigate_to_uri_and_unfocus(self, url);
                return GDK_EVENT_STOP;
            }
        }
    }

    return GDK_EVENT_PROPAGATE;
}

static void
on_pointer_pressed(GtkGestureClick* /*gesture*/, gint n_press, gdouble x, gdouble y, OrionAddressEntry* self)
{
    if (!self->state) return;
    self->state->pointer_pressed_inside = true;
    self->state->pointer_dragged = false;
    self->state->press_x = x;
    self->state->press_y = y;
    // Only select all on a simple single click that transitions the bar from unfocused -> focused.
    self->state->select_all_on_release = (!self->focus_within && n_press == 1);
}

static void
on_pointer_released(GtkGestureClick* /*gesture*/, gint n_press, gdouble x, gdouble y, OrionAddressEntry* self)
{
    if (!self->state) return;
    bool should_select = self->state->select_all_on_release &&
                         !self->state->pointer_dragged &&
                         n_press == 1 &&
                         self->focus_within;
    double dx = x - self->state->press_x;
    double dy = y - self->state->press_y;
    if ((dx * dx + dy * dy) > 25.0) {
        should_select = false;
    }

    self->state->pointer_pressed_inside = false;
    self->state->select_all_on_release = false;

    if (should_select && gtk_entry_get_text_length(GTK_ENTRY(self)) > 0) {
        g_idle_add_once([](gpointer data) {
            OrionAddressEntry* entry = ORION_ADDRESS_ENTRY(data);
            if (entry->focus_within && gtk_entry_get_text_length(GTK_ENTRY(entry)) > 0) {
                gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
            }
            g_object_unref(entry);
        }, g_object_ref(self));
    }
}

static void
on_pointer_motion(GtkEventControllerMotion* /*controller*/, gdouble x, gdouble y, OrionAddressEntry* self)
{
    if (!self->state || !self->state->pointer_pressed_inside) return;
    double dx = x - self->state->press_x;
    double dy = y - self->state->press_y;
    if ((dx * dx + dy * dy) > 16.0) {
        self->state->pointer_dragged = true;
    }
}

static void
select_all_when_focused(gpointer data)
{
    OrionAddressEntry* self = ORION_ADDRESS_ENTRY(data);
    if (self->focus_within && gtk_entry_get_text_length(GTK_ENTRY(self)) > 0) {
        gtk_editable_select_region(GTK_EDITABLE(self), 0, -1);
    }
    g_object_unref(self);
}

static void
on_focus_enter(GtkEventControllerFocus* /*controller*/, OrionAddressEntry* self)
{
    self->focus_within = true;

    // If focus was entered via keyboard (Ctrl+L, New Tab, etc.) rather than a pointer click,
    // immediately select all text so typing replaces it cleanly.
    if (!self->state || !self->state->pointer_pressed_inside) {
        g_idle_add_once(select_all_when_focused, g_object_ref(self));
    }
}

static void
on_focus_leave(GtkEventControllerFocus* /*controller*/, OrionAddressEntry* self)
{
    self->focus_within = false;
    if (self->state) {
        self->state->pointer_pressed_inside = false;
        self->state->select_all_on_release = false;
    }

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (root && ORION_IS_WINDOW(root)) {
        OrionWindow* win = ORION_WINDOW(root);
        set_entry_text_silently(self, display_uri_for_window(win));
    }

    orion_address_entry_popdown(self);
}

static void
on_changed(OrionAddressEntry* self, gpointer /*user_data*/)
{
    if (!self->state || self->state->suppress_on_changed) return;

    const gchar* raw = gtk_editable_get_text(GTK_EDITABLE(self));
    std::string text = raw ? raw : "";

    auto first = text.find_first_not_of(" \t\r\n");
    std::string trimmed = (first == std::string::npos) ? "" : text.substr(first);
    while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) {
        trimmed.pop_back();
    }

    self->state->generation++;
    g_clear_handle_id(&self->state->debounce_source_id, g_source_remove);

    if (!self->focus_within || trimmed.empty()) {
        if (self->omnibox_popover && gtk_widget_get_visible(GTK_WIDGET(self->omnibox_popover))) {
            gtk_popover_popdown(self->omnibox_popover);
        }
        return;
    }

    uint64_t gen = self->state->generation;
    struct DebounceData {
        OrionAddressEntry* entry;
        std::string query;
        uint64_t generation;
    };
    auto* data = new DebounceData{ORION_ADDRESS_ENTRY(g_object_ref(self)), std::move(trimmed), gen};
    self->state->debounce_source_id = g_timeout_add(55, [](gpointer user_data) -> gboolean {
        auto* d = static_cast<DebounceData*>(user_data);
        OrionAddressEntry* entry = d->entry;
        if (entry->state) {
            entry->state->debounce_source_id = 0;
            if (entry->state->generation == d->generation && entry->focus_within) {
                omnibox_run_query(entry, d->query, d->generation);
            }
        }
        g_object_unref(entry);
        delete d;
        return G_SOURCE_REMOVE;
    }, data);
}

static void
on_activate(OrionAddressEntry* self, gpointer /*user_data*/)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !ORION_IS_WINDOW(root)) return;
    OrionWindow* win = ORION_WINDOW(root);

    orion_address_entry_popdown(self);

    const gchar* raw = gtk_editable_get_text(GTK_EDITABLE(self));
    std::string user_input = raw ? raw : "";

    auto first = user_input.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return;
    }
    auto last = user_input.find_last_not_of(" \t\r\n");
    user_input = user_input.substr(first, last - first + 1);

    orion::log_debug("orion_address_entry: on_activate: is_probably_url=%d user_input=%s",
        orion::is_probably_url(user_input), user_input.c_str());

    if (orion::is_probably_url(user_input)) {
        orion::Uri uri = orion::Uri::parse_user_input(user_input.c_str());
        g_object_set(win, "uri", uri.uri().c_str(), NULL);
        focus_active_webpage(win);
        return;
    }

    // Treat as a search query
    orion::ProfileId profile_id = orion_window_get_profile_id(win);
    orion::gtk::WeakRefWrapper win_weak(win);

    global_core_api->get_setting(profile_id, orion::settings::search::search_engine,
        [user_input, win_weak, profile_id](orion::GetSettingReply<orion::settings::SearchEngine> reply) {
            VERIFY_LOG(reply.err);

            orion::settings::SearchEngine default_engine = reply.value;

            orion::MatchSearchEnginesQuery query{
                .query_string = user_input,
                .profile_id = profile_id,
            };

            global_core_api->match_search_engines(query,
                [default_engine, win_weak, user_input](orion::MatchSearchEnginesReply match_reply) {
                    VERIFY_LOG(match_reply.err);

                    auto win_strong = win_weak.lock();
                    if (!win_strong) return;
                    OrionWindow* w = ORION_WINDOW(win_strong.get());

                    if (match_reply.matches.empty()) {
                        if (default_engine == orion::settings::SearchEngine::none) {
                            AdwDialog* dialog = set_default_search_engine_dialog_new(w);
                            adw_dialog_present(dialog, GTK_WIDGET(w));
                            return;
                        }

                        orion::SearchEngineInfo info{};
                        VERIFY_LOG(orion::get_search_engine_info(default_engine, &info));

                        orion::Uri uri = orion::get_search_uri(info.search_uri_template, user_input);
                        g_object_set(w, "uri", uri.uri().c_str(), NULL);
                    } else {
                        const orion::SearchEngineMatch& match = match_reply.matches[0];
                        orion::Uri uri = orion::get_search_uri(match.search_url_template, match.search_query);
                        g_object_set(w, "uri", uri.uri().c_str(), NULL);
                    }
                });
        });

    focus_active_webpage(win);
}

OrionAddressEntry*
orion_address_entry_new(void)
{
    return ORION_ADDRESS_ENTRY(g_object_new(ORION_ADDRESS_ENTRY_TYPE, NULL));
}

void
orion_address_entry_focus_and_select(OrionAddressEntry* self)
{
    g_return_if_fail(ORION_IS_ADDRESS_ENTRY(self));
    if (self->state) {
        self->state->pointer_pressed_inside = false;
        self->state->select_all_on_release = false;
    }
    gtk_widget_grab_focus(GTK_WIDGET(self));
    if (gtk_entry_get_text_length(GTK_ENTRY(self)) > 0) {
        gtk_editable_select_region(GTK_EDITABLE(self), 0, -1);
    }
}

static void
orion_address_entry_dispose(GObject* object)
{
    OrionAddressEntry* self = ORION_ADDRESS_ENTRY(object);

    if (self->state) {
        g_clear_handle_id(&self->state->debounce_source_id, g_source_remove);
        delete self->state;
        self->state = nullptr;
    }

    g_clear_pointer(&self->search_completion_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->search_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->omnibox_popover, orion::gtk::widget_unparent_wrapper);
    self->omnibox_list = nullptr;

    G_OBJECT_CLASS(orion_address_entry_parent_class)->dispose(object);
}

static void
on_main_window_primary_pressed(MainWindow* win, gdouble x, gdouble y, OrionAddressEntry* entry)
{
    graphene_point_t win_point = {.x = static_cast<float>(x), .y = static_cast<float>(y)}, entry_point{};
    if (gtk_widget_compute_point(GTK_WIDGET(win), GTK_WIDGET(entry), &win_point, &entry_point)) {
        bool in_entry = gtk_widget_contains(GTK_WIDGET(entry), entry_point.x, entry_point.y);
        bool in_popover = false;
        if (entry->omnibox_popover && gtk_widget_get_visible(GTK_WIDGET(entry->omnibox_popover))) {
            graphene_point_t pop_point{};
            if (gtk_widget_compute_point(GTK_WIDGET(win), GTK_WIDGET(entry->omnibox_popover), &win_point, &pop_point)) {
                in_popover = gtk_widget_contains(GTK_WIDGET(entry->omnibox_popover), pop_point.x, pop_point.y);
            }
        }
        if (!in_entry && !in_popover) {
            orion_address_entry_popdown(entry);
        }
    }
}

static void
on_main_window_notify_active(MainWindow* win, GParamSpec* /*pspec*/, OrionAddressEntry* entry)
{
    if (!gtk_window_is_active(GTK_WINDOW(win))) {
        orion_address_entry_popdown(entry);
    }
}

static void
orion_address_entry_root(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(orion_address_entry_parent_class)->root(widget);

    OrionAddressEntry* self = ORION_ADDRESS_ENTRY(widget);
    GtkRoot* root = gtk_widget_get_root(widget);
    if (root && MAIN_IS_WINDOW(root)) {
        MainWindow* win = MAIN_WINDOW(root);
        g_signal_connect_object(win, "primary-pressed", G_CALLBACK(on_main_window_primary_pressed), self, G_CONNECT_DEFAULT);
        g_signal_connect_object(win, "notify::is-active", G_CALLBACK(on_main_window_notify_active), self, G_CONNECT_DEFAULT);
    }
}

static void
on_root_uri_notify(gpointer data)
{
    OrionAddressEntry* self = ORION_ADDRESS_ENTRY(data);
    if (!self->focus_within) {
        GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
        if (!root || !ORION_IS_WINDOW(root)) return;
        OrionWindow* win = ORION_WINDOW(root);
        set_entry_text_silently(self, display_uri_for_window(win));
    }
}

static void
orion_address_entry_init(OrionAddressEntry* self)
{
    gtk_widget_set_name(GTK_WIDGET(self), "address-entry");
    self->state = new OmniboxState();

    self->search_completion_popover = search_completion_popover_new();
    self->search_popover = search_popover_new();

    gtk_widget_set_parent(GTK_WIDGET(self->search_completion_popover), GTK_WIDGET(self));
    gtk_widget_set_parent(GTK_WIDGET(self->search_popover), GTK_WIDGET(self));
    gtk_widget_set_focusable(GTK_WIDGET(self->search_completion_popover), FALSE);
    gtk_widget_set_focusable(GTK_WIDGET(self->search_popover), FALSE);
    gtk_popover_set_autohide(self->search_completion_popover, FALSE);
    gtk_popover_set_autohide(self->search_popover, FALSE);

    // Chrome-style omnibox suggestion popover
    self->omnibox_popover = GTK_POPOVER(gtk_popover_new());
    gtk_popover_set_has_arrow(self->omnibox_popover, FALSE);
    gtk_popover_set_position(self->omnibox_popover, GTK_POS_BOTTOM);
    gtk_popover_set_autohide(self->omnibox_popover, FALSE);
    gtk_widget_set_focusable(GTK_WIDGET(self->omnibox_popover), FALSE);
    gtk_widget_add_css_class(GTK_WIDGET(self->omnibox_popover), "orion-omnibox-popover");

    self->omnibox_list = GTK_LIST_BOX(gtk_list_box_new());
    gtk_list_box_set_selection_mode(self->omnibox_list, GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(self->omnibox_list, TRUE);
    gtk_widget_set_focusable(GTK_WIDGET(self->omnibox_list), FALSE);
    gtk_widget_add_css_class(GTK_WIDGET(self->omnibox_list), "orion-omnibox-list");
    g_signal_connect(self->omnibox_list, "row-activated", G_CALLBACK(on_omnibox_row_activated), self);

    gtk_popover_set_child(self->omnibox_popover, GTK_WIDGET(self->omnibox_list));
    gtk_widget_set_parent(GTK_WIDGET(self->omnibox_popover), GTK_WIDGET(self));

    // Focus controller
    GtkEventController* focus_controller = gtk_event_controller_focus_new();
    g_signal_connect(focus_controller, "enter", G_CALLBACK(on_focus_enter), self);
    g_signal_connect(focus_controller, "leave", G_CALLBACK(on_focus_leave), self);
    gtk_widget_add_controller(GTK_WIDGET(self), focus_controller);

    // Key controller (Capture phase so Up/Down/Escape/Return work before GtkEntry)
    GtkEventController* key_controller = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_controller, GTK_PHASE_CAPTURE);
    g_signal_connect(key_controller, "key-pressed", G_CALLBACK(on_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), key_controller);

    // Pointer click + motion tracking so initial click selects all without clobbering drag-select
    GtkGesture* click_gesture = gtk_gesture_click_new();
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click_gesture), GTK_PHASE_CAPTURE);
    g_signal_connect(click_gesture, "pressed", G_CALLBACK(on_pointer_pressed), self);
    g_signal_connect(click_gesture, "released", G_CALLBACK(on_pointer_released), self);
    gtk_widget_add_controller(GTK_WIDGET(self), GTK_EVENT_CONTROLLER(click_gesture));

    GtkEventController* motion_controller = gtk_event_controller_motion_new();
    g_signal_connect(motion_controller, "motion", G_CALLBACK(on_pointer_motion), self);
    gtk_widget_add_controller(GTK_WIDGET(self), motion_controller);

    g_signal_connect(self, "changed", G_CALLBACK(on_changed), NULL);
    g_signal_connect(self, "activate", G_CALLBACK(on_activate), NULL);

    GtkExpression* root_expression = gtk_property_expression_new(GTK_TYPE_WIDGET, NULL, "root");
    GtkExpression* uri_expression = gtk_property_expression_new(ORION_TYPE_WINDOW, root_expression, "uri");
    gtk_expression_watch(uri_expression, self, on_root_uri_notify, self, NULL);
    gtk_expression_unref(uri_expression);
}

static void
orion_address_entry_class_init(OrionAddressEntryClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = orion_address_entry_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->root = orion_address_entry_root;
}
