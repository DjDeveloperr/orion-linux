#include <adwaita.h>
#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include <common/src/defer.h>
#include <common/src/log.h>
#include <core/settings.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "customize_theme_popover.h"
#include "start_page_settings_popover.h"
#include "util/ref_util.h"
#include "window/main_window/orion_window_iface.h"

struct _StartPageSettingsPopover
{
    GtkPopover parent;

    CirrusGlassCard* glass_card;

    CirrusSwitch* clock_switch;
    CirrusSwitch* search_bar_switch;
    CirrusSwitch* favorites_switch;
    CirrusSwitch* frequently_visited_switch;
    CirrusSwitch* reading_list_switch;
    CirrusSwitch* privacy_summary_switch;

    CirrusSegmented* theme_segmented;

    GtkDropDown* bg_style_dropdown;
    GtkBox* bg_image_controls_box;
    CirrusButton* choose_image_button;
    CirrusButton* clear_image_button;
    GtkLabel* bg_image_path_label;
    CirrusSlider* blur_slider;
    GtkLabel* blur_value_label;
    CirrusSlider* dim_slider;
    GtkLabel* dim_value_label;

    GtkDropDown* spacing_dropdown;
    GtkDropDown* tile_size_dropdown;
    GtkDropDown* columns_dropdown;
    GtkDropDown* alignment_dropdown;

    GtkDropDown* new_tab_mode_dropdown;
    GtkEntry* homepage_url_entry;

    int64_t last_blur_value;
    int64_t last_dim_value;
    gboolean syncing_ui;
};

G_DEFINE_TYPE(StartPageSettingsPopover, start_page_settings_popover, GTK_TYPE_POPOVER)

static constexpr int64_t kColumnOptions[] = {4, 5, 6, 8};

static constexpr guint kThemeBlack    = 0;
static constexpr guint kThemeGraphite = 1;
static constexpr guint kThemeAsh      = 2;
static constexpr guint kThemeLight    = 3;
static constexpr guint kThemeAuto     = 4;

static orion::ProfileId
popover_get_profile_id(GtkWidget* widget)
{
    GtkRoot* root = gtk_widget_get_root(widget);
    if (root && ORION_IS_WINDOW(root)) {
        return orion_window_get_profile_id(ORION_WINDOW(root));
    }
    return orion::ProfileId(0);
}

static guint
columns_to_dropdown_index(int64_t cols)
{
    for (guint i = 0; i < G_N_ELEMENTS(kColumnOptions); ++i) {
        if (kColumnOptions[i] == cols) return i;
    }
    return 2; // 6 columns default
}

static GtkDropDown*
make_string_dropdown(const char* const* strings)
{
    GtkWidget* dd = gtk_drop_down_new_from_strings(strings);
    gtk_widget_set_valign(dd, GTK_ALIGN_CENTER);
    return GTK_DROP_DOWN(dd);
}

static void
update_bg_image_controls_visibility(StartPageSettingsPopover* self)
{
    const guint selected = gtk_drop_down_get_selected(self->bg_style_dropdown);
    const bool is_custom_image = (selected == 4);
    gtk_widget_set_visible(GTK_WIDGET(self->bg_image_controls_box), is_custom_image);
}

static void
update_bg_image_label(StartPageSettingsPopover* self, const std::string& path)
{
    if (path.empty()) {
        gtk_widget_set_visible(GTK_WIDGET(self->bg_image_path_label), FALSE);
        gtk_widget_set_sensitive(GTK_WIDGET(self->clear_image_button), FALSE);
    } else {
        std::filesystem::path fs_path(path);
        std::string display = fs_path.filename().string();
        if (display.empty()) display = path;
        gtk_label_set_text(self->bg_image_path_label, display.c_str());
        gtk_widget_set_tooltip_text(GTK_WIDGET(self->bg_image_path_label), path.c_str());
        gtk_widget_set_visible(GTK_WIDGET(self->bg_image_path_label), TRUE);
        gtk_widget_set_sensitive(GTK_WIDGET(self->clear_image_button), TRUE);
    }
}

static void
sync_theme_segmented(StartPageSettingsPopover* self, orion::settings::Theme theme)
{
    guint idx = kThemeAuto;
    switch (theme) {
        case orion::settings::Theme::monochrome_black:
            idx = kThemeBlack;
            break;
        case orion::settings::Theme::monochrome_graphite:
            idx = kThemeGraphite;
            break;
        case orion::settings::Theme::monochrome_ash:
            idx = kThemeAsh;
            break;
        case orion::settings::Theme::monochrome_light:
            idx = kThemeLight;
            break;
        default:
            idx = kThemeAuto;
            break;
    }

    self->syncing_ui = TRUE;
    cirrus_segmented_set_selected_immediate(self->theme_segmented, idx);
    self->syncing_ui = FALSE;
}

