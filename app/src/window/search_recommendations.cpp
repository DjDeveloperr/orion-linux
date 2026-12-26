#define ENABLE_VERBOSE_LOGS 0

#include <gtk/gtk.h>
#include <adwaita.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <common/src/defer.h>
#include <common/src/log.h>
#include <common/src/uri.h>
#include <core/settings.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "search_recommendations.h"
#include "start_page_settings_popover.h"
#include "util/design_util.h"
#include "util/favorites_util.h"
#include "util/favicon_util.h"
#include "util/ref_util.h"
#include "util/search_engines.h"
#include "util/variant_util.h"
#include "window/main_window/orion_window_iface.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

namespace {

struct StartPageState {
    bool show_clock = false;
    bool show_search_bar = false;
    bool show_favorites = true;
    bool show_frequently_visited = true;
    bool show_reading_list = false;
    bool show_privacy_summary = false;
    orion::settings::StartPageBackgroundStyle background_style = orion::settings::StartPageBackgroundStyle::solid;
    std::string background_image_path;
    int64_t background_blur = 0;
    int64_t background_dim = 35;
    orion::settings::StartPageSpacing spacing = orion::settings::StartPageSpacing::comfortable;
    orion::settings::StartPageTileSize tile_size = orion::settings::StartPageTileSize::medium;
    int64_t favorites_columns = 6;
    orion::settings::StartPageAlignment vertical_alignment = orion::settings::StartPageAlignment::centered;
    orion::settings::SearchEngine search_engine = orion::settings::SearchEngine::kagi;
    bool content_blockers_enabled = true;
    bool tracking_prevention_enabled = true;
};

struct CppData {
    orion::ProfileId profile_id{0};
    orion::BookmarkFolderId favorites_folder_id{0};
    StartPageState state;
    std::string instance_css_class;
    std::string loaded_bg_image_path;
    bool has_favorites = false;
    bool has_top_sites = false;

    orion::ObserverId settings_observer{};
    orion::ObserverId bookmarks_observer{};
    orion::ObserverId history_observer{};
    orion::ObserverId reading_list_observer{};

    uint64_t favorites_gen = 0;
    uint64_t top_sites_gen = 0;
    uint64_t reading_list_gen = 0;
    uint64_t privacy_gen = 0;
};

std::atomic<uint64_t> g_instance_counter{0};
// Keep Reading List and Privacy Report off by default (without modifying core/settings.h)
// so new tabs stay minimal and avoid reading-list DB & WebKit ITP queries unless explicitly opted in.
std::set<orion::ProfileId> g_reading_list_explicit_profiles;
std::set<orion::ProfileId> g_privacy_summary_explicit_profiles;

const char*
search_engine_display_name(orion::settings::SearchEngine engine)
{
    switch (engine) {
        case orion::settings::SearchEngine::kagi:       return "Kagi";
        case orion::settings::SearchEngine::google:     return "Google";
        case orion::settings::SearchEngine::bing:       return "Bing";
        case orion::settings::SearchEngine::yandex:     return "Yandex";
        case orion::settings::SearchEngine::duckduckgo: return "DuckDuckGo";
        case orion::settings::SearchEngine::startpage:  return "Startpage";
        case orion::settings::SearchEngine::brave:      return "Brave";
        case orion::settings::SearchEngine::ecosia:     return "Ecosia";
        case orion::settings::SearchEngine::yahoo:      return "Yahoo";
        case orion::settings::SearchEngine::baidu:      return "Baidu";
        case orion::settings::SearchEngine::qwant:      return "Qwant";
        case orion::settings::SearchEngine::mojeek:     return "Mojeek";
        case orion::settings::SearchEngine::you_com:    return "You.com";
        default:                                        return "Search";
    }
}

std::string
trim_whitespace(std::string_view input)
{
    size_t start = input.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) return "";
    size_t end = input.find_last_not_of(" \t\r\n");
    return std::string(input.substr(start, end - start + 1));
}

bool
looks_like_direct_url(const std::string& trimmed)
{
    if (trimmed.empty()) return false;
    if (trimmed.find("://") != std::string::npos) return true;
    if (trimmed.rfind("about:", 0) == 0 || trimmed.rfind("orion:", 0) == 0 || trimmed.rfind("file:", 0) == 0) {
        return true;
    }
    if (trimmed.find(' ') != std::string::npos) return false;
    if (trimmed == "localhost" || trimmed.rfind("localhost:", 0) == 0 || trimmed.rfind("localhost/", 0) == 0) {
        return true;
    }
    auto dot = trimmed.find('.');
    return dot != std::string::npos && dot > 0 && dot + 1 < trimmed.size();
}

void
clear_flowbox(GtkFlowBox* box)
{
    while (GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(box))) {
        gtk_flow_box_remove(box, child);
    }
}

void
clear_box(GtkBox* box)
{
    while (GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(box))) {
        gtk_box_remove(box, child);
    }
}

int
icon_pixel_size_for_tile(orion::settings::StartPageTileSize sz)
{
    switch (sz) {
        case orion::settings::StartPageTileSize::small: return 24;
        case orion::settings::StartPageTileSize::large: return 36;
        case orion::settings::StartPageTileSize::medium:
        default: return 28;
    }
}

} // namespace

struct _SearchRecommendations
{
    GtkBox parent;

    GtkPicture* sp_bg_picture;
    GtkBox* sp_bg_scrim;
    GtkBox* sp_outer_box;
    GtkBox* sp_sections_box;
    GtkBox* private_browsing_info_box;
    GtkBox* clock_section;
    GtkLabel* clock_time_label;
    GtkLabel* clock_greeting_label;
    AdwClamp* search_section;
    GtkEntry* quick_search_entry;
    GtkLabel* search_engine_badge;
    GtkBox* favorites_section;
    GtkButton* add_favorite_button;
    GtkFlowBox* favorites_flowbox;
    GtkBox* frequently_visited_section;
    GtkFlowBox* top_sites_flowbox;
    GtkLabel* top_sites_empty_label;
    GtkBox* reading_list_section;
    GtkFlowBox* reading_list_flowbox;
    GtkLabel* reading_list_empty_label;
    GtkBox* privacy_section;
    GtkLabel* privacy_headline_label;
    GtkLabel* privacy_subtitle_label;
    GtkBox* privacy_chips_box;
    GtkLabel* privacy_blocker_badge;
    GtkLabel* privacy_itp_badge;
    GtkBox* overlay_box;

    GtkPopover* show_preferences_popover;
    GtkPopover* active_context_popover;
    GtkCssProvider* bg_css_provider;
    guint clock_timer_id;
    gboolean compact_popover_mode;
    gboolean observers_attached;

    CppData cpp_data;
};

G_DEFINE_TYPE(SearchRecommendations, search_recommendations, GTK_TYPE_BOX)

enum {
    LINK_CLICKED_SIGNAL,
    N_SIGNALS
};

static guint signals[N_SIGNALS] = {};

static void refresh_favorites(SearchRecommendations* self);
static void refresh_top_sites(SearchRecommendations* self);
static void refresh_reading_list(SearchRecommendations* self);
static void refresh_privacy_report(SearchRecommendations* self);
static void apply_layout_and_visibility(SearchRecommendations* self);
static void apply_background(SearchRecommendations* self);

static void
open_url_in_window(SearchRecommendations* self, const std::string& url, bool new_tab)
{
    if (url.empty()) return;
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !G_IS_ACTION_GROUP(root)) return;

    orion::gtk::VariantWrapper target(url);
    g_action_group_activate_action(
        G_ACTION_GROUP(root),
        new_tab ? "open-uri-in-new-tab" : "open-uri-in-current-tab",
        target.get()
    );
    g_signal_emit(self, signals[LINK_CLICKED_SIGNAL], 0);
}

static void
update_clock_display(SearchRecommendations* self)
{
    GDateTime* now = g_date_time_new_now_local();
    if (!now) return;
    defer([now] { g_date_time_unref(now); });

    char* time_str = g_date_time_format(now, "%H:%M");
    if (time_str) {
        gtk_label_set_label(self->clock_time_label, time_str);
        g_free(time_str);
    }

    int hour = g_date_time_get_hour(now);
    const char* greeting = _("Good evening");
    if (hour >= 5 && hour < 12) {
        greeting = _("Good morning");
    } else if (hour >= 12 && hour < 18) {
        greeting = _("Good afternoon");
    } else if (hour >= 18 && hour < 22) {
        greeting = _("Good evening");
    } else {
        greeting = _("Good night");
    }

    char* date_str = g_date_time_format(now, "%A, %b %-d");
    std::string full = date_str
        ? std::format("{} · {}", greeting, date_str)
        : std::string(greeting);
    if (date_str) g_free(date_str);

    gtk_label_set_label(self->clock_greeting_label, full.c_str());
}

