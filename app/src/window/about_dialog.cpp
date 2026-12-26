#include <adwaita.h>
#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <sys/utsname.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "app.h"
#include "about_dialog.h"
#include "cirruskit/cirrus_controls.h"
#include "util/apple_silicon.h"
#include "util/webkit_util.h"

struct _AboutDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    CirrusButton* copy_button;
    std::string* system_info_text;
    guint copy_reset_timer_id;
};

G_DEFINE_TYPE(AboutDialog, about_dialog, ADW_TYPE_DIALOG)

namespace {

std::string
read_linux_cpu_model()
{
    FILE* fp = std::fopen("/proc/cpuinfo", "r");
    if (!fp) return {};

    char line[512] = {};
    std::string model;
    while (std::fgets(line, sizeof(line), fp)) {
        if (std::strncmp(line, "model name", 10) == 0 ||
            std::strncmp(line, "Model", 5) == 0) {
            const char* colon = std::strchr(line, ':');
            if (colon) {
                ++colon;
                while (*colon == ' ' || *colon == '\t') {
                    ++colon;
                }
                size_t len = std::strlen(colon);
                while (len > 0 && (colon[len - 1] == '\n' || colon[len - 1] == '\r' || colon[len - 1] == ' ')) {
                    --len;
                }
                if (len > 0) {
                    model.assign(colon, len);
                    break;
                }
            }
        }
    }
    std::fclose(fp);
    return model;
}

std::string
format_hardware_summary()
{
    const cirrus::apple_silicon::Profile& profile = cirrus::apple_silicon::detect_profile();
    std::string summary = cirrus::apple_silicon::format_summary(profile);
    if (!summary.empty()) {
        return summary;
    }

    std::string cpu = read_linux_cpu_model();
    struct utsname u{};
    if (cpu.empty()) {
        if (uname(&u) == 0 && u.machine[0] != '\0') {
            cpu = std::string(u.machine) + " Linux";
        } else {
            cpu = "Linux";
        }
    }

    std::string out = cpu;
    char buf[96];
    if (profile.total_cpus > 0) {
        std::snprintf(buf, sizeof(buf), " \xC2\xB7 %u cores", profile.total_cpus);
        out += buf;
    }
    if (profile.total_ram_mb > 0) {
        const double gib = static_cast<double>(profile.total_ram_mb) / 1024.0;
        std::snprintf(buf, sizeof(buf), " \xC2\xB7 %.0f GiB RAM", gib);
        out += buf;
    }
    return out;
}

} // namespace

static gboolean
on_copy_label_reset_timeout(gpointer user_data)
{
    AboutDialog* self = ABOUT_DIALOG(user_data);
    self->copy_reset_timer_id = 0;
    if (self->copy_button) {
        cirrus_button_set_label(self->copy_button, _("Copy System Info"));
    }
    return G_SOURCE_REMOVE;
}

static void
on_copy_info_clicked(CirrusButton*, gpointer user_data)
{
    AboutDialog* self = ABOUT_DIALOG(user_data);
    if (!self->system_info_text) return;

    GdkDisplay* display = gtk_widget_get_display(GTK_WIDGET(self));
    if (display) {
        GdkClipboard* clipboard = gdk_display_get_clipboard(display);
        if (clipboard) {
            gdk_clipboard_set_text(clipboard, self->system_info_text->c_str());
        }
    }

    if (self->copy_button) {
        cirrus_button_set_label(self->copy_button, _("Copied!"));
    }

    if (self->copy_reset_timer_id != 0) {
        g_source_remove(self->copy_reset_timer_id);
        self->copy_reset_timer_id = 0;
    }
    self->copy_reset_timer_id = g_timeout_add(1800, on_copy_label_reset_timeout, self);
}

static void
on_github_clicked(CirrusButton*, gpointer user_data)
{
    AboutDialog* self = ABOUT_DIALOG(user_data);
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    GtkWindow* parent = (root && GTK_IS_WINDOW(root)) ? GTK_WINDOW(root) : nullptr;

    GtkUriLauncher* launcher = gtk_uri_launcher_new("https://github.com/DjDeveloperr/dew");
    gtk_uri_launcher_launch(launcher, parent, nullptr, nullptr, nullptr);
    g_object_unref(launcher);
}