static void
on_section_switch_toggled(CirrusSwitch* sw, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    if (self->syncing_ui) return;

    const orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    const bool active = cirrus_switch_get_active(sw);
    auto cb = [](orion::SetSettingReply<bool> reply) { VERIFY_LOG(reply.err); };

    if (sw == self->clock_switch) {
        global_core_api->set_setting(profile_id, orion::settings::start_page::show_clock, active, cb);
    } else if (sw == self->search_bar_switch) {
        global_core_api->set_setting(profile_id, orion::settings::start_page::show_search_bar, active, cb);
    } else if (sw == self->favorites_switch) {
        global_core_api->set_setting(profile_id, orion::settings::start_page::show_favorites, active, cb);
    } else if (sw == self->frequently_visited_switch) {
        global_core_api->set_setting(profile_id, orion::settings::start_page::show_frequently_visited, active, cb);
    } else if (sw == self->reading_list_switch) {
        global_core_api->set_setting(profile_id, orion::settings::start_page::show_reading_list, active, cb);
    } else if (sw == self->privacy_summary_switch) {
        global_core_api->set_setting(profile_id, orion::settings::start_page::show_privacy_summary, active, cb);
    }
}

static void
on_theme_segmented_changed(CirrusSegmented*, guint selected, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    if (self->syncing_ui) return;

    const orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    orion::settings::Theme theme = orion::settings::Theme::system;
    switch (selected) {
        case kThemeBlack:
            theme = orion::settings::Theme::monochrome_black;
            break;
        case kThemeGraphite:
            theme = orion::settings::Theme::monochrome_graphite;
            break;
        case kThemeAsh:
            theme = orion::settings::Theme::monochrome_ash;
            break;
        case kThemeLight:
            theme = orion::settings::Theme::monochrome_light;
            break;
        case kThemeAuto:
        default:
            theme = orion::settings::Theme::system;
            break;
    }

    global_core_api->set_setting(
        profile_id,
        orion::settings::appearance::theme,
        theme,
        [](orion::SetSettingReply<orion::settings::Theme> reply) { VERIFY_LOG(reply.err); }
    );
}

static void
on_open_theme_dialog_clicked(CirrusButton*, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    gtk_popover_popdown(GTK_POPOVER(self));
    if (root && GTK_IS_WIDGET(root)) {
        AdwDialog* dialog = customize_theme_popover_new();
        adw_dialog_present(dialog, GTK_WIDGET(root));
    }
}

static void
on_bg_style_changed(GtkDropDown* dropdown, GParamSpec*, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    update_bg_image_controls_visibility(self);
    if (self->syncing_ui) return;

    const orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    const auto style = static_cast<orion::settings::StartPageBackgroundStyle>(
        gtk_drop_down_get_selected(dropdown) + 1
    );
    global_core_api->set_setting(
        profile_id,
        orion::settings::start_page::background_style,
        style,
        [](orion::SetSettingReply<orion::settings::StartPageBackgroundStyle> reply) { VERIFY_LOG(reply.err); }
    );
}

struct ImagePickContext {
    orion::gtk::WeakRefWrapper popover;
    orion::ProfileId profile_id;
};

static void
on_background_image_chosen(GObject* source, GAsyncResult* result, gpointer user_data)
{
    auto* ctx = static_cast<ImagePickContext*>(user_data);
    defer([ctx] { delete ctx; });

    GError* err = nullptr;
    GFile* file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &err);
    if (err) {
        g_error_free(err);
        return;
    }
    if (!file) return;
    defer([file] { g_object_unref(file); });

    char* path_c = g_file_get_path(file);
    if (!path_c) return;
    std::string path(path_c);
    g_free(path_c);

    global_core_api->set_setting(
        ctx->profile_id,
        orion::settings::start_page::background_image_path,
        path,
        [](orion::SetSettingReply<std::string> reply) { VERIFY_LOG(reply.err); }
    );
    global_core_api->set_setting(
        ctx->profile_id,
        orion::settings::start_page::background_style,
        orion::settings::StartPageBackgroundStyle::custom_image,
        [](orion::SetSettingReply<orion::settings::StartPageBackgroundStyle> reply) { VERIFY_LOG(reply.err); }
    );

    if (auto strong = ctx->popover.lock()) {
        StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(strong.get());
        self->syncing_ui = TRUE;
        gtk_drop_down_set_selected(self->bg_style_dropdown, 4);
        update_bg_image_controls_visibility(self);
        update_bg_image_label(self, path);
        self->syncing_ui = FALSE;
    }
}