static void
apply_background(SearchRecommendations* self)
{
    static constexpr const char* kBgClasses[] = {
        "sp-bg-solid",
        "sp-bg-grid",
        "sp-bg-noise",
        "sp-bg-gradient",
        "sp-bg-image",
    };
    for (const char* cls : kBgClasses) {
        gtk_widget_remove_css_class(GTK_WIDGET(self), cls);
    }

    if (self->compact_popover_mode) {
        gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-solid");
        gtk_widget_set_visible(GTK_WIDGET(self->sp_bg_picture), FALSE);
        gtk_widget_set_visible(GTK_WIDGET(self->sp_bg_scrim), FALSE);
        return;
    }

    const auto& st = self->cpp_data.state;
    bool show_image = false;

    switch (st.background_style) {
        case orion::settings::StartPageBackgroundStyle::subtle_grid:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-grid");
            break;
        case orion::settings::StartPageBackgroundStyle::subtle_noise:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-noise");
            break;
        case orion::settings::StartPageBackgroundStyle::subtle_gradient:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-gradient");
            break;
        case orion::settings::StartPageBackgroundStyle::custom_image:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-image");
            show_image = !st.background_image_path.empty();
            break;
        case orion::settings::StartPageBackgroundStyle::solid:
        case orion::settings::StartPageBackgroundStyle::not_set:
        default:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-bg-solid");
            break;
    }

    if (show_image) {
        if (self->cpp_data.loaded_bg_image_path != st.background_image_path) {
            GFile* file = g_file_new_for_path(st.background_image_path.c_str());
            GError* err = nullptr;
            GdkTexture* tex = gdk_texture_new_from_file(file, &err);
            g_object_unref(file);
            if (tex) {
                gtk_picture_set_paintable(self->sp_bg_picture, GDK_PAINTABLE(tex));
                g_object_unref(tex);
                self->cpp_data.loaded_bg_image_path = st.background_image_path;
            } else {
                if (err) {
                    orion::log_warning("StartPage: failed to load background image '%s': %s",
                        st.background_image_path.c_str(), err->message);
                    g_error_free(err);
                }
                gtk_picture_set_paintable(self->sp_bg_picture, nullptr);
                self->cpp_data.loaded_bg_image_path.clear();
                show_image = false;
            }
        }
    }

    gtk_widget_set_visible(GTK_WIDGET(self->sp_bg_picture), show_image);
    gtk_widget_set_visible(GTK_WIDGET(self->sp_bg_scrim), show_image);

    if (self->bg_css_provider && !self->cpp_data.instance_css_class.empty()) {
        int64_t blur = std::clamp<int64_t>(st.background_blur, 0, 24);
        int64_t dim = std::clamp<int64_t>(st.background_dim, 0, 85);
        double dim_alpha = static_cast<double>(dim) / 100.0;
        std::string css;
        if (show_image) {
            css = std::format(
                ".{0} .sp-bg-picture {{ filter: blur({1}px); }}\n"
                ".{0} .sp-bg-scrim {{ background-color: rgba(0, 0, 0, {2:.2f}); }}\n",
                self->cpp_data.instance_css_class,
                blur,
                dim_alpha
            );
        }
        gtk_css_provider_load_from_string(self->bg_css_provider, css.c_str());
    }
}

static void
apply_layout_and_visibility(SearchRecommendations* self)
{
    const auto& st = self->cpp_data.state;
    bool popover = self->compact_popover_mode;

    gtk_widget_set_visible(GTK_WIDGET(self->clock_section), !popover && st.show_clock);
    gtk_widget_set_visible(GTK_WIDGET(self->search_section), !popover && st.show_search_bar);
    gtk_widget_set_visible(
        GTK_WIDGET(self->favorites_section),
        st.show_favorites && (!popover || self->cpp_data.has_favorites)
    );
    gtk_widget_set_visible(
        GTK_WIDGET(self->frequently_visited_section),
        st.show_frequently_visited && self->cpp_data.has_top_sites
    );
    gtk_widget_set_visible(GTK_WIDGET(self->top_sites_empty_label), FALSE);
    gtk_widget_set_visible(GTK_WIDGET(self->reading_list_section), !popover && st.show_reading_list);
    gtk_widget_set_visible(GTK_WIDGET(self->privacy_section), !popover && st.show_privacy_summary);
    gtk_widget_set_visible(GTK_WIDGET(self->add_favorite_button), !popover);

    gtk_label_set_label(self->search_engine_badge, search_engine_display_name(st.search_engine));

    // Spacing
    gtk_widget_remove_css_class(GTK_WIDGET(self), "sp-compact");
    gtk_widget_remove_css_class(GTK_WIDGET(self), "sp-comfortable");
    bool compact = popover || st.spacing == orion::settings::StartPageSpacing::compact;
    gtk_widget_add_css_class(GTK_WIDGET(self), compact ? "sp-compact" : "sp-comfortable");

    // Tile size
    gtk_widget_remove_css_class(GTK_WIDGET(self), "sp-tile-sm");
    gtk_widget_remove_css_class(GTK_WIDGET(self), "sp-tile-md");
    gtk_widget_remove_css_class(GTK_WIDGET(self), "sp-tile-lg");
    switch (st.tile_size) {
        case orion::settings::StartPageTileSize::small:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-tile-sm");
            break;
        case orion::settings::StartPageTileSize::large:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-tile-lg");
            break;
        case orion::settings::StartPageTileSize::medium:
        default:
            gtk_widget_add_css_class(GTK_WIDGET(self), "sp-tile-md");
            break;
    }

    // Columns
    guint cols = static_cast<guint>(std::clamp<int64_t>(st.favorites_columns, 4, 8));
    if (popover) cols = std::min<guint>(cols, 4);
    gtk_flow_box_set_max_children_per_line(self->favorites_flowbox, cols);
    gtk_flow_box_set_min_children_per_line(self->favorites_flowbox, std::min<guint>(cols, 3));
    gtk_flow_box_set_max_children_per_line(self->top_sites_flowbox, cols);
    gtk_flow_box_set_min_children_per_line(self->top_sites_flowbox, std::min<guint>(cols, 3));

    // Alignment
    bool top_aligned = popover || st.vertical_alignment == orion::settings::StartPageAlignment::top;
    gtk_widget_set_valign(GTK_WIDGET(self->sp_outer_box), top_aligned ? GTK_ALIGN_START : GTK_ALIGN_CENTER);

    apply_background(self);
}

//------------------------------------------------------------------------------
// Add / Edit Favorite Dialog
//------------------------------------------------------------------------------

struct FavoriteDialogData {
    orion::ProfileId profile_id;
    orion::BookmarkFolderId folder_id;
    std::optional<orion::BookmarkId> edit_bookmark_id;
    AdwDialog* dialog;
    GtkEntry* title_entry;
    GtkEntry* url_entry;
    GtkLabel* error_label;
};

static void
on_favorite_dialog_save(GtkWidget* widget, gpointer user_data)
{
    (void)widget;
    auto* data = static_cast<FavoriteDialogData*>(user_data);

    std::string title = trim_whitespace(gtk_editable_get_text(GTK_EDITABLE(data->title_entry)));
    std::string raw_url = trim_whitespace(gtk_editable_get_text(GTK_EDITABLE(data->url_entry)));

    if (raw_url.empty()) {
        gtk_label_set_label(data->error_label, _("Please enter a website URL."));
        gtk_widget_set_visible(GTK_WIDGET(data->error_label), TRUE);
        return;
    }

    std::string normalized = orion::Uri::parse_user_input(raw_url.c_str()).uri();
    if (!orion::design::is_web_url(normalized)) {
        gtk_label_set_label(data->error_label, _("Please enter a valid http:// or https:// address."));
        gtk_widget_set_visible(GTK_WIDGET(data->error_label), TRUE);
        return;
    }

    if (title.empty()) {
        title = orion::design::short_site_name(orion::design::host_of(normalized));
    }

    if (data->edit_bookmark_id.has_value()) {
        orion::UpdateBookmarkQuery query{};
        query.id = *data->edit_bookmark_id;
        query.name = title;
        query.address = normalized;
        query.update_name = true;
        query.update_address = true;
        global_core_api->update_bookmark(query, [](orion::Error err) { VERIFY_LOG(err); });
    } else if (data->folder_id != orion::BookmarkFolderId(0)) {
        orion::CreateBookmarkQuery query{};
        query.profile_id = data->profile_id;
        query.name = title;
        query.address = normalized;
        query.parent_folder_id = data->folder_id;
        global_core_api->create_bookmark(query, [](orion::CreateBookmarkReply reply) { VERIFY_LOG(reply.err); });
    } else {
        orion::favorites::add(data->profile_id, title, normalized);
    }

    adw_dialog_close(data->dialog);
}

