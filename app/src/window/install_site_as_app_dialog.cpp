#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <sys/stat.h>

#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include <common/src/defer.h>
#include <common/src/log.h>
#include <common/src/uri.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "install_site_as_app_dialog.h"
#include "util/dialog_util.h"
#include "util/ref_util.h"
#include "window/main_window/main_window.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"

struct _InstallSiteAsAppDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* details_card_host;
    GtkBox* details_card_content;
    GtkBox* options_card_host;
    GtkBox* options_card_content;
    GtkBox* browse_button_host;
    GtkBox* location_button_host;
    GtkBox* footer_box;

    GtkImage* app_icon_image;
    GtkLabel* site_title_label;
    GtkLabel* site_url_label;
    GtkEntry* app_name_entry;
    GtkEntry* url_entry;
    GtkLabel* location_label;
    GtkLabel* error_label;
    CirrusButton* create_button;

    GdkTexture* icon_texture;
    gboolean populated;
};

G_DEFINE_TYPE(InstallSiteAsAppDialog, install_site_as_app_dialog, ADW_TYPE_DIALOG)

namespace {

std::string
trim_str(const std::string& s)
{
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

std::string
make_webapp_slug(const std::string& name, const std::string& url)
{
    std::string source = name.empty() ? url : name;
    std::string slug;
    slug.reserve(source.size());
    bool prev_dash = false;
    for (unsigned char ch : source) {
        if (std::isalnum(ch)) {
            slug.push_back(static_cast<char>(std::tolower(ch)));
            prev_dash = false;
        } else if (!slug.empty() && !prev_dash) {
            slug.push_back('-');
            prev_dash = true;
        }
    }
    while (!slug.empty() && slug.back() == '-') slug.pop_back();
    if (slug.size() > 48) {
        slug.resize(48);
        while (!slug.empty() && slug.back() == '-') slug.pop_back();
    }
    return slug.empty() ? "site" : slug;
}

std::string
sanitize_desktop_value(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\r' || c == '\n') out.push_back(' ');
        else out.push_back(c);
    }
    return out;
}

std::string
escape_desktop_exec_arg(const std::string& arg)
{
    std::string out;
    out.reserve(arg.size() + 8);
    out.push_back('"');
    for (char c : arg) {
        if (c == '"' || c == '`' || c == '$' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (c == '%') {
            out += "%%";
        } else if (c == '\r' || c == '\n') {
            continue;
        } else {
            out.push_back(c);
        }
    }
    out.push_back('"');
    return out;
}

std::filesystem::path
applications_dir()
{
    const char* data_dir = g_get_user_data_dir();
    if (data_dir && *data_dir) {
        return std::filesystem::path(data_dir) / "applications";
    }
    const char* home = g_get_home_dir();
    return std::filesystem::path(home ? home : ".") / ".local/share/applications";
}

std::filesystem::path
hicolor_icons_128_dir()
{
    const char* data_dir = g_get_user_data_dir();
    if (data_dir && *data_dir) {
        return std::filesystem::path(data_dir) / "icons/hicolor/128x128/apps";
    }
    const char* home = g_get_home_dir();
    return std::filesystem::path(home ? home : ".") / ".local/share/icons/hicolor/128x128/apps";
}

void
run_helper_async(std::vector<std::string> args)
{
    if (args.empty()) return;
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (std::string& s : args) argv.push_back(s.data());
    argv.push_back(nullptr);

    GError* err = nullptr;
    g_spawn_async(
        nullptr,
        argv.data(),
        nullptr,
        static_cast<GSpawnFlags>(
            G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
        nullptr,
        nullptr,
        nullptr,
        &err);
    if (err) {
        // Tool not installed is non-fatal (e.g., update-desktop-database optional)
        orion::log_debug("InstallSiteAsApp: helper '%s' skipped: %s", args[0].c_str(), err->message);
        g_error_free(err);
    }
}

} // namespace

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child, int pad_v, int pad_h)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), pad_v, pad_h, pad_v, pad_h);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