static void
on_choose_image_clicked(CirrusButton*, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    const orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    GtkFileDialog* dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, _("Choose Start Page Background"));

    GtkFileFilter* filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, _("Images"));
    gtk_file_filter_add_mime_type(filter, "image/png");
    gtk_file_filter_add_mime_type(filter, "image/jpeg");
    gtk_file_filter_add_mime_type(filter, "image/webp");
    gtk_file_filter_add_mime_type(filter, "image/avif");
    gtk_file_filter_add_mime_type(filter, "image/svg+xml");

    GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    gtk_file_dialog_set_default_filter(dialog, filter);
    g_object_unref(filter);
    g_object_unref(filters);

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    GtkWindow* parent = (root && GTK_IS_WINDOW(root)) ? GTK_WINDOW(root) : nullptr;

    auto* ctx = new ImagePickContext{
        .popover = orion::gtk::WeakRefWrapper(self),
        .profile_id = profile_id,
    };

    gtk_file_dialog_open(dialog, parent, nullptr, on_background_image_chosen, ctx);
    g_object_unref(dialog);
}

static void
on_clear_image_clicked(CirrusButton*, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    const orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    update_bg_image_label(self, "");
    global_core_api->set_setting(
        profile_id,
        orion::settings::start_page::background_image_path,
        std::string(""),
        [](orion::SetSettingReply<std::string> reply) { VERIFY_LOG(reply.err); }
    );
    global_core_api->set_setting(
        profile_id,
        orion::settings::start_page::background_style,
        orion::settings::StartPageBackgroundStyle::solid,
        [](orion::SetSettingReply<orion::settings::StartPageBackgroundStyle> reply) { VERIFY_LOG(reply.err); }
    );
    self->syncing_ui = TRUE;
    gtk_drop_down_set_selected(self->bg_style_dropdown, 0);
    update_bg_image_controls_visibility(self);
    self->syncing_ui = FALSE;
}

static void
on_blur_slider_changed(CirrusSlider*, double value, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    const int64_t val = static_cast<int64_t>(std::llround(value));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%lld px", static_cast<long long>(val));
    gtk_label_set_text(self->blur_value_label, buf);

    if (self->syncing_ui || val == self->last_blur_value) return;
    self->last_blur_value = val;

    const orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    global_core_api->set_setting(
        profile_id,
        orion::settings::start_page::background_blur,
        val,
        [](orion::SetSettingReply<int64_t> reply) { VERIFY_LOG(reply.err); }
    );
}

static void
on_dim_slider_changed(CirrusSlider*, double value, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    const int64_t val = static_cast<int64_t>(std::llround(value));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%lld%%", static_cast<long long>(val));
    gtk_label_set_text(self->dim_value_label, buf);

    if (self->syncing_ui || val == self->last_dim_value) return;
    self->last_dim_value = val;

    const orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    global_core_api->set_setting(
        profile_id,
        orion::settings::start_page::background_dim,
        val,
        [](orion::SetSettingReply<int64_t> reply) { VERIFY_LOG(reply.err); }
    );
}

static void
on_layout_setting_changed(GtkDropDown* dropdown, GParamSpec*, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    if (self->syncing_ui) return;

    const orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    const guint sel = gtk_drop_down_get_selected(dropdown);

    if (dropdown == self->spacing_dropdown) {
        const auto val = static_cast<orion::settings::StartPageSpacing>(sel + 1);
        global_core_api->set_setting(
            profile_id,
            orion::settings::start_page::spacing,
            val,
            [](orion::SetSettingReply<orion::settings::StartPageSpacing> reply) { VERIFY_LOG(reply.err); }
        );
    } else if (dropdown == self->tile_size_dropdown) {
        const auto val = static_cast<orion::settings::StartPageTileSize>(sel + 1);
        global_core_api->set_setting(
            profile_id,
            orion::settings::start_page::tile_size,
            val,
            [](orion::SetSettingReply<orion::settings::StartPageTileSize> reply) { VERIFY_LOG(reply.err); }
        );
    } else if (dropdown == self->columns_dropdown) {
        const int64_t cols = (sel < G_N_ELEMENTS(kColumnOptions)) ? kColumnOptions[sel] : 6;
        global_core_api->set_setting(
            profile_id,
            orion::settings::start_page::favorites_columns,
            cols,
            [](orion::SetSettingReply<int64_t> reply) { VERIFY_LOG(reply.err); }
        );
    } else if (dropdown == self->alignment_dropdown) {
        const auto val = static_cast<orion::settings::StartPageAlignment>(sel + 1);
        global_core_api->set_setting(
            profile_id,
            orion::settings::start_page::vertical_alignment,
            val,
            [](orion::SetSettingReply<orion::settings::StartPageAlignment> reply) { VERIFY_LOG(reply.err); }
        );
    }
}