static void
present_favorite_editor_dialog(
    SearchRecommendations* self,
    std::optional<orion::BookmarkId> edit_id,
    const std::string& initial_title,
    const std::string& initial_url)
{
    AdwDialog* dialog = adw_dialog_new();
    adw_dialog_set_title(dialog, edit_id.has_value() ? _("Edit Favorite") : _("Add Favorite"));
    adw_dialog_set_content_width(dialog, 380);

    GtkWidget* toolbar_view = adw_toolbar_view_new();
    GtkWidget* header = adw_header_bar_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header);

    GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(body, 20);
    gtk_widget_set_margin_end(body, 20);
    gtk_widget_set_margin_top(body, 14);
    gtk_widget_set_margin_bottom(body, 20);

    GtkWidget* title_label = gtk_label_new(_("Title"));
    gtk_widget_set_halign(title_label, GTK_ALIGN_START);
    gtk_widget_add_css_class(title_label, "caption");
    gtk_widget_add_css_class(title_label, "dim-label");

    GtkWidget* title_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(title_entry), _("e.g. GitHub"));
    gtk_editable_set_text(GTK_EDITABLE(title_entry), initial_title.c_str());

    GtkWidget* url_label = gtk_label_new(_("Address"));
    gtk_widget_set_halign(url_label, GTK_ALIGN_START);
    gtk_widget_add_css_class(url_label, "caption");
    gtk_widget_add_css_class(url_label, "dim-label");

    GtkWidget* url_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(url_entry), _("https://example.com"));
    gtk_editable_set_text(GTK_EDITABLE(url_entry), initial_url.c_str());

    GtkWidget* error_label = gtk_label_new("");
    gtk_widget_set_halign(error_label, GTK_ALIGN_START);
    gtk_widget_add_css_class(error_label, "error");
    gtk_widget_add_css_class(error_label, "caption");
    gtk_widget_set_visible(error_label, FALSE);

    GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    gtk_widget_set_margin_top(buttons, 6);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    GtkWidget* save_btn = cirrus_button_new(edit_id.has_value() ? _("Save") : _("Add Favorite"), CK_BUTTON_PRIMARY);
    gtk_widget_set_valign(cancel_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(save_btn, GTK_ALIGN_CENTER);

    gtk_box_append(GTK_BOX(buttons), cancel_btn);
    gtk_box_append(GTK_BOX(buttons), save_btn);

    gtk_box_append(GTK_BOX(body), title_label);
    gtk_box_append(GTK_BOX(body), title_entry);
    gtk_box_append(GTK_BOX(body), url_label);
    gtk_box_append(GTK_BOX(body), url_entry);
    gtk_box_append(GTK_BOX(body), error_label);
    gtk_box_append(GTK_BOX(body), buttons);

    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), body);
    adw_dialog_set_child(dialog, toolbar_view);

    auto* data = new FavoriteDialogData{
        .profile_id = self->cpp_data.profile_id,
        .folder_id = self->cpp_data.favorites_folder_id,
        .edit_bookmark_id = edit_id,
        .dialog = dialog,
        .title_entry = GTK_ENTRY(title_entry),
        .url_entry = GTK_ENTRY(url_entry),
        .error_label = GTK_LABEL(error_label),
    };
    g_object_set_data_full(G_OBJECT(dialog), "fav-dialog-data", data,
        [](gpointer p) { delete static_cast<FavoriteDialogData*>(p); });

    g_signal_connect_swapped(cancel_btn, "clicked", G_CALLBACK(adw_dialog_close), dialog);
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_favorite_dialog_save), data);
    g_signal_connect(url_entry, "activate", G_CALLBACK(on_favorite_dialog_save), data);
    g_signal_connect(title_entry, "activate", G_CALLBACK(on_favorite_dialog_save), data);
    g_signal_connect(url_entry, "changed", G_CALLBACK(+[](GtkEditable*, gpointer ud) {
        auto* d = static_cast<FavoriteDialogData*>(ud);
        if (gtk_widget_get_visible(GTK_WIDGET(d->error_label))) {
            gtk_widget_set_visible(GTK_WIDGET(d->error_label), FALSE);
        }
    }), data);

    adw_dialog_present(dialog, GTK_WIDGET(self));
    gtk_widget_grab_focus(initial_url.empty() ? url_entry : title_entry);
}

//------------------------------------------------------------------------------
// Tile Helpers (Favicon + Clean Letter Monogram + Context Menus)
//------------------------------------------------------------------------------

static GtkWidget*
build_site_icon_widget(SearchRecommendations* self, const std::string& title, const std::string& url, int pixel_size)
{
    GtkWidget* stack = gtk_stack_new();
    gtk_widget_set_halign(stack, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(stack, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(stack, TRUE);
    gtk_widget_set_vexpand(stack, TRUE);

    std::string initial = orion::design::badge_initial(title, url);
    GtkWidget* monogram = gtk_label_new(initial.c_str());
    gtk_widget_add_css_class(monogram, "sp-monogram");
    gtk_stack_add_named(GTK_STACK(stack), monogram, "monogram");

    GtkWidget* img = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(img), pixel_size);
    gtk_widget_add_css_class(img, "sp-favicon");
    gtk_stack_add_named(GTK_STACK(stack), img, "icon");
    gtk_stack_set_visible_child_name(GTK_STACK(stack), "monogram");

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (root && ORION_IS_WINDOW(root) && orion::design::is_web_url(url)) {
        orion::gtk::WeakRefWrapper stack_weak(stack);
        orion::gtk::WeakRefWrapper img_weak(img);
        orion::gtk::load_favicon_for_url(ORION_WINDOW(root), url,
            [stack_weak, img_weak](GIcon* icon) {
                if (!icon) return;
                auto s = stack_weak.lock();
                auto im = img_weak.lock();
                if (!s || !im) return;
                gtk_image_set_from_gicon(GTK_IMAGE(im.get()), icon);
                gtk_stack_set_visible_child_name(GTK_STACK(s.get()), "icon");
            }
        );
    }

    return stack;
}

static GtkWidget*
create_menu_row_button(const char* label, const char* icon_name, bool destructive = false)
{
    GtkWidget* btn = gtk_button_new();
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "sp-menu-item");
    if (destructive) gtk_widget_add_css_class(btn, "destructive-action");

    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    if (icon_name && *icon_name) {
        GtkWidget* ico = gtk_image_new_from_icon_name(icon_name);
        gtk_image_set_pixel_size(GTK_IMAGE(ico), 15);
        gtk_box_append(GTK_BOX(row), ico);
    }
    GtkWidget* lbl = gtk_label_new(label);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(row), lbl);
    gtk_button_set_child(GTK_BUTTON(btn), row);
    return btn;
}

struct TileClickData {
    orion::gtk::WeakRefWrapper sr;
    std::string url;
    std::string title;
    orion::BookmarkId bookmark_id{0};
    orion::ReadingListEntryId reading_id{0};
    bool is_unread = false;
};

static void
on_tile_primary_clicked(GtkButton* btn, gpointer user_data)
{
    (void)btn;
    auto* data = static_cast<TileClickData*>(user_data);
    if (auto strong = data->sr.lock()) {
        open_url_in_window(SEARCH_RECOMMENDATIONS(strong.get()), data->url, false);
    }
}

static void
on_tile_middle_released(GtkGestureClick* gesture, gint n_press, gdouble x, gdouble y, gpointer user_data)
{
    (void)gesture;
    (void)n_press;
    (void)x;
    (void)y;
    auto* data = static_cast<TileClickData*>(user_data);
    if (auto strong = data->sr.lock()) {
        open_url_in_window(SEARCH_RECOMMENDATIONS(strong.get()), data->url, true);
    }
}

static void
dismiss_context_popover(SearchRecommendations* self)
{
    if (!self || !self->active_context_popover) return;
    GtkPopover* pop = self->active_context_popover;
    self->active_context_popover = nullptr;
    if (gtk_widget_get_parent(GTK_WIDGET(pop)) != nullptr) {
        gtk_widget_unparent(GTK_WIDGET(pop));
    }
}

static GtkPopover*
create_context_popover(SearchRecommendations* self, GtkWidget* anchor, GtkWidget* content)
{
    dismiss_context_popover(self);

    GtkWidget* popover = gtk_popover_new();
    gtk_widget_set_parent(popover, GTK_WIDGET(self));
    gtk_popover_set_has_arrow(GTK_POPOVER(popover), TRUE);
    gtk_popover_set_child(GTK_POPOVER(popover), content);

    graphene_point_t zero{};
    graphene_point_t pos{};
    if (gtk_widget_compute_point(anchor, GTK_WIDGET(self), &zero, &pos)) {
        GdkRectangle rect{
            .x = static_cast<int>(pos.x + gtk_widget_get_width(anchor) / 2),
            .y = static_cast<int>(pos.y + gtk_widget_get_height(anchor) / 2),
            .width = 1,
            .height = 1,
        };
        gtk_popover_set_pointing_to(GTK_POPOVER(popover), &rect);
    }

    self->active_context_popover = GTK_POPOVER(popover);

    orion::gtk::WeakRefWrapper sr_weak(self);
    auto* weak_box = new orion::gtk::WeakRefWrapper(std::move(sr_weak));
    g_signal_connect_data(
        popover,
        "closed",
        G_CALLBACK(+[](GtkPopover* pop, gpointer ud) {
            auto* w = static_cast<orion::gtk::WeakRefWrapper*>(ud);
            if (auto strong = w->lock()) {
                SearchRecommendations* sr = SEARCH_RECOMMENDATIONS(strong.get());
                if (sr->active_context_popover == pop) {
                    sr->active_context_popover = nullptr;
                }
            }
            if (gtk_widget_get_parent(GTK_WIDGET(pop)) != nullptr) {
                gtk_widget_unparent(GTK_WIDGET(pop));
            }
        }),
        weak_box,
        [](gpointer ud, GClosure*) { delete static_cast<orion::gtk::WeakRefWrapper*>(ud); },
        G_CONNECT_DEFAULT
    );

    return GTK_POPOVER(popover);
}