AdwDialog*
install_site_as_app_dialog_new()
{
    auto* dialog = INSTALL_SITE_AS_APP_DIALOG(g_object_new(INSTALL_SITE_AS_APP_DIALOG_TYPE, NULL));
    if (dialog->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(dialog->chrome_card));
    }
    return ADW_DIALOG(dialog);
}

static void
update_install_button_state(InstallSiteAsAppDialog* self)
{
    std::string name = trim_str(gtk_editable_get_text(GTK_EDITABLE(self->app_name_entry)));
    std::string url = trim_str(gtk_editable_get_text(GTK_EDITABLE(self->url_entry)));
    gtk_label_set_text(self->site_title_label, name.empty() ? _("Web App") : name.c_str());
    gtk_label_set_text(self->site_url_label, url.c_str());
    gtk_widget_set_sensitive(GTK_WIDGET(self->create_button), !name.empty() && !url.empty());
}

static void
on_fields_changed(GtkEditable*, gpointer user_data)
{
    InstallSiteAsAppDialog* self = INSTALL_SITE_AS_APP_DIALOG(user_data);
    gtk_widget_set_visible(GTK_WIDGET(self->error_label), FALSE);
    update_install_button_state(self);
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_create_clicked(CirrusButton*, gpointer user_data)
{
    InstallSiteAsAppDialog* self = INSTALL_SITE_AS_APP_DIALOG(user_data);

    std::string name = trim_str(gtk_editable_get_text(GTK_EDITABLE(self->app_name_entry)));
    std::string url = trim_str(gtk_editable_get_text(GTK_EDITABLE(self->url_entry)));
    if (name.empty() || url.empty()) {
        gtk_label_set_text(self->error_label, _("Please enter both an app name and URL."));
        gtk_widget_set_visible(GTK_WIDGET(self->error_label), TRUE);
        return;
    }

    orion::Uri parsed_uri = orion::Uri::parse_strict(url.c_str());
    if (parsed_uri.scheme().empty()) {
        url = "https://" + url;
    }

    std::string slug = make_webapp_slug(name, url);
    std::string app_slug = "cirrus-webapp-" + slug;

    std::filesystem::path apps_dir = applications_dir();
    std::filesystem::path icons_dir = hicolor_icons_128_dir();
    std::error_code ec;
    std::filesystem::create_directories(apps_dir, ec);
    if (ec) {
        std::string msg = std::format("Could not create {}: {}", apps_dir.string(), ec.message());
        gtk_label_set_text(self->error_label, msg.c_str());
        gtk_widget_set_visible(GTK_WIDGET(self->error_label), TRUE);
        return;
    }

    std::string icon_field = APPLICATION_ID;
    if (self->icon_texture) {
        std::error_code icon_ec;
        std::filesystem::create_directories(icons_dir, icon_ec);
        if (!icon_ec) {
            std::filesystem::path icon_path = icons_dir / (app_slug + ".png");
            if (gdk_texture_save_to_png(self->icon_texture, icon_path.c_str())) {
                icon_field = app_slug;
                orion::log_info("InstallSiteAsApp: saved icon to %s", icon_path.c_str());
            } else {
                orion::log_warning("InstallSiteAsApp: failed to save icon PNG to %s", icon_path.c_str());
            }
        }
    }

    std::filesystem::path desktop_path = apps_dir / (app_slug + ".desktop");
    std::ofstream ofs(desktop_path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        std::string msg = std::format("Failed to write {}", desktop_path.string());
        gtk_label_set_text(self->error_label, msg.c_str());
        gtk_widget_set_visible(GTK_WIDGET(self->error_label), TRUE);
        return;
    }

    std::string clean_name = sanitize_desktop_value(name);
    std::string clean_url = sanitize_desktop_value(url);
    std::string exec_url = escape_desktop_exec_arg(clean_url);

    ofs << "[Desktop Entry]\n"
        << "Version=1.0\n"
        << "Type=Application\n"
        << "Name=" << clean_name << "\n"
        << "Comment=Web app for " << clean_url << "\n"
        << "Exec=" << APPLICATION_COMMAND << " --new-window " << exec_url << "\n"
        << "Icon=" << icon_field << "\n"
        << "Terminal=false\n"
        << "Categories=Network;WebBrowser;\n"
        << "StartupNotify=true\n"
        << "StartupWMClass=" << app_slug << "\n";
    ofs.close();

    chmod(desktop_path.c_str(), 0644);
    orion::log_info("InstallSiteAsApp: created desktop entry at %s", desktop_path.c_str());

    run_helper_async({"update-desktop-database", apps_dir.string()});
    if (icon_field == app_slug) {
        std::filesystem::path hicolor_root = icons_dir.parent_path().parent_path();
        run_helper_async({"gtk-update-icon-cache", "-f", "-t", hicolor_root.string()});
    }

    adw_dialog_close(ADW_DIALOG(self));
}

static void
on_icon_file_chosen(GObject* source_object, GAsyncResult* res, gpointer user_data)
{
    auto* dialog_weak = static_cast<orion::gtk::WeakRefWrapper*>(user_data);
    defer([dialog_weak] { delete dialog_weak; });

    GError* err = nullptr;
    GFile* file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source_object), res, &err);
    if (err) {
        if (err->code != GTK_DIALOG_ERROR_DISMISSED) {
            orion::log_warning("InstallSiteAsApp: icon selection failed: %s", err->message);
        }
        g_error_free(err);
        return;
    }
    if (!file) return;
    defer([file] { g_object_unref(file); });

    auto dlg_strong = dialog_weak->lock();
    if (!dlg_strong) return;
    InstallSiteAsAppDialog* self = INSTALL_SITE_AS_APP_DIALOG(dlg_strong.get());

    GError* tex_err = nullptr;
    GdkTexture* texture = gdk_texture_new_from_file(file, &tex_err);
    if (tex_err || !texture) {
        orion::log_warning("InstallSiteAsApp: could not load icon image: %s",
            tex_err ? tex_err->message : "unknown error");
        if (tex_err) g_error_free(tex_err);
        return;
    }

    if (self->icon_texture) g_object_unref(self->icon_texture);
    self->icon_texture = texture; // takes ownership
    gtk_image_set_from_paintable(self->app_icon_image, GDK_PAINTABLE(self->icon_texture));
}