static void
on_new_tab_mode_changed(GtkDropDown* dropdown, GParamSpec*, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    if (self->syncing_ui) return;

    const orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    const auto val = static_cast<orion::settings::NewTabsOpenWith>(gtk_drop_down_get_selected(dropdown) + 1);
    global_core_api->set_setting(
        profile_id,
        orion::settings::general::new_tabs_open_with,
        val,
        [](orion::SetSettingReply<orion::settings::NewTabsOpenWith> reply) { VERIFY_LOG(reply.err); }
    );
}

static void
on_homepage_url_apply(GtkWidget*, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    const orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    const char* text = gtk_editable_get_text(GTK_EDITABLE(self->homepage_url_entry));
    std::string url = text ? text : "";
    global_core_api->set_setting(
        profile_id,
        orion::settings::general::homepage,
        url,
        [](orion::SetSettingReply<std::string> reply) { VERIFY_LOG(reply.err); }
    );
}

static GtkWidget*
make_icon_switch_row(
    const char* icon_name,
    const char* title,
    CirrusSwitch** out_switch,
    StartPageSettingsPopover* self)
{
    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_hexpand(row, TRUE);
    gtk_widget_add_css_class(row, "cirrus-setting-row");
    gtk_widget_set_margin_start(row, 14);
    gtk_widget_set_margin_end(row, 14);
    gtk_widget_set_margin_top(row, 9);
    gtk_widget_set_margin_bottom(row, 9);

    GtkWidget* label_area = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_hexpand(label_area, TRUE);
    gtk_widget_set_valign(label_area, GTK_ALIGN_CENTER);
    gtk_widget_set_cursor_from_name(label_area, "pointer");

    GtkWidget* icon = gtk_image_new_from_icon_name(icon_name);
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 16);
    gtk_widget_set_opacity(icon, 0.78);
    gtk_box_append(GTK_BOX(label_area), icon);

    GtkWidget* lbl = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
    gtk_widget_set_hexpand(lbl, TRUE);
    gtk_widget_add_css_class(lbl, "cirrus-row-title");
    gtk_box_append(GTK_BOX(label_area), lbl);

    GtkWidget* sw = cirrus_switch_new(FALSE);
    g_signal_connect(sw, "toggled", G_CALLBACK(on_section_switch_toggled), self);
    *out_switch = CIRRUS_SWITCH(sw);

    GtkGesture* click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 1);
    g_signal_connect(click, "released", G_CALLBACK(+[](GtkGestureClick*, int, double, double, gpointer ud) {
        auto* target = CIRRUS_SWITCH(ud);
        cirrus_switch_set_active(target, !cirrus_switch_get_active(target));
        g_signal_emit_by_name(target, "toggled");
    }), sw);
    gtk_widget_add_controller(label_area, GTK_EVENT_CONTROLLER(click));

    gtk_box_append(GTK_BOX(row), label_area);
    gtk_box_append(GTK_BOX(row), sw);
    return row;
}