static void
show_favorite_context_popover(GtkWidget* anchor, TileClickData* data)
{
    auto strong = data->sr.lock();
    if (!strong) return;
    SearchRecommendations* sr = SEARCH_RECOMMENDATIONS(strong.get());

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_margin_start(box, 4);
    gtk_widget_set_margin_end(box, 4);
    gtk_widget_set_margin_top(box, 4);
    gtk_widget_set_margin_bottom(box, 4);

    GtkWidget* open_new_btn = create_menu_row_button(_("Open in New Tab"), "arrow1-top-right-symbolic");
    GtkWidget* edit_btn = create_menu_row_button(_("Edit Favorite…"), "document-edit-symbolic");
    GtkWidget* remove_btn = create_menu_row_button(_("Remove Favorite"), "cross-large-symbolic", true);

    gtk_box_append(GTK_BOX(box), open_new_btn);
    gtk_box_append(GTK_BOX(box), edit_btn);
    gtk_box_append(GTK_BOX(box), remove_btn);

    GtkPopover* popover = create_context_popover(sr, anchor, box);

    auto* menu_copy = new TileClickData(*data);
    g_object_set_data_full(G_OBJECT(popover), "tile-menu-data", menu_copy,
        [](gpointer p) { delete static_cast<TileClickData*>(p); });

    g_signal_connect(open_new_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d) {
            if (auto s = d->sr.lock()) {
                open_url_in_window(SEARCH_RECOMMENDATIONS(s.get()), d->url, true);
            }
        }
        gtk_popover_popdown(pop);
    }), popover);

    g_signal_connect(edit_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d) {
            if (auto s = d->sr.lock()) {
                SearchRecommendations* rec = SEARCH_RECOMMENDATIONS(s.get());
                std::string t = d->title;
                std::string u = d->url;
                orion::BookmarkId bid = d->bookmark_id;
                gtk_popover_popdown(pop);
                present_favorite_editor_dialog(rec, bid, t, u);
                return;
            }
        }
        gtk_popover_popdown(pop);
    }), popover);

    g_signal_connect(remove_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d && d->bookmark_id != orion::BookmarkId(0)) {
            global_core_api->delete_bookmarks({d->bookmark_id}, [](orion::Error err) { VERIFY_LOG(err); });
        }
        gtk_popover_popdown(pop);
    }), popover);

    gtk_popover_popup(popover);
}

static void
show_top_site_context_popover(GtkWidget* anchor, TileClickData* data)
{
    auto strong = data->sr.lock();
    if (!strong) return;
    SearchRecommendations* sr = SEARCH_RECOMMENDATIONS(strong.get());

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_margin_start(box, 4);
    gtk_widget_set_margin_end(box, 4);
    gtk_widget_set_margin_top(box, 4);
    gtk_widget_set_margin_bottom(box, 4);

    GtkWidget* open_new_btn = create_menu_row_button(_("Open in New Tab"), "arrow1-top-right-symbolic");
    GtkWidget* add_fav_btn = create_menu_row_button(_("Add to Favorites"), "star-outline-thick-symbolic");

    gtk_box_append(GTK_BOX(box), open_new_btn);
    gtk_box_append(GTK_BOX(box), add_fav_btn);

    GtkPopover* popover = create_context_popover(sr, anchor, box);

    auto* menu_copy = new TileClickData(*data);
    g_object_set_data_full(G_OBJECT(popover), "tile-menu-data", menu_copy,
        [](gpointer p) { delete static_cast<TileClickData*>(p); });

    g_signal_connect(open_new_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d) {
            if (auto s = d->sr.lock()) {
                open_url_in_window(SEARCH_RECOMMENDATIONS(s.get()), d->url, true);
            }
        }
        gtk_popover_popdown(pop);
    }), popover);

    g_signal_connect(add_fav_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d) {
            if (auto s = d->sr.lock()) {
                SearchRecommendations* rec = SEARCH_RECOMMENDATIONS(s.get());
                orion::favorites::add(rec->cpp_data.profile_id, d->title, d->url);
            }
        }
        gtk_popover_popdown(pop);
    }), popover);

    gtk_popover_popup(popover);
}

static void
show_reading_item_context_popover(GtkWidget* anchor, TileClickData* data)
{
    auto strong = data->sr.lock();
    if (!strong) return;
    SearchRecommendations* sr = SEARCH_RECOMMENDATIONS(strong.get());

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_margin_start(box, 4);
    gtk_widget_set_margin_end(box, 4);
    gtk_widget_set_margin_top(box, 4);
    gtk_widget_set_margin_bottom(box, 4);

    GtkWidget* open_new_btn = create_menu_row_button(_("Open in New Tab"), "arrow1-top-right-symbolic");
    GtkWidget* toggle_read_btn = create_menu_row_button(
        data->is_unread ? _("Mark as Read") : _("Mark as Unread"),
        "check-plain-symbolic"
    );
    GtkWidget* remove_btn = create_menu_row_button(_("Remove from Reading List"), "cross-large-symbolic", true);

    gtk_box_append(GTK_BOX(box), open_new_btn);
    gtk_box_append(GTK_BOX(box), toggle_read_btn);
    gtk_box_append(GTK_BOX(box), remove_btn);

    GtkPopover* popover = create_context_popover(sr, anchor, box);

    auto* menu_copy = new TileClickData(*data);
    g_object_set_data_full(G_OBJECT(popover), "tile-menu-data", menu_copy,
        [](gpointer p) { delete static_cast<TileClickData*>(p); });

    g_signal_connect(open_new_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d) {
            if (auto s = d->sr.lock()) {
                open_url_in_window(SEARCH_RECOMMENDATIONS(s.get()), d->url, true);
            }
        }
        gtk_popover_popdown(pop);
    }), popover);

    g_signal_connect(toggle_read_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d && d->reading_id != orion::ReadingListEntryId(0)) {
            orion::UpdateReadingListEntryQuery q{};
            q.id = d->reading_id;
            q.is_unread = !d->is_unread;
            q.update_is_unread = true;
            global_core_api->update_reading_list_entry(q, [](orion::Error err) { VERIFY_LOG(err); });
        }
        gtk_popover_popdown(pop);
    }), popover);

    g_signal_connect(remove_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer ud) {
        GtkPopover* pop = GTK_POPOVER(ud);
        auto* d = static_cast<TileClickData*>(g_object_get_data(G_OBJECT(pop), "tile-menu-data"));
        if (d && d->reading_id != orion::ReadingListEntryId(0)) {
            global_core_api->delete_reading_list_entries({d->reading_id}, [](orion::Error err) { VERIFY_LOG(err); });
        }
        gtk_popover_popdown(pop);
    }), popover);

    gtk_popover_popup(popover);
}

static GtkWidget*
build_site_tile(
    SearchRecommendations* self,
    const std::string& title,
    const std::string& url,
    orion::BookmarkId bookmark_id,
    bool is_favorite,
    const std::string& tooltip)
{
    GtkWidget* btn = gtk_button_new();
    gtk_widget_set_focus_on_click(btn, FALSE);
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "sp-tile");
    gtk_widget_set_tooltip_text(btn, tooltip.empty() ? url.c_str() : tooltip.c_str());

    GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_halign(content, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(content, GTK_ALIGN_START);

    GtkWidget* icon_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_halign(icon_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(icon_box, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(icon_box, "sp-tile-icon-box");

    int px = icon_pixel_size_for_tile(self->cpp_data.state.tile_size);
    GtkWidget* icon_stack = build_site_icon_widget(self, title, url, px);
    gtk_box_append(GTK_BOX(icon_box), icon_stack);

    std::string display_title = title.empty()
        ? orion::design::short_site_name(orion::design::host_of(url))
        : title;
    GtkWidget* lbl = gtk_label_new(display_title.c_str());
    gtk_label_set_justify(GTK_LABEL(lbl), GTK_JUSTIFY_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(lbl), 14);
    gtk_label_set_lines(GTK_LABEL(lbl), 1);
    gtk_widget_set_halign(lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(lbl, "sp-tile-label");

    gtk_box_append(GTK_BOX(content), icon_box);
    gtk_box_append(GTK_BOX(content), lbl);
    gtk_button_set_child(GTK_BUTTON(btn), content);

    auto* data = new TileClickData{
        .sr = orion::gtk::WeakRefWrapper(self),
        .url = url,
        .title = display_title,
        .bookmark_id = bookmark_id,
    };
    g_object_set_data_full(G_OBJECT(btn), "sp-tile-data", data,
        [](gpointer p) { delete static_cast<TileClickData*>(p); });

    g_signal_connect(btn, "clicked", G_CALLBACK(on_tile_primary_clicked), data);

    GtkGesture* middle = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle), 2);
    g_signal_connect(middle, "released", G_CALLBACK(on_tile_middle_released), data);
    gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(middle));

    if (!self->compact_popover_mode) {
        GtkGesture* right = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right), 3);
        if (is_favorite) {
            g_signal_connect(right, "released", G_CALLBACK(+[](GtkGestureClick* g, gint, gdouble, gdouble, gpointer ud) {
                GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
                show_favorite_context_popover(w, static_cast<TileClickData*>(ud));
            }), data);
        } else {
            g_signal_connect(right, "released", G_CALLBACK(+[](GtkGestureClick* g, gint, gdouble, gdouble, gpointer ud) {
                GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
                show_top_site_context_popover(w, static_cast<TileClickData*>(ud));
            }), data);
        }
        gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(right));
    }

    return btn;
}