static void
about_dialog_init(AboutDialog* self)
{
    self->system_info_text = new std::string();
    self->copy_reset_timer_id = 0;

    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    const std::string webkit_ver = orion::webkit::get_webkit_version();
    orion::log_debug("WebKit version: %s", webkit_ver.c_str());

    char gtk_ver_buf[64];
    std::snprintf(
        gtk_ver_buf,
        sizeof(gtk_ver_buf),
        "%u.%u.%u",
        gtk_get_major_version(),
        gtk_get_minor_version(),
        gtk_get_micro_version());

    const std::string subtitle_str =
        std::string("Version ") + APPLICATION_VERSION + " \xC2\xB7 WebKit " + webkit_ver;
    const std::string engine_str =
        "WebKitGTK " + webkit_ver + " \xC2\xB7 GTK " + gtk_ver_buf;
    const std::string hardware_str = format_hardware_summary();
    const char* license_str = "Apache-2.0 \xC2\xB7 \xC2\xA9 DjDeveloperr (based on Orion)";

    *self->system_info_text =
        std::string(APPLICATION_NAME) + " " + APPLICATION_VERSION + "\n" +
        "Engine: " + engine_str + "\n" +
        "Hardware: " + hardware_str + "\n" +
        "License: " + license_str;

    GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_margin_top(body, 18);
    gtk_widget_set_margin_bottom(body, 18);
    gtk_widget_set_margin_start(body, 20);
    gtk_widget_set_margin_end(body, 20);

    // Hero block: Cirrus emblem + title + version/WebKit subtitle
    GtkWidget* hero = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_halign(hero, GTK_ALIGN_CENTER);

    GtkWidget* logo = gtk_image_new_from_icon_name("orion-logo");
    gtk_image_set_pixel_size(GTK_IMAGE(logo), 76);
    gtk_widget_set_halign(logo, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_bottom(logo, 4);
    gtk_box_append(GTK_BOX(hero), logo);

    GtkWidget* app_title = gtk_label_new(APPLICATION_NAME);
    gtk_widget_set_halign(app_title, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(app_title, "cirrus-sheet-title");
    PangoAttrList* title_attrs = pango_attr_list_new();
    pango_attr_list_insert(title_attrs, pango_attr_scale_new(1.38));
    pango_attr_list_insert(title_attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    gtk_label_set_attributes(GTK_LABEL(app_title), title_attrs);
    pango_attr_list_unref(title_attrs);
    gtk_box_append(GTK_BOX(hero), app_title);

    GtkWidget* version_sub = gtk_label_new(subtitle_str.c_str());
    gtk_widget_set_halign(version_sub, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(version_sub, "cirrus-sheet-subtitle");
    gtk_box_append(GTK_BOX(hero), version_sub);

    gtk_box_append(GTK_BOX(body), hero);

    // Frosted glass diagnostics card
    GtkBox* diag_rows = nullptr;
    GtkWidget* diag_section = cirrus_section_card_new(_("Diagnostics"), &diag_rows);

    cirrus_section_card_append_row(
        diag_rows,
        cirrus_setting_row_new(_("Engine"), engine_str.c_str(), nullptr));
    cirrus_section_card_append_row(
        diag_rows,
        cirrus_setting_row_new(_("Hardware"), hardware_str.c_str(), nullptr));
    cirrus_section_card_append_row(
        diag_rows,
        cirrus_setting_row_new(_("License"), license_str, nullptr));

    gtk_box_append(GTK_BOX(body), diag_section);

    // Bottom action row: Copy System Info, GitHub, and Done
    GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_top(footer, 2);

    GtkWidget* copy_btn = cirrus_button_new(_("Copy System Info"), CK_BUTTON_GLASS);
    cirrus_button_set_icon_name(CIRRUS_BUTTON(copy_btn), "edit-copy-symbolic");
    g_signal_connect(copy_btn, "clicked", G_CALLBACK(on_copy_info_clicked), self);
    self->copy_button = CIRRUS_BUTTON(copy_btn);
    gtk_box_append(GTK_BOX(footer), copy_btn);

    GtkWidget* github_btn = cirrus_button_new(_("GitHub"), CK_BUTTON_SECONDARY);
    g_signal_connect(github_btn, "clicked", G_CALLBACK(on_github_clicked), self);
    gtk_box_append(GTK_BOX(footer), github_btn);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(footer), spacer);

    GtkWidget* done_btn = cirrus_button_new(_("Done"), CK_BUTTON_PRIMARY);
    g_signal_connect_swapped(done_btn, "clicked", G_CALLBACK(adw_dialog_close), self);
    gtk_box_append(GTK_BOX(footer), done_btn);

    gtk_box_append(GTK_BOX(body), footer);

    self->chrome_card = cirrus_sheet_chrome_new(_("About Cirrus"), body, 448, ADW_DIALOG(self));
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
about_dialog_dispose(GObject* object)
{
    AboutDialog* self = ABOUT_DIALOG(object);
    if (self->copy_reset_timer_id != 0) {
        g_source_remove(self->copy_reset_timer_id);
        self->copy_reset_timer_id = 0;
    }
    gtk_widget_dispose_template(GTK_WIDGET(self), ABOUT_DIALOG_TYPE);
    G_OBJECT_CLASS(about_dialog_parent_class)->dispose(object);
}

static void
about_dialog_finalize(GObject* object)
{
    AboutDialog* self = ABOUT_DIALOG(object);
    delete self->system_info_text;
    self->system_info_text = nullptr;
    G_OBJECT_CLASS(about_dialog_parent_class)->finalize(object);
}

static void
about_dialog_class_init(AboutDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = about_dialog_dispose;
    object_class->finalize = about_dialog_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/about_dialog.ui");
}

AdwDialog*
about_dialog_new_adw()
{
    auto* self = ABOUT_DIALOG(g_object_new(ABOUT_DIALOG_TYPE, nullptr));
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
    return ADW_DIALOG(self);
}
