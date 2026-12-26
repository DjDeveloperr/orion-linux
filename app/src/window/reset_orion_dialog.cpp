#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <core/settings.h>
#include <common/src/log.h>
#include "main_window/main_window.h"
#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include <unordered_map>
#include <string>
#include <vector>
#include <memory>

#include "reset_orion_dialog.h"
#include "reset_orion_resetter.h"

#define widget_get_profile_id(widget) main_window_get_current_profile_id(MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(widget))))

/**
 * @brief Helper that can register and instantiate a list of Resetter types.
 *
 * This template is used as a single source of truth for all resetter
 * implementations used by the Reset Cirrus dialog.
 */
template <typename... Resetters>
struct ResetterRegistry
{
    static void register_all_callbacks(GtkWidgetClass* widget_class)
    {
        (Resetters::register_callbacks(widget_class), ...);
    }

    static void instantiate_all(std::vector<std::unique_ptr<OptionResetterBase>>& cleaners)
    {
        (cleaners.push_back(std::make_unique<Resetters>()), ...);
    }
};

using AllResetters = ResetterRegistry<
    CleanHistoryResetter,
    BookmarksResetter,
    ReadingListResetter,
    SnapshotResetter,
    DownloadsResetter,
    ICloudAppDataResetter,
    SettingsResetter,
    CookiesResetter,
    BrowserCacheResetter,
    LocalStorageAndDatabaseResetter,
    PasswordsResetter,
    ExtensionsResetter,
    CloseWindowsResetter>;

/**
 * @brief Private instance struct for the Reset Cirrus dialog GObject.
 */
struct _ResetOrionDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* browsing_card_host;
    GtkBox* browsing_card_content;
    GtkBox* resources_card_host;
    GtkBox* resources_card_content;
    GtkBox* footer_box;

    std::vector<std::unique_ptr<OptionResetterBase>> cleaners;
    int current_older_than_index;
};

G_DEFINE_TYPE(ResetOrionDialog, reset_orion_dialog, ADW_TYPE_DIALOG)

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

AdwDialog*
reset_orion_dialog_new()
{
    auto* dialog = RESET_ORION_DIALOG(g_object_new(RESET_ORION_DIALOG_TYPE, NULL));
    if (dialog->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(dialog->chrome_card));
    }
    return ADW_DIALOG(dialog);
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(RESET_ORION_DIALOG(user_data)));
}

static void
on_reset_orion_confirmation(AdwAlertDialog*, gchar* response, gpointer user_data)
{
    orion::log_debug("on_reset_orion_confirmation: %s", response);
    if (g_strcmp0(response, "reset") == 0)
    {
        ResetOrionDialog* dialog = RESET_ORION_DIALOG(user_data);
        orion::ProfileId profile_id = widget_get_profile_id(dialog);
        MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(dialog)));
        for (auto& cleaner : dialog->cleaners)
        {
            if (cleaner->is_checked(profile_id))
            {
                cleaner->reset_option(profile_id, dialog->current_older_than_index, win);
            }
        }
        adw_dialog_close(ADW_DIALOG(dialog));
    }
}

static void
on_reset_clicked(CirrusButton*, gpointer user_data)
{
    GtkWidget* parent = GTK_WIDGET(user_data);
    AdwDialog* dialog = adw_alert_dialog_new(NULL, NULL);

    adw_alert_dialog_format_body_markup(
        ADW_ALERT_DIALOG(dialog),
        _("<b>Are you sure you want to reset Cirrus?</b>\n\nYou cannot undo this operation."));

    adw_alert_dialog_add_responses(
        ADW_ALERT_DIALOG(dialog),
        "cancel", _("_Cancel"),
        "reset", _("_Reset Cirrus"),
        NULL);

    adw_alert_dialog_set_response_appearance(
        ADW_ALERT_DIALOG(dialog),
        "reset",
        ADW_RESPONSE_DESTRUCTIVE);

    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "reset");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");

    g_signal_connect(dialog, "response", G_CALLBACK(on_reset_orion_confirmation), parent);
    adw_dialog_present(dialog, parent);
}