static GtkWidget*
build_add_favorite_tile(SearchRecommendations* self)
{
    GtkWidget* btn = gtk_button_new();
    gtk_widget_set_focus_on_click(btn, FALSE);
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_add_css_class(btn, "sp-tile");
    gtk_widget_add_css_class(btn, "sp-add-tile");
    gtk_widget_set_tooltip_text(btn, _("Add Favorite"));

    GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_halign(content, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(content, GTK_ALIGN_START);

    GtkWidget* icon_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_halign(icon_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(icon_box, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(icon_box, "sp-tile-icon-box");
    gtk_widget_add_css_class(icon_box, "sp-add-tile-icon-box");

    GtkWidget* plus_img = gtk_image_new_from_icon_name("ph-plus-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(plus_img), 22);
    gtk_widget_set_halign(plus_img, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(plus_img, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(plus_img, TRUE);
    gtk_widget_set_vexpand(plus_img, TRUE);
    gtk_box_append(GTK_BOX(icon_box), plus_img);

    GtkWidget* lbl = gtk_label_new(_("Add"));
    gtk_widget_set_halign(lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(lbl, "sp-tile-label");
    gtk_widget_add_css_class(lbl, "dim-label");

    gtk_box_append(GTK_BOX(content), icon_box);
    gtk_box_append(GTK_BOX(content), lbl);
    gtk_button_set_child(GTK_BUTTON(btn), content);

    g_signal_connect_swapped(btn, "clicked", G_CALLBACK(+[](SearchRecommendations* sr) {
        present_favorite_editor_dialog(sr, std::nullopt, "", "");
    }), self);

    return btn;
}

//------------------------------------------------------------------------------
// Data Loaders (Favorites, Frequently Visited, Reading List, Privacy Report)
//------------------------------------------------------------------------------

static void
refresh_favorites(SearchRecommendations* self)
{
    if (self->cpp_data.profile_id == orion::ProfileId(0)) return;
    if (!self->cpp_data.state.show_favorites) return;
    uint64_t gen = ++self->cpp_data.favorites_gen;
    orion::gtk::WeakRefWrapper weak(self);

    orion::favorites::load(self->cpp_data.profile_id,
        [weak, gen](orion::BookmarkFolderId folder_id, std::vector<orion::BookmarkDto> bookmarks) {
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (s->cpp_data.favorites_gen != gen) return;

            s->cpp_data.favorites_folder_id = folder_id;
            clear_flowbox(s->favorites_flowbox);

            size_t shown = 0;
            for (const auto& bm : bookmarks) {
                if (!orion::design::is_web_url(bm.address)) continue;
                std::string tip = std::format("{}\n{}", bm.name, orion::design::display_url(bm.address));
                GtkWidget* tile = build_site_tile(s, bm.name, bm.address, bm.id, true, tip);
                gtk_flow_box_append(s->favorites_flowbox, tile);
                ++shown;
            }

            s->cpp_data.has_favorites = (shown > 0);
            if (!s->compact_popover_mode) {
                gtk_flow_box_append(s->favorites_flowbox, build_add_favorite_tile(s));
            }
            gtk_widget_set_visible(
                GTK_WIDGET(s->favorites_section),
                s->cpp_data.state.show_favorites && (!s->compact_popover_mode || shown > 0)
            );
        }
    );
}

static void
refresh_top_sites(SearchRecommendations* self)
{
    if (self->cpp_data.profile_id == orion::ProfileId(0)) return;
    if (!self->cpp_data.state.show_frequently_visited) return;
    uint64_t gen = ++self->cpp_data.top_sites_gen;
    orion::gtk::WeakRefWrapper weak(self);

    orion::ProfileHistoryQuery query{};
    query.profile_id = self->cpp_data.profile_id;
    query.limit = 400;

    global_core_api->get_history_entries(query,
        [weak, gen](orion::GetHistoryEntriesReply reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (s->cpp_data.top_sites_gen != gen) return;

            struct HostAgg {
                std::string host;
                std::string best_url;
                std::string best_title;
                int64_t count = 0;
                int64_t latest_ts = 0;
            };

            std::map<std::string, HostAgg> by_host;
            for (const auto& entry : reply.entries) {
                if (!orion::design::is_web_url(entry.address)) continue;
                std::string host = orion::design::host_of(entry.address);
                if (host.empty()) continue;

                auto& agg = by_host[host];
                if (agg.host.empty()) {
                    agg.host = host;
                    agg.best_url = orion::design::site_root_of(entry.address);
                    if (agg.best_url.empty()) agg.best_url = entry.address;
                    agg.best_title = orion::design::short_site_name(host);
                }
                agg.count++;
                if (entry.visited_at.value > agg.latest_ts) {
                    agg.latest_ts = entry.visited_at.value;
                    if (!entry.website.empty() && entry.website.size() <= 40) {
                        agg.best_title = entry.website;
                    }
                }
            }

            std::vector<HostAgg> ranked;
            ranked.reserve(by_host.size());
            for (auto& [k, v] : by_host) {
                ranked.push_back(std::move(v));
            }
            std::sort(ranked.begin(), ranked.end(), [](const HostAgg& a, const HostAgg& b) {
                if (a.count != b.count) return a.count > b.count;
                return a.latest_ts > b.latest_ts;
            });

            clear_flowbox(s->top_sites_flowbox);
            size_t max_sites = static_cast<size_t>(std::clamp<int64_t>(s->cpp_data.state.favorites_columns, 4, 8));
            if (s->compact_popover_mode) max_sites = std::min<size_t>(max_sites, 4);

            size_t shown = 0;
            for (const auto& item : ranked) {
                if (shown >= max_sites) break;
                std::string name = orion::design::short_site_name(item.host);
                std::string tip = std::format("{} · {} visits", item.host, item.count);
                GtkWidget* tile = build_site_tile(s, name, item.best_url, orion::BookmarkId(0), false, tip);
                gtk_flow_box_append(s->top_sites_flowbox, tile);
                ++shown;
            }

            s->cpp_data.has_top_sites = (shown > 0);
            gtk_widget_set_visible(GTK_WIDGET(s->top_sites_empty_label), FALSE);
            gtk_widget_set_visible(GTK_WIDGET(s->top_sites_flowbox), shown > 0);
            gtk_widget_set_visible(
                GTK_WIDGET(s->frequently_visited_section),
                s->cpp_data.state.show_frequently_visited && shown > 0
            );
        }
    );
}

static void
refresh_reading_list(SearchRecommendations* self)
{
    if (self->cpp_data.profile_id == orion::ProfileId(0)) return;
    if (self->compact_popover_mode || !self->cpp_data.state.show_reading_list) return;
    uint64_t gen = ++self->cpp_data.reading_list_gen;
    orion::gtk::WeakRefWrapper weak(self);

    orion::GetReadingListEntryIdsQuery query{};
    query.profile_id = self->cpp_data.profile_id;

    global_core_api->get_reading_list_entries_by_query(query,
        [weak, gen](orion::GetReadingListEntriesReply reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (s->cpp_data.reading_list_gen != gen) return;

            auto entries = std::move(reply.entries);
            std::stable_sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
                if (a.is_unread != b.is_unread) return a.is_unread > b.is_unread;
                return a.added_on.value > b.added_on.value;
            });

            clear_flowbox(s->reading_list_flowbox);
            size_t shown = 0;
            for (const auto& entry : entries) {
                if (shown >= 6) break;
                if (entry.address.empty()) continue;

                GtkWidget* btn = gtk_button_new();
                gtk_widget_set_focus_on_click(btn, FALSE);
                gtk_widget_add_css_class(btn, "flat");
                gtk_widget_add_css_class(btn, "sp-reading-card");
                gtk_widget_set_hexpand(btn, TRUE);

                GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
                gtk_widget_set_hexpand(row, TRUE);

                GtkWidget* icon_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
                gtk_widget_set_valign(icon_wrap, GTK_ALIGN_CENTER);
                gtk_widget_set_halign(icon_wrap, GTK_ALIGN_CENTER);
                gtk_widget_add_css_class(icon_wrap, "sp-reading-icon-box");
                GtkWidget* ico = build_site_icon_widget(s, entry.title, entry.address, 20);
                gtk_box_append(GTK_BOX(icon_wrap), ico);

                GtkWidget* text_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
                gtk_widget_set_hexpand(text_col, TRUE);
                gtk_widget_set_valign(text_col, GTK_ALIGN_CENTER);

                std::string host = orion::design::host_of(entry.address);
                std::string title = entry.title.empty() ? orion::design::short_site_name(host) : entry.title;
                std::string tip = std::format("{}\n{}", title, orion::design::display_url(entry.address));
                gtk_widget_set_tooltip_text(btn, tip.c_str());

                GtkWidget* title_lbl = gtk_label_new(title.c_str());
                gtk_widget_set_halign(title_lbl, GTK_ALIGN_START);
                gtk_label_set_xalign(GTK_LABEL(title_lbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(title_lbl), PANGO_ELLIPSIZE_END);
                gtk_label_set_lines(GTK_LABEL(title_lbl), 1);
                gtk_widget_add_css_class(title_lbl, "sp-reading-title");

                GtkWidget* meta_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
                if (entry.is_unread) {
                    GtkWidget* dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
                    gtk_widget_set_valign(dot, GTK_ALIGN_CENTER);
                    gtk_widget_add_css_class(dot, "sp-unread-dot");
                    gtk_box_append(GTK_BOX(meta_row), dot);
                }
                GtkWidget* host_lbl = gtk_label_new(host.empty() ? entry.address.c_str() : host.c_str());
                gtk_widget_set_halign(host_lbl, GTK_ALIGN_START);
                gtk_label_set_xalign(GTK_LABEL(host_lbl), 0.0f);
                gtk_label_set_ellipsize(GTK_LABEL(host_lbl), PANGO_ELLIPSIZE_END);
                gtk_widget_add_css_class(host_lbl, "sp-reading-host");
                gtk_box_append(GTK_BOX(meta_row), host_lbl);

                gtk_box_append(GTK_BOX(text_col), title_lbl);
                gtk_box_append(GTK_BOX(text_col), meta_row);

                gtk_box_append(GTK_BOX(row), icon_wrap);
                gtk_box_append(GTK_BOX(row), text_col);
                gtk_button_set_child(GTK_BUTTON(btn), row);

                auto* data = new TileClickData{
                    .sr = orion::gtk::WeakRefWrapper(s),
                    .url = entry.address,
                    .title = title,
                    .reading_id = entry.id,
                    .is_unread = entry.is_unread,
                };
                g_object_set_data_full(G_OBJECT(btn), "sp-reading-data", data,
                    [](gpointer p) { delete static_cast<TileClickData*>(p); });

                g_signal_connect(btn, "clicked", G_CALLBACK(on_tile_primary_clicked), data);

                GtkGesture* middle = gtk_gesture_click_new();
                gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle), 2);
                g_signal_connect(middle, "released", G_CALLBACK(on_tile_middle_released), data);
                gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(middle));

                GtkGesture* right = gtk_gesture_click_new();
                gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right), 3);
                g_signal_connect(right, "released", G_CALLBACK(+[](GtkGestureClick* g, gint, gdouble, gdouble, gpointer ud) {
                    GtkWidget* w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
                    show_reading_item_context_popover(w, static_cast<TileClickData*>(ud));
                }), data);
                gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(right));

                gtk_flow_box_append(s->reading_list_flowbox, btn);
                ++shown;
            }

            gtk_widget_set_visible(GTK_WIDGET(s->reading_list_empty_label), shown == 0);
            gtk_widget_set_visible(GTK_WIDGET(s->reading_list_flowbox), shown > 0);
        }
    );
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
struct PrivacyItpRequest {
    orion::gtk::WeakRefWrapper sr;
    uint64_t gen;
};

static void
on_itp_summary_loaded(GObject* source, GAsyncResult* result, gpointer user_data)
{
    std::unique_ptr<PrivacyItpRequest> req(static_cast<PrivacyItpRequest*>(user_data));

    GError* err = nullptr;
    GList* summary = webkit_network_session_get_itp_summary_finish(
        WEBKIT_NETWORK_SESSION(source), result, &err);
    defer([summary] {
        g_list_free_full(summary, reinterpret_cast<GDestroyNotify>(webkit_itp_third_party_unref));
    });

    auto strong = req->sr.lock();
    if (!strong) {
        if (err) g_error_free(err);
        return;
    }
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(strong.get());
    if (self->cpp_data.privacy_gen != req->gen) {
        if (err) g_error_free(err);
        return;
    }
    if (err) {
        g_error_free(err);
        return;
    }

    std::set<std::string> tracker_domains;
    std::set<std::string> protected_sites;
    std::vector<std::pair<std::string, size_t>> ranked_trackers;

    for (GList* item = summary; item != nullptr; item = item->next) {
        auto* tp = static_cast<WebKitITPThirdParty*>(item->data);
        const char* tp_dom = webkit_itp_third_party_get_domain(tp);
        if (!tp_dom || !*tp_dom) continue;

        size_t site_hits = 0;
        for (GList* fp_it = webkit_itp_third_party_get_first_parties(tp); fp_it != nullptr; fp_it = fp_it->next) {
            auto* fp = static_cast<WebKitITPFirstParty*>(fp_it->data);
            if (webkit_itp_first_party_get_website_data_access_allowed(fp)) continue;
            const char* fp_dom = webkit_itp_first_party_get_domain(fp);
            if (fp_dom && *fp_dom) {
                protected_sites.insert(fp_dom);
                ++site_hits;
            }
        }

        if (site_hits > 0 && tracker_domains.insert(tp_dom).second) {
            ranked_trackers.emplace_back(tp_dom, site_hits);
        }
    }

    std::sort(ranked_trackers.begin(), ranked_trackers.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });

    clear_box(self->privacy_chips_box);

    if (tracker_domains.empty()) {
        gtk_label_set_label(
            self->privacy_headline_label,
            self->cpp_data.state.tracking_prevention_enabled
                ? _("Tracking Prevention Active")
                : _("Tracking Prevention Paused")
        );
        gtk_label_set_label(
            self->privacy_subtitle_label,
            self->cpp_data.state.tracking_prevention_enabled
                ? _("No cross-site trackers encountered in this session yet.")
                : _("Enable Tracking Prevention in Settings to block cross-site trackers.")
        );
        gtk_widget_set_visible(GTK_WIDGET(self->privacy_chips_box), FALSE);
        return;
    }

    std::string headline = std::format(
        "{} {} prevented",
        tracker_domains.size(),
        tracker_domains.size() == 1 ? "tracker" : "trackers"
    );
    std::string subtitle = std::format(
        "Blocked from profiling you across {} {}.",
        protected_sites.size(),
        protected_sites.size() == 1 ? "website" : "websites"
    );
    gtk_label_set_label(self->privacy_headline_label, headline.c_str());
    gtk_label_set_label(self->privacy_subtitle_label, subtitle.c_str());

    size_t chip_count = 0;
    for (const auto& [dom, hits] : ranked_trackers) {
        if (chip_count >= 4) break;
        GtkWidget* chip = gtk_label_new(dom.c_str());
        gtk_widget_add_css_class(chip, "sp-tracker-chip");
        gtk_box_append(self->privacy_chips_box, chip);
        ++chip_count;
    }
    gtk_widget_set_visible(GTK_WIDGET(self->privacy_chips_box), chip_count > 0);
}
#endif

