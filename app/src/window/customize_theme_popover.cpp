#include <adwaita.h>
#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <string>

#include <common/src/defer.h>
#include <common/src/log.h>
#include <core/settings.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "customize_theme_popover.h"
#include "util/css_util.h"
#include "util/ref_util.h"
#include "window/main_window/orion_window_iface.h"

namespace {
constexpr guint kSegSystem = 0;
constexpr guint kSegLight  = 1;
constexpr guint kSegDark   = 2;
} // namespace

struct _CustomizeThemePopover
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* mono_card_host;
    GtkBox* mono_card_content;
    GtkBox* standard_card_host;
    GtkBox* standard_card_content;
    GtkBox* standard_segmented_host;
    GtkBox* tint_card_host;
    GtkBox* footer_box;

    CirrusSegmented* standard_theme_segmented;
    GtkLabel* standard_hint_label;

    GtkToggleButton* mono_black_button;
    GtkToggleButton* mono_graphite_button;
    GtkToggleButton* mono_ash_button;
    GtkToggleButton* mono_light_button;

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

    orion::settings::Theme current_theme;
    gboolean is_monochrome_active;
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
wrap_in_section_card(GtkBox* host, GtkWidget* child)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 12, 14, 12, 14);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

static void
update_tint_sensitivity(CustomizeThemePopover* self, orion::settings::Theme theme)
{
    const bool is_mono = orion::is_monochrome_theme(theme);
    gtk_widget_set_sensitive(GTK_WIDGET(self->tint_section), !is_mono);
    gtk_label_set_label(
        self->tint_hint_label,
        is_mono
            ? _("Monochrome themes stay pure neutral grayscale with zero color tint.")
            : _("Tint compact and vertical tabs title bar and sidebar (applies to Standard themes).")
    );
    if (self->standard_hint_label) {
        gtk_label_set_label(
            self->standard_hint_label,
            is_mono
                ? _("A Monochrome theme is active. Click System, Light, or Dark to switch back to Standard themes.")
                : _("Follows system appearance or forces Light / Dark with optional chrome tint.")
        );
    }
}

static void
sync_theme_visual_state(CustomizeThemePopover* self, orion::settings::Theme theme, bool animate_segmented)
{
    self->syncing_ui = TRUE;
    self->current_theme = theme;
    const bool is_mono = orion::is_monochrome_theme(theme);
    self->is_monochrome_active = is_mono ? TRUE : FALSE;

    gtk_toggle_button_set_active(
        self->mono_black_button, theme == orion::settings::Theme::monochrome_black);
    gtk_toggle_button_set_active(
        self->mono_graphite_button, theme == orion::settings::Theme::monochrome_graphite);
    gtk_toggle_button_set_active(
        self->mono_ash_button, theme == orion::settings::Theme::monochrome_ash);
    gtk_toggle_button_set_active(
        self->mono_light_button, theme == orion::settings::Theme::monochrome_light);

    if (self->standard_theme_segmented) {
        if (!is_mono) {
            guint seg_idx = kSegSystem;
            if (theme == orion::settings::Theme::light) {
                seg_idx = kSegLight;
            } else if (theme == orion::settings::Theme::dark) {
                seg_idx = kSegDark;
            }
            if (animate_segmented) {
                cirrus_segmented_set_selected(self->standard_theme_segmented, seg_idx);
            } else {
                cirrus_segmented_set_selected_immediate(self->standard_theme_segmented, seg_idx);
            }
            gtk_widget_set_opacity(GTK_WIDGET(self->standard_theme_segmented), 1.0);
        } else {
            gtk_widget_set_opacity(GTK_WIDGET(self->standard_theme_segmented), 0.50);
        }
    }

    update_tint_sensitivity(self, theme);
    self->syncing_ui = FALSE;
}

