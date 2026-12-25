#include <gtk/gtk.h>
#include <adwaita.h>
#include <cmath>
#include <format>
#include <string>

#include <common/src/defer.h>
#include <common/src/log.h>
#include <core/settings.h>

#include "app.h"
#include "customize_theme_popover.h"
#include "util/css_util.h"
#include "util/ref_util.h"
#include "window/main_window/orion_window_iface.h"

struct _CustomizeThemePopover
{
    AdwDialog parent;

    GtkToggleButton* mono_black_button;
    GtkToggleButton* mono_graphite_button;
    GtkToggleButton* mono_ash_button;
    GtkToggleButton* mono_light_button;
    GtkToggleButton* system_theme_button;
    GtkToggleButton* light_theme_button;
    GtkToggleButton* dark_theme_button;

    GtkBox* tint_section;
    GtkLabel* tint_hint_label;

    GtkCheckButton* blue_button;
    GtkCheckButton* purple_button;
    GtkCheckButton* pink_button;
    GtkCheckButton* red_button;
    GtkCheckButton* orange_button;
    GtkCheckButton* yellow_button;
    GtkCheckButton* green_button;
    GtkCheckButton* gray_button;
    GtkCheckButton* light_blue_button;
    GtkCheckButton* light_purple_button;
    GtkCheckButton* light_pink_button;
    GtkCheckButton* light_red_button;
    GtkCheckButton* light_orange_button;
    GtkCheckButton* light_yellow_button;
    GtkCheckButton* light_green_button;
    GtkCheckButton* custom_color_button;
    GtkCheckButton* no_color_button;

    gboolean syncing_ui;
};

G_DEFINE_TYPE(CustomizeThemePopover, customize_theme_popover, ADW_TYPE_DIALOG)

static orion::ProfileId
get_profile_id_for_widget(GtkWidget* widget)
{
    GtkRoot* root = gtk_widget_get_root(widget);
    if (root && ORION_IS_WINDOW(root)) {
        return orion_window_get_profile_id(ORION_WINDOW(root));
    }
    return orion::ProfileId(0);
}

static void
update_tint_sensitivity(CustomizeThemePopover* self, orion::settings::Theme theme)
{
    bool is_mono = orion::is_monochrome_theme(theme);
    gtk_widget_set_sensitive(GTK_WIDGET(self->tint_section), !is_mono);
    gtk_label_set_label(
        self->tint_hint_label,
        is_mono
            ? _("Monochrome themes stay pure neutral grayscale with zero color tint.")
            : _("Tint compact and vertical tabs title bar and sidebar (applies to Standard themes).")
    );
}

static void
select_theme_button(CustomizeThemePopover* self, orion::settings::Theme theme)
{
    self->syncing_ui = TRUE;
    switch (theme) {
        case orion::settings::Theme::monochrome_black:
            gtk_toggle_button_set_active(self->mono_black_button, TRUE);
            break;
        case orion::settings::Theme::monochrome_graphite:
            gtk_toggle_button_set_active(self->mono_graphite_button, TRUE);
            break;
        case orion::settings::Theme::monochrome_ash:
            gtk_toggle_button_set_active(self->mono_ash_button, TRUE);
            break;
        case orion::settings::Theme::monochrome_light:
            gtk_toggle_button_set_active(self->mono_light_button, TRUE);
            break;
        case orion::settings::Theme::light:
            gtk_toggle_button_set_active(self->light_theme_button, TRUE);
            break;
        case orion::settings::Theme::dark:
            gtk_toggle_button_set_active(self->dark_theme_button, TRUE);
            break;
        case orion::settings::Theme::system:
        case orion::settings::Theme::not_set:
        default:
            gtk_toggle_button_set_active(self->system_theme_button, TRUE);
            break;
    }
    update_tint_sensitivity(self, theme);
    self->syncing_ui = FALSE;
}