static void
on_app_icon_browse_clicked(CirrusButton*, gpointer user_data)
{
    InstallSiteAsAppDialog* self = INSTALL_SITE_AS_APP_DIALOG(user_data);
    GtkFileDialog* file_dialog = gtk_file_dialog_new();

    GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    GtkFileFilter* img_filter = gtk_file_filter_new();
    gtk_file_filter_set_name(img_filter, _("Image Files"));
    gtk_file_filter_add_mime_type(img_filter, "image/png");
    gtk_file_filter_add_mime_type(img_filter, "image/jpeg");
    gtk_file_filter_add_mime_type(img_filter, "image/webp");
    gtk_file_filter_add_mime_type(img_filter, "image/svg+xml");
    g_list_store_append(filters, img_filter);
    gtk_file_dialog_set_filters(file_dialog, G_LIST_MODEL(filters));
    gtk_file_dialog_set_default_filter(file_dialog, img_filter);
    g_object_unref(img_filter);
    g_object_unref(filters);

    gtk_file_dialog_open(
        file_dialog,
        orion::gtk::get_parent_window(GTK_WIDGET(self)),
        nullptr,
        on_icon_file_chosen,
        new orion::gtk::WeakRefWrapper(G_OBJECT(self)));
    g_object_unref(file_dialog);
}

static void
on_location_browse_clicked(CirrusButton*, gpointer user_data)
{
    std::filesystem::path dir = applications_dir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    GFile* folder = g_file_new_for_path(dir.c_str());
    GtkFileLauncher* launcher = gtk_file_launcher_new(folder);
    gtk_file_launcher_launch(launcher, orion::gtk::get_parent_window(GTK_WIDGET(user_data)), nullptr, nullptr, nullptr);
    g_object_unref(launcher);
    g_object_unref(folder);
}