static void
persist_theme_setting(CustomizeThemePopover* self, orion::settings::Theme theme)
{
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

static orion::settings::Theme
theme_for_segmented_index(guint selected)
{
    switch (selected) {
        case kSegLight:
            return orion::settings::Theme::light;
        case kSegDark:
            return orion::settings::Theme::dark;
        case kSegSystem:
        default:
            return orion::settings::Theme::system;
    }
}

static void
apply_standard_theme_index(CustomizeThemePopover* self, guint selected)
{
    const orion::settings::Theme theme = theme_for_segmented_index(selected);
    sync_theme_visual_state(self, theme, true);
    persist_theme_setting(self, theme);
}

static void
on_standard_theme_segmented_changed(CirrusSegmented*, guint selected, gpointer user_data)
{
    CustomizeThemePopover* self = CUSTOMIZE_THEME_POPOVER(user_data);
    if (self->syncing_ui) return;
    apply_standard_theme_index(self, selected);
}

static void
on_standard_segmented_released(GtkGestureClick*, int, double x, double y, gpointer user_data)
{
    CustomizeThemePopover* self = CUSTOMIZE_THEME_POPOVER(user_data);
    if (self->syncing_ui || !self->is_monochrome_active || !self->standard_theme_segmented) {
        return;
    }

    GtkWidget* seg_w = GTK_WIDGET(self->standard_theme_segmented);
    const double w = gtk_widget_get_width(seg_w);
    const double h = gtk_widget_get_height(seg_w);
    if (w <= 1.0 || y < 0.0 || y > h || x < 0.0 || x > w) {
        return;
    }

    const guint n = cirrus_segmented_get_n_items(self->standard_theme_segmented);
    if (n == 0) return;

    const int raw_idx = static_cast<int>(std::floor((x / w) * static_cast<double>(n)));
    const guint idx = static_cast<guint>(std::clamp(raw_idx, 0, static_cast<int>(n - 1)));
    apply_standard_theme_index(self, idx);
}

static void
select_theme_button(CustomizeThemePopover* self, orion::settings::Theme theme)
{
    sync_theme_visual_state(self, theme, false);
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

static orion::settings::Theme
theme_for_mono_button(CustomizeThemePopover* self, GtkToggleButton* button)
{
    if (button == self->mono_black_button) {
        return orion::settings::Theme::monochrome_black;
    }
    if (button == self->mono_graphite_button) {
        return orion::settings::Theme::monochrome_graphite;
    }
    if (button == self->mono_ash_button) {
        return orion::settings::Theme::monochrome_ash;
    }
    if (button == self->mono_light_button) {
        return orion::settings::Theme::monochrome_light;
    }
    return orion::settings::Theme::system;
}

static void
on_theme_preset_toggled(GtkToggleButton* button, gpointer user_data)
{
    CustomizeThemePopover* self = CUSTOMIZE_THEME_POPOVER(user_data);
    if (self->syncing_ui) {
        return;
    }

    const orion::settings::Theme button_theme = theme_for_mono_button(self, button);

    // Prevent clicking the already-selected Monochrome card from leaving zero theme selected.
    if (!gtk_toggle_button_get_active(button)) {
        if (self->is_monochrome_active && self->current_theme == button_theme) {
            self->syncing_ui = TRUE;
            gtk_toggle_button_set_active(button, TRUE);
            self->syncing_ui = FALSE;
        }
        return;
    }

    sync_theme_visual_state(self, button_theme, false);
    persist_theme_setting(self, button_theme);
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
on_custom_color_button_activate(GtkCheckButton*, gpointer)
{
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
    auto* self = CUSTOMIZE_THEME_POPOVER(g_object_new(CUSTOMIZE_THEME_POPOVER_TYPE, NULL));
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
    return ADW_DIALOG(self);
}

static void
customize_theme_popover_init(CustomizeThemePopover* self)
{
    self->current_theme = orion::settings::Theme::system;
    self->is_monochrome_active = FALSE;
    self->syncing_ui = FALSE;

    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    // Kinetic CirrusSegmented control for Standard Themes (System / Light / Dark)
    GtkWidget* seg = cirrus_segmented_new();
    gtk_widget_set_hexpand(seg, TRUE);
    cirrus_segmented_append(CIRRUS_SEGMENTED(seg), _("System"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(seg), _("Light"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(seg), _("Dark"));
    cirrus_segmented_set_selected_immediate(CIRRUS_SEGMENTED(seg), kSegSystem);
    g_signal_connect(seg, "selected-changed", G_CALLBACK(on_standard_theme_segmented_changed), self);

    // Allow clicking the already-selected Standard segment to exit Monochrome mode cleanly.
    GtkGesture* seg_click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(seg_click), 1);
    g_signal_connect(seg_click, "released", G_CALLBACK(on_standard_segmented_released), self);
    gtk_widget_add_controller(seg, GTK_EVENT_CONTROLLER(seg_click));

    self->standard_theme_segmented = CIRRUS_SEGMENTED(seg);
    gtk_box_append(self->standard_segmented_host, seg);

    // Wrap each theme section inside a crisp pure-GPU Tahoe section glass card
    wrap_in_section_card(self->mono_card_host, GTK_WIDGET(self->mono_card_content));
    wrap_in_section_card(self->standard_card_host, GTK_WIDGET(self->standard_card_content));
    wrap_in_section_card(self->tint_card_host, GTK_WIDGET(self->tint_section));

    // Primary Tahoe Done footer button
    GtkWidget* done_btn = cirrus_button_new(_("Done"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(done_btn, 88, -1);
    g_signal_connect_swapped(done_btn, "clicked", G_CALLBACK(adw_dialog_close), self);
    gtk_box_append(self->footer_box, done_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Customize Theme"), body, 460, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
customize_theme_popover_class_init(CustomizeThemePopoverClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = customize_theme_popover_map;

    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/customize_theme_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, mono_card_host);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, mono_card_content);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, standard_card_host);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, standard_card_content);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, standard_segmented_host);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, standard_hint_label);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, tint_card_host);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, footer_box);

    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, mono_black_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, mono_graphite_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, mono_ash_button);
    gtk_widget_class_bind_template_child(widget_class, CustomizeThemePopover, mono_light_button);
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