static void
start_page_settings_popover_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(start_page_settings_popover_parent_class)->map(widget);

    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(widget);
    if (self->glass_card) {
        cirrus_glass_card_animate_entrance(self->glass_card);
    }

    const orion::ProfileId profile_id = popover_get_profile_id(widget);
    if (profile_id == orion::ProfileId(0)) return;

    orion::gtk::WeakRefWrapper weak(self);

    auto load_bool = [profile_id, weak](auto setting, CirrusSwitch* StartPageSettingsPopover::* field) {
        global_core_api->get_setting(profile_id, setting, [weak, field](orion::GetSettingReply<bool> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            s->syncing_ui = TRUE;
            cirrus_switch_set_active_immediate(s->*field, reply.value ? TRUE : FALSE);
            s->syncing_ui = FALSE;
        });
    };

    load_bool(orion::settings::start_page::show_clock, &StartPageSettingsPopover::clock_switch);
    load_bool(orion::settings::start_page::show_search_bar, &StartPageSettingsPopover::search_bar_switch);
    load_bool(orion::settings::start_page::show_favorites, &StartPageSettingsPopover::favorites_switch);
    load_bool(orion::settings::start_page::show_frequently_visited, &StartPageSettingsPopover::frequently_visited_switch);
    load_bool(orion::settings::start_page::show_reading_list, &StartPageSettingsPopover::reading_list_switch);
    load_bool(orion::settings::start_page::show_privacy_summary, &StartPageSettingsPopover::privacy_summary_switch);

    global_core_api->get_setting(profile_id, orion::settings::appearance::theme,
        [weak](orion::GetSettingReply<orion::settings::Theme> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            sync_theme_segmented(START_PAGE_SETTINGS_POPOVER(strong.get()), reply.value);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::background_style,
        [weak](orion::GetSettingReply<orion::settings::StartPageBackgroundStyle> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            const guint idx = (static_cast<int>(reply.value) >= 1 && static_cast<int>(reply.value) <= 5)
                ? static_cast<guint>(static_cast<int>(reply.value) - 1)
                : 0;
            s->syncing_ui = TRUE;
            gtk_drop_down_set_selected(s->bg_style_dropdown, idx);
            update_bg_image_controls_visibility(s);
            s->syncing_ui = FALSE;
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::background_image_path,
        [weak](orion::GetSettingReply<std::string> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            update_bg_image_label(START_PAGE_SETTINGS_POPOVER(strong.get()), reply.value);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::background_blur,
        [weak](orion::GetSettingReply<int64_t> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            s->syncing_ui = TRUE;
            s->last_blur_value = reply.value;
            cirrus_slider_set_value(s->blur_slider, static_cast<double>(reply.value));
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%lld px", static_cast<long long>(reply.value));
            gtk_label_set_text(s->blur_value_label, buf);
            s->syncing_ui = FALSE;
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::background_dim,
        [weak](orion::GetSettingReply<int64_t> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            s->syncing_ui = TRUE;
            s->last_dim_value = reply.value;
            cirrus_slider_set_value(s->dim_slider, static_cast<double>(reply.value));
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%lld%%", static_cast<long long>(reply.value));
            gtk_label_set_text(s->dim_value_label, buf);
            s->syncing_ui = FALSE;
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::spacing,
        [weak](orion::GetSettingReply<orion::settings::StartPageSpacing> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            const guint idx = (reply.value == orion::settings::StartPageSpacing::compact) ? 0 : 1;
            s->syncing_ui = TRUE;
            gtk_drop_down_set_selected(s->spacing_dropdown, idx);
            s->syncing_ui = FALSE;
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::tile_size,
        [weak](orion::GetSettingReply<orion::settings::StartPageTileSize> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            const guint idx = (static_cast<int>(reply.value) >= 1 && static_cast<int>(reply.value) <= 3)
                ? static_cast<guint>(static_cast<int>(reply.value) - 1)
                : 1;
            s->syncing_ui = TRUE;
            gtk_drop_down_set_selected(s->tile_size_dropdown, idx);
            s->syncing_ui = FALSE;
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::favorites_columns,
        [weak](orion::GetSettingReply<int64_t> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            s->syncing_ui = TRUE;
            gtk_drop_down_set_selected(s->columns_dropdown, columns_to_dropdown_index(reply.value));
            s->syncing_ui = FALSE;
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::vertical_alignment,
        [weak](orion::GetSettingReply<orion::settings::StartPageAlignment> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            const guint idx = (reply.value == orion::settings::StartPageAlignment::top) ? 1 : 0;
            s->syncing_ui = TRUE;
            gtk_drop_down_set_selected(s->alignment_dropdown, idx);
            s->syncing_ui = FALSE;
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::general::new_tabs_open_with,
        [weak](orion::GetSettingReply<orion::settings::NewTabsOpenWith> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            const guint idx = (static_cast<int>(reply.value) >= 1 && static_cast<int>(reply.value) <= 4)
                ? static_cast<guint>(static_cast<int>(reply.value) - 1)
                : 0;
            s->syncing_ui = TRUE;
            gtk_drop_down_set_selected(s->new_tab_mode_dropdown, idx);
            s->syncing_ui = FALSE;
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::general::homepage,
        [weak](orion::GetSettingReply<std::string> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            s->syncing_ui = TRUE;
            gtk_editable_set_text(GTK_EDITABLE(s->homepage_url_entry), reply.value.c_str());
            s->syncing_ui = FALSE;
        }
    );
}

GtkPopover*
start_page_settings_popover_new()
{
    return GTK_POPOVER(g_object_new(START_PAGE_SETTINGS_POPOVER_TYPE, nullptr));
}

static void
start_page_settings_popover_init(StartPageSettingsPopover* self)
{
    self->last_blur_value = 0;
    self->last_dim_value = 35;
    self->syncing_ui = FALSE;

    gtk_widget_init_template(GTK_WIDGET(self));

    GtkWidget* glass_card = cirrus_glass_card_new(CK_CARD_POPOVER, 16.0f);
    gtk_widget_set_size_request(glass_card, 384, -1);
    self->glass_card = CIRRUS_GLASS_CARD(glass_card);

    GtkWidget* scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled), 548);

    GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_set_margin_start(body, 14);
    gtk_widget_set_margin_end(body, 14);
    gtk_widget_set_margin_top(body, 14);
    gtk_widget_set_margin_bottom(body, 14);

    // Header
    GtkWidget* header = gtk_label_new(_("Customize Start Page"));
    gtk_label_set_xalign(GTK_LABEL(header), 0.0f);
    gtk_widget_set_margin_start(header, 4);
    gtk_widget_add_css_class(header, "cirrus-sheet-title");
    gtk_box_append(GTK_BOX(body), header);

    // 1. Sections card (6 CirrusSwitch toggles)
    GtkBox* sections_rows = nullptr;
    GtkWidget* sections_card = cirrus_section_card_new(_("Sections"), &sections_rows);

    cirrus_section_card_append_row(
        sections_rows,
        make_icon_switch_row("clock-alt-symbolic", _("Clock & Greeting"), &self->clock_switch, self));
    cirrus_section_card_append_row(
        sections_rows,
        make_icon_switch_row("system-search-symbolic", _("Quick Search Bar"), &self->search_bar_switch, self));
    cirrus_section_card_append_row(
        sections_rows,
        make_icon_switch_row("star-outline-thick-symbolic", _("Favorites"), &self->favorites_switch, self));
    cirrus_section_card_append_row(
        sections_rows,
        make_icon_switch_row("ph-clock-counter-clockwise-symbolic", _("Frequently Visited"), &self->frequently_visited_switch, self));
    cirrus_section_card_append_row(
        sections_rows,
        make_icon_switch_row("open-book-symbolic", _("Reading List"), &self->reading_list_switch, self));
    cirrus_section_card_append_row(
        sections_rows,
        make_icon_switch_row("ph-shield-symbolic", _("Privacy Report"), &self->privacy_summary_switch, self));

    gtk_box_append(GTK_BOX(body), sections_card);

    // 2. Theme quick picker (CirrusSegmented: Black / Graphite / Ash / Light / Auto)
    GtkWidget* theme_group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);

    GtkWidget* theme_hdr_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* theme_lbl = gtk_label_new(_("Theme"));
    gtk_label_set_xalign(GTK_LABEL(theme_lbl), 0.0f);
    gtk_widget_set_hexpand(theme_lbl, TRUE);
    gtk_widget_set_valign(theme_lbl, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(theme_lbl, 6);
    gtk_widget_add_css_class(theme_lbl, "cirrus-section-title");
    gtk_box_append(GTK_BOX(theme_hdr_row), theme_lbl);

    GtkWidget* more_btn = cirrus_button_new(_("More\xE2\x80\xA6"), CK_BUTTON_GHOST);
    g_signal_connect(more_btn, "clicked", G_CALLBACK(on_open_theme_dialog_clicked), self);
    gtk_box_append(GTK_BOX(theme_hdr_row), more_btn);
    gtk_box_append(GTK_BOX(theme_group), theme_hdr_row);

    GtkWidget* theme_seg = cirrus_segmented_new();
    gtk_widget_set_hexpand(theme_seg, TRUE);
    cirrus_segmented_append(CIRRUS_SEGMENTED(theme_seg), _("Black"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(theme_seg), _("Graphite"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(theme_seg), _("Ash"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(theme_seg), _("Light"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(theme_seg), _("Auto"));
    cirrus_segmented_set_selected_immediate(CIRRUS_SEGMENTED(theme_seg), kThemeAuto);
    g_signal_connect(theme_seg, "selected-changed", G_CALLBACK(on_theme_segmented_changed), self);
    self->theme_segmented = CIRRUS_SEGMENTED(theme_seg);
    gtk_box_append(GTK_BOX(theme_group), theme_seg);

    gtk_box_append(GTK_BOX(body), theme_group);

    // 3. Background card
    GtkBox* bg_rows = nullptr;
    GtkWidget* bg_card = cirrus_section_card_new(_("Background"), &bg_rows);

    const char* const bg_styles[] = {
        _("Solid"),
        _("Subtle Grid"),
        _("Subtle Grain"),
        _("Subtle Gradient"),
        _("Custom Image"),
        nullptr,
    };
    self->bg_style_dropdown = make_string_dropdown(bg_styles);
    g_signal_connect(self->bg_style_dropdown, "notify::selected", G_CALLBACK(on_bg_style_changed), self);
    cirrus_section_card_append_row(
        bg_rows,
        cirrus_setting_row_new(_("Style"), nullptr, GTK_WIDGET(self->bg_style_dropdown)));

    // Custom Image Controls (visible only when Custom Image style is active)
    GtkWidget* img_controls = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    self->bg_image_controls_box = GTK_BOX(img_controls);

    GtkWidget* img_div = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_add_css_class(img_div, "cirrus-row-divider");
    gtk_widget_set_margin_start(img_div, 14);
    gtk_widget_set_margin_end(img_div, 14);
    gtk_box_append(GTK_BOX(img_controls), img_div);

    GtkWidget* img_inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(img_inner, 14);
    gtk_widget_set_margin_end(img_inner, 14);
    gtk_widget_set_margin_top(img_inner, 2);
    gtk_widget_set_margin_bottom(img_inner, 12);

    GtkWidget* img_btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* choose_btn = cirrus_button_new(_("Choose Image\xE2\x80\xA6"), CK_BUTTON_GLASS);
    cirrus_button_set_icon_name(CIRRUS_BUTTON(choose_btn), "image-round-symbolic");
    gtk_widget_set_hexpand(choose_btn, TRUE);
    g_signal_connect(choose_btn, "clicked", G_CALLBACK(on_choose_image_clicked), self);
    self->choose_image_button = CIRRUS_BUTTON(choose_btn);
    gtk_box_append(GTK_BOX(img_btn_row), choose_btn);

    GtkWidget* clear_btn = cirrus_button_new_icon("cross-large-symbolic", CK_BUTTON_ICON_CIRCLE);
    gtk_widget_set_valign(clear_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(clear_btn, _("Clear Custom Image"));
    gtk_widget_set_sensitive(clear_btn, FALSE);
    g_signal_connect(clear_btn, "clicked", G_CALLBACK(on_clear_image_clicked), self);
    self->clear_image_button = CIRRUS_BUTTON(clear_btn);
    gtk_box_append(GTK_BOX(img_btn_row), clear_btn);
    gtk_box_append(GTK_BOX(img_inner), img_btn_row);

    GtkWidget* path_lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(path_lbl), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(path_lbl), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(path_lbl), 36);
    gtk_widget_add_css_class(path_lbl, "cirrus-row-subtitle");
    gtk_widget_set_visible(path_lbl, FALSE);
    self->bg_image_path_label = GTK_LABEL(path_lbl);
    gtk_box_append(GTK_BOX(img_inner), path_lbl);

    // Blur CirrusSlider
    GtkWidget* blur_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    GtkWidget* blur_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* blur_lbl = gtk_label_new(_("Blur"));
    gtk_label_set_xalign(GTK_LABEL(blur_lbl), 0.0f);
    gtk_widget_set_hexpand(blur_lbl, TRUE);
    gtk_widget_add_css_class(blur_lbl, "cirrus-row-title");
    gtk_box_append(GTK_BOX(blur_hdr), blur_lbl);

    GtkWidget* blur_val = gtk_label_new("0 px");
    gtk_widget_add_css_class(blur_val, "cirrus-mono-badge");
    self->blur_value_label = GTK_LABEL(blur_val);
    gtk_box_append(GTK_BOX(blur_hdr), blur_val);
    gtk_box_append(GTK_BOX(blur_box), blur_hdr);

    GtkWidget* blur_sld = cirrus_slider_new(0.0, 24.0, 0.0);
    gtk_widget_set_hexpand(blur_sld, TRUE);
    g_signal_connect(blur_sld, "value-changed", G_CALLBACK(on_blur_slider_changed), self);
    self->blur_slider = CIRRUS_SLIDER(blur_sld);
    gtk_box_append(GTK_BOX(blur_box), blur_sld);
    gtk_box_append(GTK_BOX(img_inner), blur_box);

    // Dim Overlay CirrusSlider
    GtkWidget* dim_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    GtkWidget* dim_hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* dim_lbl = gtk_label_new(_("Dim Overlay"));
    gtk_label_set_xalign(GTK_LABEL(dim_lbl), 0.0f);
    gtk_widget_set_hexpand(dim_lbl, TRUE);
    gtk_widget_add_css_class(dim_lbl, "cirrus-row-title");
    gtk_box_append(GTK_BOX(dim_hdr), dim_lbl);

    GtkWidget* dim_val = gtk_label_new("35%");
    gtk_widget_add_css_class(dim_val, "cirrus-mono-badge");
    self->dim_value_label = GTK_LABEL(dim_val);
    gtk_box_append(GTK_BOX(dim_hdr), dim_val);
    gtk_box_append(GTK_BOX(dim_box), dim_hdr);

    GtkWidget* dim_sld = cirrus_slider_new(0.0, 85.0, 35.0);
    gtk_widget_set_hexpand(dim_sld, TRUE);
    g_signal_connect(dim_sld, "value-changed", G_CALLBACK(on_dim_slider_changed), self);
    self->dim_slider = CIRRUS_SLIDER(dim_sld);
    gtk_box_append(GTK_BOX(dim_box), dim_sld);
    gtk_box_append(GTK_BOX(img_inner), dim_box);

    gtk_box_append(GTK_BOX(img_controls), img_inner);
    gtk_box_append(bg_rows, img_controls);
    gtk_box_append(GTK_BOX(body), bg_card);

    // 4. Layout card
    GtkBox* layout_rows = nullptr;
    GtkWidget* layout_card = cirrus_section_card_new(_("Layout"), &layout_rows);

    const char* const spacing_opts[] = {_("Compact"), _("Comfortable"), nullptr};
    self->spacing_dropdown = make_string_dropdown(spacing_opts);
    g_signal_connect(self->spacing_dropdown, "notify::selected", G_CALLBACK(on_layout_setting_changed), self);
    cirrus_section_card_append_row(
        layout_rows,
        cirrus_setting_row_new(_("Spacing"), nullptr, GTK_WIDGET(self->spacing_dropdown)));

    const char* const tile_opts[] = {_("Small"), _("Medium"), _("Large"), nullptr};
    self->tile_size_dropdown = make_string_dropdown(tile_opts);
    g_signal_connect(self->tile_size_dropdown, "notify::selected", G_CALLBACK(on_layout_setting_changed), self);
    cirrus_section_card_append_row(
        layout_rows,
        cirrus_setting_row_new(_("Tile Size"), nullptr, GTK_WIDGET(self->tile_size_dropdown)));

    const char* const col_opts[] = {"4", "5", "6", "8", nullptr};
    self->columns_dropdown = make_string_dropdown(col_opts);
    g_signal_connect(self->columns_dropdown, "notify::selected", G_CALLBACK(on_layout_setting_changed), self);
    cirrus_section_card_append_row(
        layout_rows,
        cirrus_setting_row_new(_("Favorites Columns"), nullptr, GTK_WIDGET(self->columns_dropdown)));

    const char* const align_opts[] = {_("Centered"), _("Top"), nullptr};
    self->alignment_dropdown = make_string_dropdown(align_opts);
    g_signal_connect(self->alignment_dropdown, "notify::selected", G_CALLBACK(on_layout_setting_changed), self);
    cirrus_section_card_append_row(
        layout_rows,
        cirrus_setting_row_new(_("Alignment"), nullptr, GTK_WIDGET(self->alignment_dropdown)));

    gtk_box_append(GTK_BOX(body), layout_card);

    // 5. New Tab & Homepage card
    GtkBox* newtab_rows = nullptr;
    GtkWidget* newtab_card = cirrus_section_card_new(_("New Tab & Homepage"), &newtab_rows);

    const char* const newtab_opts[] = {
        _("Start Page"),
        _("Empty Page"),
        _("Same Page"),
        _("Custom Homepage"),
        nullptr,
    };
    self->new_tab_mode_dropdown = make_string_dropdown(newtab_opts);
    g_signal_connect(self->new_tab_mode_dropdown, "notify::selected", G_CALLBACK(on_new_tab_mode_changed), self);
    cirrus_section_card_append_row(
        newtab_rows,
        cirrus_setting_row_new(_("New tabs open"), nullptr, GTK_WIDGET(self->new_tab_mode_dropdown)));

    GtkWidget* url_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(url_row, 14);
    gtk_widget_set_margin_end(url_row, 14);
    gtk_widget_set_margin_top(url_row, 10);
    gtk_widget_set_margin_bottom(url_row, 10);

    GtkWidget* url_entry = gtk_entry_new();
    gtk_widget_set_hexpand(url_entry, TRUE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(url_entry), _("https://example.com or file:///\xE2\x80\xA6"));
    g_signal_connect(url_entry, "activate", G_CALLBACK(on_homepage_url_apply), self);
    self->homepage_url_entry = GTK_ENTRY(url_entry);
    gtk_box_append(GTK_BOX(url_row), url_entry);

    GtkWidget* save_btn = cirrus_button_new(_("Save"), CK_BUTTON_GLASS);
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_homepage_url_apply), self);
    gtk_box_append(GTK_BOX(url_row), save_btn);

    cirrus_section_card_append_row(newtab_rows, url_row);
    gtk_box_append(GTK_BOX(body), newtab_card);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), body);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(glass_card), scrolled);
    gtk_popover_set_child(GTK_POPOVER(self), glass_card);

    update_bg_image_controls_visibility(self);
}

static void
start_page_settings_popover_dispose(GObject* object)
{
    gtk_widget_dispose_template(GTK_WIDGET(object), START_PAGE_SETTINGS_POPOVER_TYPE);
    G_OBJECT_CLASS(start_page_settings_popover_parent_class)->dispose(object);
}

static void
start_page_settings_popover_class_init(StartPageSettingsPopoverClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = start_page_settings_popover_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = start_page_settings_popover_map;

    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/start_page_settings_popover.ui");
}