static void
select_tint_button(CustomizeThemePopover* self, const std::string& tint)
{
    self->syncing_ui = TRUE;
    if (tint.empty() || tint == "none") {
        gtk_check_button_set_active(self->no_color_button, TRUE);
    } else if (tint == "blue") {
        gtk_check_button_set_active(self->blue_button, TRUE);
    } else if (tint == "purple") {
        gtk_check_button_set_active(self->purple_button, TRUE);
    } else if (tint == "pink") {
        gtk_check_button_set_active(self->pink_button, TRUE);
    } else if (tint == "red") {
        gtk_check_button_set_active(self->red_button, TRUE);
    } else if (tint == "orange") {
        gtk_check_button_set_active(self->orange_button, TRUE);
    } else if (tint == "yellow") {
        gtk_check_button_set_active(self->yellow_button, TRUE);
    } else if (tint == "green") {
        gtk_check_button_set_active(self->green_button, TRUE);
    } else if (tint == "gray") {
        gtk_check_button_set_active(self->gray_button, TRUE);
    } else if (tint == "light-blue") {
        gtk_check_button_set_active(self->light_blue_button, TRUE);
    } else if (tint == "light-purple") {
        gtk_check_button_set_active(self->light_purple_button, TRUE);
    } else if (tint == "light-pink") {
        gtk_check_button_set_active(self->light_pink_button, TRUE);
    } else if (tint == "light-red") {
        gtk_check_button_set_active(self->light_red_button, TRUE);
    } else if (tint == "light-orange") {
        gtk_check_button_set_active(self->light_orange_button, TRUE);
    } else if (tint == "light-yellow") {
        gtk_check_button_set_active(self->light_yellow_button, TRUE);
    } else if (tint == "light-green") {
        gtk_check_button_set_active(self->light_green_button, TRUE);
    } else {
        gtk_check_button_set_active(self->custom_color_button, TRUE);
    }
    self->syncing_ui = FALSE;
}

static void
on_theme_preset_toggled(GtkToggleButton* button, gpointer user_data)
{
    CustomizeThemePopover* self = CUSTOMIZE_THEME_POPOVER(user_data);
    if (self->syncing_ui || !gtk_toggle_button_get_active(button)) {
        return;
    }

    orion::settings::Theme theme = orion::settings::Theme::system;
    if (button == self->mono_black_button) {
        theme = orion::settings::Theme::monochrome_black;
    } else if (button == self->mono_graphite_button) {
        theme = orion::settings::Theme::monochrome_graphite;
    } else if (button == self->mono_ash_button) {
        theme = orion::settings::Theme::monochrome_ash;
    } else if (button == self->mono_light_button) {
        theme = orion::settings::Theme::monochrome_light;
    } else if (button == self->light_theme_button) {
        theme = orion::settings::Theme::light;
    } else if (button == self->dark_theme_button) {
        theme = orion::settings::Theme::dark;
    } else if (button == self->system_theme_button) {
        theme = orion::settings::Theme::system;
    }

    update_tint_sensitivity(self, theme);

    orion::ProfileId profile_id = get_profile_id_for_widget(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    global_core_api->set_setting(
        profile_id,
        orion::settings::appearance::theme,
        theme,
        [](orion::SetSettingReply<orion::settings::Theme> reply) {
            VERIFY_LOG(reply.err);
        }
    );
}

static std::string
tint_name_for_button(CustomizeThemePopover* self, GtkCheckButton* button)
{
    if (button == self->blue_button) return "blue";
    if (button == self->purple_button) return "purple";
    if (button == self->pink_button) return "pink";
    if (button == self->red_button) return "red";
    if (button == self->orange_button) return "orange";
    if (button == self->yellow_button) return "yellow";
    if (button == self->green_button) return "green";
    if (button == self->gray_button) return "gray";
    if (button == self->light_blue_button) return "light-blue";
    if (button == self->light_purple_button) return "light-purple";
    if (button == self->light_pink_button) return "light-pink";
    if (button == self->light_red_button) return "light-red";
    if (button == self->light_orange_button) return "light-orange";
    if (button == self->light_yellow_button) return "light-yellow";
    if (button == self->light_green_button) return "light-green";
    return "";
}

static void
on_tint_button_toggled(GtkCheckButton* button, gpointer user_data)
{
    CustomizeThemePopover* self = CUSTOMIZE_THEME_POPOVER(user_data);
    if (self->syncing_ui || !gtk_check_button_get_active(button)) {
        return;
    }

    orion::ProfileId profile_id = get_profile_id_for_widget(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    std::string tint = tint_name_for_button(self, button);
    global_core_api->set_setting(
        profile_id,
        orion::settings::appearance::tabs_title_bar_tint,
        tint,
        [](orion::SetSettingReply<std::string> reply) {
            VERIFY_LOG(reply.err);
        }
    );
}

static void
on_custom_color_chosen(GObject* source, GAsyncResult* result, gpointer user_data)
{
    auto* profile_id_ptr = static_cast<orion::ProfileId*>(user_data);
    orion::ProfileId profile_id = *profile_id_ptr;
    delete profile_id_ptr;

    GError* err = nullptr;
    GdkRGBA* rgba = gtk_color_dialog_choose_rgba_finish(GTK_COLOR_DIALOG(source), result, &err);
    if (err) {
        g_error_free(err);
        return;
    }
    if (!rgba) return;
    defer([rgba] { gdk_rgba_free(rgba); });

    int r = static_cast<int>(std::lround(rgba->red * 255.0f));
    int g = static_cast<int>(std::lround(rgba->green * 255.0f));
    int b = static_cast<int>(std::lround(rgba->blue * 255.0f));
    std::string hex = std::format("#{:02x}{:02x}{:02x}", r, g, b);

    global_core_api->set_setting(
        profile_id,
        orion::settings::appearance::tabs_title_bar_tint,
        hex,
        [](orion::SetSettingReply<std::string> reply) {
            VERIFY_LOG(reply.err);
        }
    );
}

static void
on_custom_color_button_toggled(GtkCheckButton* button, gpointer user_data)
{
    CustomizeThemePopover* self = CUSTOMIZE_THEME_POPOVER(user_data);
    if (self->syncing_ui || !gtk_check_button_get_active(button)) {
        return;
    }

    orion::ProfileId profile_id = get_profile_id_for_widget(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    GtkColorDialog* color_dialog = gtk_color_dialog_new();
    gtk_color_dialog_set_with_alpha(color_dialog, FALSE);
    gtk_color_dialog_choose_rgba(
        color_dialog,
        GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))),
        nullptr,
        nullptr,
        on_custom_color_chosen,
        new orion::ProfileId(profile_id)
    );
    g_object_unref(color_dialog);
}