static void
reset_orion_dialog_init(ResetOrionDialog* win)
{
    std::construct_at(&win->cleaners);
    win->current_older_than_index = 1;
    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    wrap_in_section_card(win->browsing_card_host, GTK_WIDGET(win->browsing_card_content));
    wrap_in_section_card(win->resources_card_host, GTK_WIDGET(win->resources_card_content));

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), win);
    gtk_box_append(win->footer_box, cancel_btn);

    GtkWidget* reset_btn = cirrus_button_new(_("Reset Cirrus"), CK_BUTTON_DESTRUCTIVE);
    gtk_widget_set_size_request(reset_btn, 116, -1);
    g_signal_connect(reset_btn, "clicked", G_CALLBACK(on_reset_clicked), win);
    gtk_box_append(win->footer_box, reset_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("Reset Cirrus"), body, 520, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);

    AllResetters::instantiate_all(win->cleaners);
}

static void
reset_orion_dialog_finalize(GObject* object)
{
    ResetOrionDialog* self = RESET_ORION_DIALOG(object);

    std::destroy_at(&self->cleaners);

    G_OBJECT_CLASS(reset_orion_dialog_parent_class)->finalize(object);
}

static void
on_older_than_drop_down_notify_selected(GtkDropDown* drop_down, GParamSpec*, gpointer user_data)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(drop_down))));
    int selected_index = gtk_drop_down_get_selected(drop_down);

    /*
     * GTK dropdown index is 0-based (0=All Time, 1=One Hour, ..., 4=One Month),
     * OlderThan enum starts at 1 (all_time=1, one_hour=2, ..., one_month=5).
     */
    orion::settings::reset_orion::OlderThan older_than_value = static_cast<orion::settings::reset_orion::OlderThan>(selected_index + 1);
    ResetOrionDialog* dialog = RESET_ORION_DIALOG(user_data);
    dialog->current_older_than_index = static_cast<int>(older_than_value);

    global_core_api->set_setting(profile_id, orion::settings::reset_orion::older_than, older_than_value,
                                 [](orion::SetSettingReply<orion::settings::reset_orion::OlderThan> reply)
                                 {
                                     VERIFY_LOG(reply.err);
                                 });
}

static void
on_older_than_drop_down_map(GtkDropDown* drop_down, gpointer user_data)
{
    orion::ProfileId profile_id = main_window_get_current_profile_id(MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(drop_down))));
    auto wrapped_ref = std::make_shared<orion::gtk::WeakRefWrapper>(drop_down);
    ResetOrionDialog* dialog = RESET_ORION_DIALOG(user_data);
    global_core_api->get_setting(profile_id, orion::settings::reset_orion::older_than,
                                 [wrapped_ref, dialog](orion::GetSettingReply<orion::settings::reset_orion::OlderThan> reply)
                                 {
                                     VERIFY_LOG(reply.err);

                                     auto drop_down_strong = wrapped_ref->lock();
                                     if (drop_down_strong)
                                     {
                                         dialog->current_older_than_index = static_cast<int>(reply.value);
                                         /* OlderThan enum starts at 1, GTK dropdown index starts at 0 */
                                         guint gtk_index = static_cast<guint>(reply.value) > 0 ? static_cast<guint>(reply.value) - 1 : 0;
                                         gtk_drop_down_set_selected(GTK_DROP_DOWN(drop_down_strong.get()), gtk_index);
                                     }
                                 });
}

static void
reset_orion_dialog_class_init(ResetOrionDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/reset_orion_dialog.ui");

    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = reset_orion_dialog_finalize;

    AllResetters::register_all_callbacks(widget_class);

    gtk_widget_class_bind_template_child(widget_class, ResetOrionDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ResetOrionDialog, browsing_card_host);
    gtk_widget_class_bind_template_child(widget_class, ResetOrionDialog, browsing_card_content);
    gtk_widget_class_bind_template_child(widget_class, ResetOrionDialog, resources_card_host);
    gtk_widget_class_bind_template_child(widget_class, ResetOrionDialog, resources_card_content);
    gtk_widget_class_bind_template_child(widget_class, ResetOrionDialog, footer_box);

    gtk_widget_class_bind_template_callback(widget_class, on_older_than_drop_down_notify_selected);
    gtk_widget_class_bind_template_callback(widget_class, on_older_than_drop_down_map);
}
