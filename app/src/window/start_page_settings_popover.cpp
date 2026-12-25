#include <gtk/gtk.h>
#include <adwaita.h>
#include <cmath>
#include <filesystem>
#include <format>
#include <string>

#include <common/src/defer.h>
#include <common/src/log.h>
#include <core/settings.h>

#include "app.h"
#include "start_page_settings_popover.h"
#include "customize_theme_popover.h"
#include "util/ref_util.h"
#include "window/main_window/orion_window_iface.h"

struct _StartPageSettingsPopover
{
    GtkPopover parent;

    GtkSwitch* clock_switch;
    GtkSwitch* search_bar_switch;
    GtkSwitch* favorites_switch;
    GtkSwitch* frequently_visited_switch;
    GtkSwitch* reading_list_switch;
    GtkSwitch* privacy_summary_switch;

    GtkToggleButton* theme_black_btn;
    GtkToggleButton* theme_graphite_btn;
    GtkToggleButton* theme_ash_btn;
    GtkToggleButton* theme_light_btn;
    GtkToggleButton* theme_system_btn;

    GtkDropDown* bg_style_dropdown;
    GtkBox* bg_image_controls_box;
    GtkButton* choose_image_button;
    GtkButton* clear_image_button;
    GtkLabel* bg_image_path_label;
    GtkScale* blur_scale;
    GtkLabel* blur_value_label;
    GtkScale* dim_scale;
    GtkLabel* dim_value_label;

    GtkDropDown* spacing_dropdown;
    GtkDropDown* tile_size_dropdown;
    GtkDropDown* columns_dropdown;
    GtkDropDown* alignment_dropdown;

    GtkDropDown* new_tab_mode_dropdown;
    GtkEntry* homepage_url_entry;

    gboolean syncing_ui;
};

G_DEFINE_TYPE(StartPageSettingsPopover, start_page_settings_popover, GTK_TYPE_POPOVER)

static constexpr int64_t kColumnOptions[] = {4, 5, 6, 8};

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

static void
update_bg_image_controls_visibility(StartPageSettingsPopover* self)
{
    guint selected = gtk_drop_down_get_selected(self->bg_style_dropdown);
    bool is_custom_image = (selected == 4);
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
        gtk_label_set_label(self->bg_image_path_label, display.c_str());
        gtk_widget_set_tooltip_text(GTK_WIDGET(self->bg_image_path_label), path.c_str());
        gtk_widget_set_visible(GTK_WIDGET(self->bg_image_path_label), TRUE);
        gtk_widget_set_sensitive(GTK_WIDGET(self->clear_image_button), TRUE);
    }
}

static void
sync_theme_buttons(StartPageSettingsPopover* self, orion::settings::Theme theme)
{
    self->syncing_ui = TRUE;
    switch (theme) {
        case orion::settings::Theme::monochrome_black:
            gtk_toggle_button_set_active(self->theme_black_btn, TRUE);
            break;
        case orion::settings::Theme::monochrome_graphite:
            gtk_toggle_button_set_active(self->theme_graphite_btn, TRUE);
            break;
        case orion::settings::Theme::monochrome_ash:
            gtk_toggle_button_set_active(self->theme_ash_btn, TRUE);
            break;
        case orion::settings::Theme::monochrome_light:
            gtk_toggle_button_set_active(self->theme_light_btn, TRUE);
            break;
        default:
            gtk_toggle_button_set_active(self->theme_system_btn, TRUE);
            break;
    }
    self->syncing_ui = FALSE;
}