static void
refresh_privacy_report(SearchRecommendations* self)
{
    if (self->compact_popover_mode || !self->cpp_data.state.show_privacy_summary) return;
    uint64_t gen = ++self->cpp_data.privacy_gen;

    gtk_label_set_label(
        self->privacy_blocker_badge,
        self->cpp_data.state.content_blockers_enabled
            ? _("Content Blockers: On")
            : _("Content Blockers: Off")
    );
    if (self->cpp_data.state.content_blockers_enabled) {
        gtk_widget_remove_css_class(GTK_WIDGET(self->privacy_blocker_badge), "dim-label");
    } else {
        gtk_widget_add_css_class(GTK_WIDGET(self->privacy_blocker_badge), "dim-label");
    }

    gtk_label_set_label(
        self->privacy_itp_badge,
        self->cpp_data.state.tracking_prevention_enabled
            ? _("Tracker Shield: On")
            : _("Tracker Shield: Off")
    );
    if (self->cpp_data.state.tracking_prevention_enabled) {
        gtk_widget_remove_css_class(GTK_WIDGET(self->privacy_itp_badge), "dim-label");
    } else {
        gtk_widget_add_css_class(GTK_WIDGET(self->privacy_itp_badge), "dim-label");
        gtk_label_set_label(self->privacy_headline_label, _("Tracking Prevention Paused"));
        gtk_label_set_label(
            self->privacy_subtitle_label,
            _("Enable Tracking Prevention in Settings to block cross-site trackers.")
        );
        clear_box(self->privacy_chips_box);
        gtk_widget_set_visible(GTK_WIDGET(self->privacy_chips_box), FALSE);
    }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !ORION_IS_WINDOW(root)) return;

    auto& factory = orion_window_get_webview_factory(ORION_WINDOW(root));
    WebKitNetworkSession* session = reinterpret_cast<WebKitNetworkSession*>(factory.network_session());
    if (!session) return;

    auto* req = new PrivacyItpRequest{
        .sr = orion::gtk::WeakRefWrapper(self),
        .gen = gen,
    };
    webkit_network_session_get_itp_summary(session, nullptr, on_itp_summary_loaded, req);