static void
on_custom_color_button_activate(GtkCheckButton* button, gpointer user_data)
{
    (void)button;
    (void)user_data;
}

static void
customize_theme_popover_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(customize_theme_popover_parent_class)->map(widget);

    CustomizeThemePopover* self = CUSTOMIZE_THEME_POPOVER(widget);
    orion::ProfileId profile_id = get_profile_id_for_widget(widget);
    if (profile_id == orion::ProfileId(0)) return;

    orion::gtk::WeakRefWrapper self_weak(self);

    global_core_api->get_setting(
        profile_id,
        orion::settings::appearance::theme,
        [self_weak](orion::GetSettingReply<orion::settings::Theme> reply) {
            VERIFY_LOG(reply.err);
            auto strong = self_weak.lock();
            if (!strong) return;
            select_theme_button(CUSTOMIZE_THEME_POPOVER(strong.get()), reply.value);
        }
    );

    global_core_api->get_setting(
        profile_id,
        orion::settings::appearance::tabs_title_bar_tint,
        [self_weak](orion::GetSettingReply<std::string> reply) {
            VERIFY_LOG(reply.err);
            auto strong = self_weak.lock();
            if (!strong) return;
            select_tint_button(CUSTOMIZE_THEME_POPOVER(strong.get()), reply.value);
        }
    );
}

AdwDialog*
customize_theme_popover_new()
{
    return ADW_DIALOG(g_object_new(CUSTOMIZE_THEME_POPOVER_TYPE, NULL));
}

static void
customize_theme_popover_init(CustomizeThemePopover* self)
{
    self->syncing_ui = FALSE;
    gtk_widget_init_template(GTK_WIDGET(self));
}

static void
customize_theme_popover_class_init(CustomizeThemePopoverClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = customize_theme_popover_map;

    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/customize_theme_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, mono_black_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, mono_graphite_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, mono_ash_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, mono_light_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, system_theme_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, light_theme_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, dark_theme_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, tint_section);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, tint_hint_label);

    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, blue_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, purple_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, pink_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, red_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, orange_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, yellow_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, green_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, gray_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, light_blue_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, light_purple_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, light_pink_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, light_red_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, light_orange_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, light_yellow_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, light_green_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, custom_color_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, no_color_button);

    gtk_widget_class_bind_template_callback(widget_class, on_theme_preset_toggled);
    gtk_widget_class_bind_template_callback(widget_class, on_tint_button_toggled);
    gtk_widget_class_bind_template_callback(widget_class, on_custom_color_button_toggled);
    gtk_widget_class_bind_template_callback(widget_class, on_custom_color_button_activate);
}