static void
on_section_switch_changed(GtkSwitch* sw, GParamSpec* pspec, gpointer user_data)
{
    (void)pspec;
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    if (self->syncing_ui) return;

    orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    bool active = gtk_switch_get_active(sw);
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
on_quick_theme_toggled(GtkToggleButton* btn, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    if (self->syncing_ui || !gtk_toggle_button_get_active(btn)) return;

    orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    orion::settings::Theme theme = orion::settings::Theme::system;
    if (btn == self->theme_black_btn) {
        theme = orion::settings::Theme::monochrome_black;
    } else if (btn == self->theme_graphite_btn) {
        theme = orion::settings::Theme::monochrome_graphite;
    } else if (btn == self->theme_ash_btn) {
        theme = orion::settings::Theme::monochrome_ash;
    } else if (btn == self->theme_light_btn) {
        theme = orion::settings::Theme::monochrome_light;
    } else if (btn == self->theme_system_btn) {
        theme = orion::settings::Theme::system;
    }

    global_core_api->set_setting(
        profile_id,
        orion::settings::appearance::theme,
        theme,
        [](orion::SetSettingReply<orion::settings::Theme> reply) { VERIFY_LOG(reply.err); }
    );
}

static void
on_open_theme_dialog_clicked(GtkButton* button, gpointer user_data)
{
    (void)button;
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    gtk_popover_popdown(GTK_POPOVER(self));
    if (root && GTK_IS_WIDGET(root)) {
        AdwDialog* dialog = customize_theme_popover_new();
        adw_dialog_present(dialog, GTK_WIDGET(root));
    }
}

static void
on_bg_style_changed(GtkDropDown* dropdown, GParamSpec* pspec, gpointer user_data)
{
    (void)pspec;
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    update_bg_image_controls_visibility(self);
    if (self->syncing_ui) return;

    orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    auto style = static_cast<orion::settings::StartPageBackgroundStyle>(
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
on_choose_image_clicked(GtkButton* button, gpointer user_data)
{
    (void)button;
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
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
on_clear_image_clicked(GtkButton* button, gpointer user_data)
{
    (void)button;
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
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
on_blur_scale_changed(GtkRange* range, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    int64_t val = static_cast<int64_t>(std::lround(gtk_range_get_value(range)));
    std::string txt = std::format("{} px", val);
    gtk_label_set_label(self->blur_value_label, txt.c_str());

    if (self->syncing_ui) return;
    orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    global_core_api->set_setting(
        profile_id,
        orion::settings::start_page::background_blur,
        val,
        [](orion::SetSettingReply<int64_t> reply) { VERIFY_LOG(reply.err); }
    );
}

static void
on_dim_scale_changed(GtkRange* range, gpointer user_data)
{
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    int64_t val = static_cast<int64_t>(std::lround(gtk_range_get_value(range)));
    std::string txt = std::format("{}%", val);
    gtk_label_set_label(self->dim_value_label, txt.c_str());

    if (self->syncing_ui) return;
    orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    global_core_api->set_setting(
        profile_id,
        orion::settings::start_page::background_dim,
        val,
        [](orion::SetSettingReply<int64_t> reply) { VERIFY_LOG(reply.err); }
    );
}

static void
on_layout_setting_changed(GtkDropDown* dropdown, GParamSpec* pspec, gpointer user_data)
{
    (void)pspec;
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    if (self->syncing_ui) return;

    orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    guint sel = gtk_drop_down_get_selected(dropdown);

    if (dropdown == self->spacing_dropdown) {
        auto val = static_cast<orion::settings::StartPageSpacing>(sel + 1);
        global_core_api->set_setting(
            profile_id,
            orion::settings::start_page::spacing,
            val,
            [](orion::SetSettingReply<orion::settings::StartPageSpacing> reply) { VERIFY_LOG(reply.err); }
        );
    } else if (dropdown == self->tile_size_dropdown) {
        auto val = static_cast<orion::settings::StartPageTileSize>(sel + 1);
        global_core_api->set_setting(
            profile_id,
            orion::settings::start_page::tile_size,
            val,
            [](orion::SetSettingReply<orion::settings::StartPageTileSize> reply) { VERIFY_LOG(reply.err); }
        );
    } else if (dropdown == self->columns_dropdown) {
        int64_t cols = (sel < G_N_ELEMENTS(kColumnOptions)) ? kColumnOptions[sel] : 6;
        global_core_api->set_setting(
            profile_id,
            orion::settings::start_page::favorites_columns,
            cols,
            [](orion::SetSettingReply<int64_t> reply) { VERIFY_LOG(reply.err); }
        );
    } else if (dropdown == self->alignment_dropdown) {
        auto val = static_cast<orion::settings::StartPageAlignment>(sel + 1);
        global_core_api->set_setting(
            profile_id,
            orion::settings::start_page::vertical_alignment,
            val,
            [](orion::SetSettingReply<orion::settings::StartPageAlignment> reply) { VERIFY_LOG(reply.err); }
        );
    }
}

static void
on_new_tab_mode_changed(GtkDropDown* dropdown, GParamSpec* pspec, gpointer user_data)
{
    (void)pspec;
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    if (self->syncing_ui) return;

    orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
    if (profile_id == orion::ProfileId(0)) return;

    auto val = static_cast<orion::settings::NewTabsOpenWith>(gtk_drop_down_get_selected(dropdown) + 1);
    global_core_api->set_setting(
        profile_id,
        orion::settings::general::new_tabs_open_with,
        val,
        [](orion::SetSettingReply<orion::settings::NewTabsOpenWith> reply) { VERIFY_LOG(reply.err); }
    );
}

static void
on_homepage_url_apply(GtkWidget* widget, gpointer user_data)
{
    (void)widget;
    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(user_data);
    orion::ProfileId profile_id = popover_get_profile_id(GTK_WIDGET(self));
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

static void
start_page_settings_popover_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(start_page_settings_popover_parent_class)->map(widget);

    StartPageSettingsPopover* self = START_PAGE_SETTINGS_POPOVER(widget);
    orion::ProfileId profile_id = popover_get_profile_id(widget);
    if (profile_id == orion::ProfileId(0)) return;

    orion::gtk::WeakRefWrapper weak(self);

    auto load_bool = [profile_id, weak](auto setting, GtkSwitch* StartPageSettingsPopover::* field) {
        global_core_api->get_setting(profile_id, setting, [weak, field](orion::GetSettingReply<bool> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            s->syncing_ui = TRUE;
            gtk_switch_set_active(s->*field, reply.value);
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
            sync_theme_buttons(START_PAGE_SETTINGS_POPOVER(strong.get()), reply.value);
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::background_style,
        [weak](orion::GetSettingReply<orion::settings::StartPageBackgroundStyle> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            guint idx = (static_cast<int>(reply.value) >= 1 && static_cast<int>(reply.value) <= 5)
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
            gtk_range_set_value(GTK_RANGE(s->blur_scale), static_cast<double>(reply.value));
            std::string txt = std::format("{} px", reply.value);
            gtk_label_set_label(s->blur_value_label, txt.c_str());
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
            gtk_range_set_value(GTK_RANGE(s->dim_scale), static_cast<double>(reply.value));
            std::string txt = std::format("{}%", reply.value);
            gtk_label_set_label(s->dim_value_label, txt.c_str());
            s->syncing_ui = FALSE;
        }
    );

    global_core_api->get_setting(profile_id, orion::settings::start_page::spacing,
        [weak](orion::GetSettingReply<orion::settings::StartPageSpacing> reply) {
            VERIFY_LOG(reply.err);
            auto strong = weak.lock();
            if (!strong) return;
            StartPageSettingsPopover* s = START_PAGE_SETTINGS_POPOVER(strong.get());
            guint idx = (reply.value == orion::settings::StartPageSpacing::compact) ? 0 : 1;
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
            guint idx = (static_cast<int>(reply.value) >= 1 && static_cast<int>(reply.value) <= 3)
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
            guint idx = (reply.value == orion::settings::StartPageAlignment::top) ? 1 : 0;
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
            guint idx = (static_cast<int>(reply.value) >= 1 && static_cast<int>(reply.value) <= 4)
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
    return GTK_POPOVER(g_object_new(START_PAGE_SETTINGS_POPOVER_TYPE, NULL));
}

static void
start_page_settings_popover_init(StartPageSettingsPopover* self)
{
    self->syncing_ui = FALSE;
    gtk_widget_init_template(GTK_WIDGET(self));
    update_bg_image_controls_visibility(self);
}

static void
start_page_settings_popover_class_init(StartPageSettingsPopoverClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = start_page_settings_popover_map;

    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/start_page_settings_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, clock_switch);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, search_bar_switch);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, favorites_switch);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, frequently_visited_switch);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, reading_list_switch);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, privacy_summary_switch);

    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, theme_black_btn);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, theme_graphite_btn);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, theme_ash_btn);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, theme_light_btn);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, theme_system_btn);

    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, bg_style_dropdown);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, bg_image_controls_box);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, choose_image_button);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, clear_image_button);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, bg_image_path_label);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, blur_scale);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, blur_value_label);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, dim_scale);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, dim_value_label);

    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, spacing_dropdown);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, tile_size_dropdown);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, columns_dropdown);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, alignment_dropdown);

    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, new_tab_mode_dropdown);
    gtk_widget_class_bind_template_child(widget_class, StartPageSettingsPopover, homepage_url_entry);

    gtk_widget_class_bind_template_callback(widget_class, on_section_switch_changed);
    gtk_widget_class_bind_template_callback(widget_class, on_quick_theme_toggled);
    gtk_widget_class_bind_template_callback(widget_class, on_open_theme_dialog_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_bg_style_changed);
    gtk_widget_class_bind_template_callback(widget_class, on_choose_image_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_clear_image_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_blur_scale_changed);
    gtk_widget_class_bind_template_callback(widget_class, on_dim_scale_changed);
    gtk_widget_class_bind_template_callback(widget_class, on_layout_setting_changed);
    gtk_widget_class_bind_template_callback(widget_class, on_new_tab_mode_changed);
    gtk_widget_class_bind_template_callback(widget_class, on_homepage_url_apply);
}