#else
    (void)gen;
#endif
}

//------------------------------------------------------------------------------
// Settings & Live Observers
//------------------------------------------------------------------------------

static void
load_privacy_settings_and_refresh(SearchRecommendations* self)
{
    orion::ProfileId profile_id = self->cpp_data.profile_id;
    if (profile_id == orion::ProfileId(0)) return;
    if (self->compact_popover_mode || !self->cpp_data.state.show_privacy_summary) return;

    orion::gtk::WeakRefWrapper weak(self);

    global_core_api->get_setting(profile_id, orion::settings::websites::content_blockers_setting_for_all_websites,
        [weak](orion::GetSettingReply<orion::settings::ContentBlockersWebsiteSetting> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.content_blockers_enabled =
                (reply.value != orion::settings::ContentBlockersWebsiteSetting::off);
            refresh_privacy_report(s);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::websites::tracking_prevention_setting_for_all_websites,
        [weak](orion::GetSettingReply<orion::settings::TrackingPreventionWebsiteSetting> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.tracking_prevention_enabled =
                (reply.value != orion::settings::TrackingPreventionWebsiteSetting::off);
            refresh_privacy_report(s);
        }
    );
}

static void
load_all_settings(SearchRecommendations* self)
{
    orion::ProfileId profile_id = self->cpp_data.profile_id;
    if (profile_id == orion::ProfileId(0)) return;
    orion::gtk::WeakRefWrapper weak(self);

    auto get_bool = [profile_id, weak](auto setting, bool StartPageState::* field, void (*on_enabled)(SearchRecommendations*) = nullptr) {
        global_core_api->get_setting(profile_id, setting, [weak, field, on_enabled](orion::GetSettingReply<bool> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            bool was_enabled = s->cpp_data.state.*field;
            s->cpp_data.state.*field = reply.value;
            apply_layout_and_visibility(s);
            if (!was_enabled && reply.value && on_enabled) {
                on_enabled(s);
            }
        });
    };

    get_bool(orion::settings::start_page::show_clock, &StartPageState::show_clock);
    get_bool(orion::settings::start_page::show_search_bar, &StartPageState::show_search_bar);
    get_bool(orion::settings::start_page::show_favorites, &StartPageState::show_favorites, refresh_favorites);
    get_bool(orion::settings::start_page::show_frequently_visited, &StartPageState::show_frequently_visited, refresh_top_sites);
    get_bool(orion::settings::start_page::show_reading_list, &StartPageState::show_reading_list, refresh_reading_list);
    get_bool(
        orion::settings::start_page::show_privacy_summary,
        &StartPageState::show_privacy_summary,
        load_privacy_settings_and_refresh
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::background_style,
        [weak](orion::GetSettingReply<orion::settings::StartPageBackgroundStyle> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.background_style = reply.value;
            apply_background(s);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::background_image_path,
        [weak](orion::GetSettingReply<std::string> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.background_image_path = reply.value;
            apply_background(s);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::background_blur,
        [weak](orion::GetSettingReply<int64_t> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.background_blur = reply.value;
            apply_background(s);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::background_dim,
        [weak](orion::GetSettingReply<int64_t> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.background_dim = reply.value;
            apply_background(s);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::spacing,
        [weak](orion::GetSettingReply<orion::settings::StartPageSpacing> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.spacing = reply.value;
            apply_layout_and_visibility(s);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::tile_size,
        [weak](orion::GetSettingReply<orion::settings::StartPageTileSize> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            bool changed = s->cpp_data.state.tile_size != reply.value;
            s->cpp_data.state.tile_size = reply.value;
            apply_layout_and_visibility(s);
            if (changed) {
                refresh_favorites(s);
                refresh_top_sites(s);
            }
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::favorites_columns,
        [weak](orion::GetSettingReply<int64_t> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            bool changed = s->cpp_data.state.favorites_columns != reply.value;
            s->cpp_data.state.favorites_columns = reply.value;
            apply_layout_and_visibility(s);
            if (changed) {
                refresh_top_sites(s);
            }
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::vertical_alignment,
        [weak](orion::GetSettingReply<orion::settings::StartPageAlignment> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.vertical_alignment = reply.value;
            apply_layout_and_visibility(s);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::search::search_engine,
        [weak](orion::GetSettingReply<orion::settings::SearchEngine> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            s->cpp_data.state.search_engine = reply.value;
            apply_layout_and_visibility(s);
        }
    );

    if (self->cpp_data.state.show_privacy_summary && !self->compact_popover_mode) {
        load_privacy_settings_and_refresh(self);
    }
}

static void
attach_observers(SearchRecommendations* self)
{
    if (self->observers_attached) return;
    self->observers_attached = TRUE;

    orion::gtk::WeakRefWrapper weak(self);

    self->cpp_data.settings_observer = global_core_api->settings_change().add_observer(
        [weak](const orion::SettingsChange& change) {
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            bool reload_sp = false;
            for (const auto& upd : change.updated) {
                if (upd.profile_id != s->cpp_data.profile_id) continue;
                if (upd.key == orion::settings::start_page::show_reading_list.key()) {
                    g_reading_list_explicit_profiles.insert(s->cpp_data.profile_id);
                }
                if (upd.key == orion::settings::start_page::show_privacy_summary.key()) {
                    g_privacy_summary_explicit_profiles.insert(s->cpp_data.profile_id);
                }
                if (upd.realm == "settings::start_page"
                    || upd.key == orion::settings::search::search_engine.key()
                    || upd.key == orion::settings::websites::content_blockers_setting_for_all_websites.key()
                    || upd.key == orion::settings::websites::tracking_prevention_setting_for_all_websites.key()) {
                    reload_sp = true;
                }
            }
            if (reload_sp) {
                load_all_settings(s);
            }
        }
    );

    self->cpp_data.bookmarks_observer = global_core_api->bookmarks_change().add_observer(
        [weak](const orion::BookmarksChange&) {
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (s->cpp_data.state.show_favorites) {
                refresh_favorites(s);
            }
        }
    );

    self->cpp_data.history_observer = global_core_api->history_entries_change().add_observer(
        [weak](const orion::HistoryEntriesChange&) {
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (s->cpp_data.state.show_frequently_visited) {
                refresh_top_sites(s);
            }
        }
    );

    self->cpp_data.reading_list_observer = global_core_api->reading_list_entries_change().add_observer(
        [weak](const orion::ReadingListEntriesChange&) {
            auto strong = weak.lock();
            if (!strong) return;
            SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
            if (!s->compact_popover_mode && s->cpp_data.state.show_reading_list) {
                refresh_reading_list(s);
            }
        }
    );
}

static void
detach_observers(SearchRecommendations* self)
{
    if (!self->observers_attached) return;
    self->observers_attached = FALSE;

    if (self->cpp_data.settings_observer.value) {
        global_core_api->settings_change().remove_observer(self->cpp_data.settings_observer);
        self->cpp_data.settings_observer = {};
    }
    if (self->cpp_data.bookmarks_observer.value) {
        global_core_api->bookmarks_change().remove_observer(self->cpp_data.bookmarks_observer);
        self->cpp_data.bookmarks_observer = {};
    }
    if (self->cpp_data.history_observer.value) {
        global_core_api->history_entries_change().remove_observer(self->cpp_data.history_observer);
        self->cpp_data.history_observer = {};
    }
    if (self->cpp_data.reading_list_observer.value) {
        global_core_api->reading_list_entries_change().remove_observer(self->cpp_data.reading_list_observer);
        self->cpp_data.reading_list_observer = {};
    }
}

//------------------------------------------------------------------------------
// Template Callbacks & Widget Lifecycle
//------------------------------------------------------------------------------

static void
on_quick_search_activate(GtkEntry* entry, gpointer user_data)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(user_data);
    std::string query = trim_whitespace(gtk_editable_get_text(GTK_EDITABLE(entry)));
    if (query.empty()) return;

    std::string target_uri;
    if (looks_like_direct_url(query)) {
        target_uri = orion::Uri::parse_user_input(query.c_str()).uri();
    } else {
        orion::SearchEngineInfo info{};
        if (!orion::get_search_engine_info(self->cpp_data.state.search_engine, &info)) {
            target_uri = orion::get_search_uri(info.search_uri_template, query).uri();
        } else {
            target_uri = orion::get_search_uri("https://kagi.com/search?q=%s", query).uri();
        }
    }

    gtk_editable_set_text(GTK_EDITABLE(entry), "");
    open_url_in_window(self, target_uri, false);
}

static void
on_add_favorite_clicked(GtkButton* button, gpointer user_data)
{
    (void)button;
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(user_data);
    present_favorite_editor_dialog(self, std::nullopt, "", "");
}

static void
on_show_preferences_popover_button_clicked(GtkButton* button, SearchRecommendations* sr)
{
    if (sr->show_preferences_popover == nullptr) {
        sr->show_preferences_popover = start_page_settings_popover_new();
        gtk_widget_set_parent(GTK_WIDGET(sr->show_preferences_popover), GTK_WIDGET(sr));
    }

    graphene_point_t zero{};
    graphene_point_t pos{};
    if (!gtk_widget_compute_point(GTK_WIDGET(button), GTK_WIDGET(sr), &zero, &pos)) {
        orion::log_warning("failed to compute position for start page settings popover");
    }

    GdkRectangle rect{
        .x = int(pos.x + gtk_widget_get_width(GTK_WIDGET(button)) / 2),
        .y = int(pos.y),
        .width = 1,
        .height = 1,
    };
    gtk_popover_set_pointing_to(sr->show_preferences_popover, &rect);
    gtk_popover_set_has_arrow(sr->show_preferences_popover, TRUE);
    gtk_popover_popup(sr->show_preferences_popover);
}

void
search_recommendations_hide_overlay(SearchRecommendations* self)
{
    self->compact_popover_mode = TRUE;
    gtk_widget_set_visible(GTK_WIDGET(self->overlay_box), FALSE);
    apply_layout_and_visibility(self);
}

static void
search_recommendations_root(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(search_recommendations_parent_class)->root(widget);

    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(widget);
    GtkRoot* root = gtk_widget_get_root(widget);
    if (!root || !ORION_IS_WINDOW(root)) {
        return;
    }

    OrionWindow* win = ORION_WINDOW(root);
    self->cpp_data.profile_id = orion_window_get_profile_id(win);
    orion::WindowId window_id = orion_window_get_window_id(win);
    orion::gtk::WeakRefWrapper self_weak(self);

    global_core_api->get_windows({window_id}, [window_id, self_weak](orion::GetWindowsReply reply) {
        VERIFY_LOG(reply.err);
        if (reply.windows.empty()) return;
        auto strong = self_weak.lock();
        if (!strong) return;
        SearchRecommendations* s = SEARCH_RECOMMENDATIONS(strong.get());
        gtk_widget_set_visible(GTK_WIDGET(s->private_browsing_info_box), reply.windows.at(0).is_private);
    });

    apply_layout_and_visibility(self);
    attach_observers(self);
    load_all_settings(self);
    refresh_favorites(self);
    refresh_top_sites(self);
    if (!self->compact_popover_mode && self->cpp_data.state.show_reading_list) {
        refresh_reading_list(self);
    }
    if (!self->compact_popover_mode && self->cpp_data.state.show_privacy_summary) {
        refresh_privacy_report(self);
    }
}

static gboolean
search_recommendations_grab_focus(GtkWidget* widget)
{
    (void)widget;
    // Never steal keyboard focus from #address-entry when a new tab opens.
    return FALSE;
}

static gboolean
search_recommendations_focus(GtkWidget* widget, GtkDirectionType direction)
{
    // Refuse automatic focus traversal from outside (e.g. tab switch / initial map)
    // so #address-entry keeps focus. Allow internal navigation once explicitly clicked.
    if (gtk_widget_get_focus_child(widget) == nullptr) {
        return FALSE;
    }
    return GTK_WIDGET_CLASS(search_recommendations_parent_class)->focus(widget, direction);
}

static void
search_recommendations_dispose(GObject* gobject)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(gobject);

    detach_observers(self);

    if (self->clock_timer_id) {
        g_source_remove(self->clock_timer_id);
        self->clock_timer_id = 0;
    }

    if (self->bg_css_provider) {
        if (GdkDisplay* display = gdk_display_get_default()) {
            gtk_style_context_remove_provider_for_display(display, GTK_STYLE_PROVIDER(self->bg_css_provider));
        }
        g_clear_object(&self->bg_css_provider);
    }

    dismiss_context_popover(self);

    if (self->show_preferences_popover) {
        gtk_widget_unparent(GTK_WIDGET(self->show_preferences_popover));
        self->show_preferences_popover = nullptr;
    }

    gtk_widget_dispose_template(GTK_WIDGET(gobject), SEARCH_RECOMMENDATIONS_TYPE);
    G_OBJECT_CLASS(search_recommendations_parent_class)->dispose(gobject);
}

static void
search_recommendations_finalize(GObject* gobject)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(gobject);
    std::destroy_at(&self->cpp_data);
    G_OBJECT_CLASS(search_recommendations_parent_class)->finalize(gobject);
}

SearchRecommendations*
search_recommendations_new()
{
    return SEARCH_RECOMMENDATIONS(g_object_new(SEARCH_RECOMMENDATIONS_TYPE, NULL));
}

static void
search_recommendations_init(SearchRecommendations* self)
{
    std::construct_at(&self->cpp_data);
    self->show_preferences_popover = nullptr;
    self->active_context_popover = nullptr;
    self->bg_css_provider = nullptr;
    self->clock_timer_id = 0;
    self->compact_popover_mode = FALSE;
    self->observers_attached = FALSE;

    gtk_widget_init_template(GTK_WIDGET(self));
    gtk_widget_set_focusable(GTK_WIDGET(self), FALSE);

    uint64_t id = ++g_instance_counter;
    self->cpp_data.instance_css_class = std::format("sp-inst-{}", id);
    gtk_widget_add_css_class(GTK_WIDGET(self), self->cpp_data.instance_css_class.c_str());

    if (GdkDisplay* display = gdk_display_get_default()) {
        self->bg_css_provider = gtk_css_provider_new();
        gtk_style_context_add_provider_for_display(
            display,
            GTK_STYLE_PROVIDER(self->bg_css_provider),
            GTK_STYLE_PROVIDER_PRIORITY_USER + 2
        );
    }

    apply_layout_and_visibility(self);
    update_clock_display(self);
}

static void
schedule_next_clock_tick(SearchRecommendations* self);

static gboolean
on_mapped_clock_tick(gpointer user_data)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(user_data);
    self->clock_timer_id = 0;
    if (!gtk_widget_get_mapped(GTK_WIDGET(self))) {
        return G_SOURCE_REMOVE;
    }
    update_clock_display(self);
    schedule_next_clock_tick(self);
    return G_SOURCE_REMOVE;
}

static void
schedule_next_clock_tick(SearchRecommendations* self)
{
    if (self->clock_timer_id != 0) {
        g_source_remove(self->clock_timer_id);
        self->clock_timer_id = 0;
    }
    if (!gtk_widget_get_mapped(GTK_WIDGET(self))) {
        return;
    }
    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_r(&now, &tm_now);
    const guint secs_to_next_min = static_cast<guint>(std::clamp(60 - tm_now.tm_sec, 1, 60));
    self->clock_timer_id = g_timeout_add_seconds(secs_to_next_min, on_mapped_clock_tick, self);
}

static void
search_recommendations_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(search_recommendations_parent_class)->map(widget);
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(widget);
    update_clock_display(self);
    schedule_next_clock_tick(self);
}

static void
search_recommendations_unmap(GtkWidget* widget)
{
    SearchRecommendations* self = SEARCH_RECOMMENDATIONS(widget);
    if (self->clock_timer_id != 0) {
        g_source_remove(self->clock_timer_id);
        self->clock_timer_id = 0;
    }
    GTK_WIDGET_CLASS(search_recommendations_parent_class)->unmap(widget);
}

static void
search_recommendations_class_init(SearchRecommendationsClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);

    G_OBJECT_CLASS(klass)->dispose = search_recommendations_dispose;
    G_OBJECT_CLASS(klass)->finalize = search_recommendations_finalize;
    widget_class->root = search_recommendations_root;
    widget_class->map = search_recommendations_map;
    widget_class->unmap = search_recommendations_unmap;
    widget_class->grab_focus = search_recommendations_grab_focus;
    widget_class->focus = search_recommendations_focus;

    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/search_recommendations.ui");

    gtk_widget_class_bind_template_callback(widget_class, on_show_preferences_popover_button_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_quick_search_activate);
    gtk_widget_class_bind_template_callback(widget_class, on_add_favorite_clicked);

    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, sp_bg_picture);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, sp_bg_scrim);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, sp_outer_box);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, sp_sections_box);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, private_browsing_info_box);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, clock_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, clock_time_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, clock_greeting_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, search_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, quick_search_entry);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, search_engine_badge);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, favorites_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, add_favorite_button);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, favorites_flowbox);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, frequently_visited_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, top_sites_flowbox);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, top_sites_empty_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, reading_list_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, reading_list_flowbox);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, reading_list_empty_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_section);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_headline_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_subtitle_label);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_chips_box);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_blocker_badge);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, privacy_itp_badge);
    gtk_widget_class_bind_template_child(widget_class, SearchRecommendations, overlay_box);

    signals[LINK_CLICKED_SIGNAL] = g_signal_new(
        "link-clicked",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_FIRST,
        0,
        nullptr,
        nullptr,
        nullptr,
        G_TYPE_NONE,
        0
    );
}