static void
populate_from_current_tab(InstallSiteAsAppDialog* self)
{
    if (self->populated) return;
    self->populated = TRUE;

    std::filesystem::path apps_dir = applications_dir();
    gtk_label_set_text(self->location_label, apps_dir.c_str());

    MainWindow* win = orion::gtk::get_root_main_window(GTK_WIDGET(self));
    if (!win) {
        update_install_button_state(self);
        return;
    }

    OrionWebviewTabContent* content = main_window_get_current_tab_content(win);
    if (!content) {
        update_install_button_state(self);
        return;
    }

    std::string title = orion_webview_tab_content_get_title(content);
    std::string url = orion_webview_tab_content_get_uri(content).uri();

    if (title.empty() && !url.empty()) {
        orion::Uri parsed = orion::Uri::parse_strict(url.c_str());
        title = parsed.authority();
    }

    gtk_editable_set_text(GTK_EDITABLE(self->app_name_entry), title.c_str());
    gtk_editable_set_text(GTK_EDITABLE(self->url_entry), url.c_str());

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (WebKitWebView* wv = orion_webview_tab_content_get_webview(content)) {
        if (GdkTexture* favicon = webkit_web_view_get_favicon(wv)) {
            if (self->icon_texture) g_object_unref(self->icon_texture);
            self->icon_texture = GDK_TEXTURE(g_object_ref(favicon));
            gtk_image_set_from_paintable(self->app_icon_image, GDK_PAINTABLE(self->icon_texture));
        }
    }
#endif

    update_install_button_state(self);
}

static void
on_dialog_map(GtkWidget* widget, gpointer)
{
    populate_from_current_tab(INSTALL_SITE_AS_APP_DIALOG(widget));
}

static void
install_site_as_app_dialog_dispose(GObject* object)
{
    InstallSiteAsAppDialog* self = INSTALL_SITE_AS_APP_DIALOG(object);
    if (self->icon_texture) {
        g_object_unref(self->icon_texture);
        self->icon_texture = nullptr;
    }
    G_OBJECT_CLASS(install_site_as_app_dialog_parent_class)->dispose(object);
}

static void
install_site_as_app_dialog_init(InstallSiteAsAppDialog* self)
{
    self->icon_texture = nullptr;
    self->populated = FALSE;
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->details_card_host, GTK_WIDGET(self->details_card_content), 12, 14);
    wrap_in_section_card(self->options_card_host, GTK_WIDGET(self->options_card_content), 10, 14);

    // Options CirrusButtons
    GtkWidget* browse_btn = cirrus_button_new(_("Choose Image…"), CK_BUTTON_SECONDARY);
    g_signal_connect(browse_btn, "clicked", G_CALLBACK(on_app_icon_browse_clicked), self);
    gtk_box_append(self->browse_button_host, browse_btn);

    GtkWidget* location_btn = cirrus_button_new_icon("folder-open-symbolic", CK_BUTTON_ICON_CIRCLE);
    gtk_widget_set_tooltip_text(location_btn, _("Open Applications Folder"));
    g_signal_connect(location_btn, "clicked", G_CALLBACK(on_location_browse_clicked), self);
    gtk_box_append(self->location_button_host, location_btn);

    // Action footer CirrusButtons
    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* create_btn = cirrus_button_new(_("Install"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(create_btn, 96, -1);
    g_signal_connect(create_btn, "clicked", G_CALLBACK(on_create_clicked), self);
    self->create_button = CIRRUS_BUTTON(create_btn);
    gtk_box_append(self->footer_box, create_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Install Site as App"), body, 460, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "map", G_CALLBACK(on_dialog_map), nullptr);
}

static void
install_site_as_app_dialog_class_init(InstallSiteAsAppDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = install_site_as_app_dialog_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/install_site_as_app_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, details_card_host);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, details_card_content);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, options_card_host);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, options_card_content);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, browse_button_host);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, location_button_host);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, footer_box);

    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, app_icon_image);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, site_title_label);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, site_url_label);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, app_name_entry);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, url_entry);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, location_label);
    gtk_widget_class_bind_template_child(widget_class, InstallSiteAsAppDialog, error_label);

    gtk_widget_class_bind_template_callback(widget_class, on_fields_changed);
}
