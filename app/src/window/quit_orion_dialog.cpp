#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <common/src/log.h>
#include <core/settings.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "quit_orion_dialog.h"
#include "util/text_util.h"
#include "util/profile_manager.h"
#include "window/main_window/main_window.h"

struct _QuitOrionDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* options_card_host;
    GtkBox* options_card_content;
    GtkBox* footer_box;

    GtkLabel* body_label;
    GtkCheckButton* show_warning_check_button;
};

G_DEFINE_TYPE(QuitOrionDialog, quit_orion_dialog, ADW_TYPE_DIALOG)

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 10, 14, 10, 14);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

AdwDialog*
quit_orion_dialog_new()
{
    auto* dialog = QUIT_ORION_DIALOG(g_object_new(QUIT_ORION_DIALOG_TYPE, NULL));
    if (dialog->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(dialog->chrome_card));
    }
    return ADW_DIALOG(dialog);
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(QUIT_ORION_DIALOG(user_data)));
}

static void
on_quit_clicked(CirrusButton*, gpointer user_data)
{
    QuitOrionDialog* self = QUIT_ORION_DIALOG(user_data);
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::gtk::WeakRefWrapper self_weak(self);

    auto on_close = [self_weak, profile_id]{
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        QuitOrionDialog* self = QUIT_ORION_DIALOG(self_strong.get());

        adw_dialog_close(ADW_DIALOG(self));
        // TODO: quit only opened windows for current profile
        orion::profile::quit(profile_id);
    };

    if (gtk_check_button_get_active(self->show_warning_check_button)) {
        on_close();
    } else {
        global_core_api->set_setting(profile_id, orion::settings::general::show_warning_before_quitting, false,
            [on_close](orion::SetSettingReply<bool> reply){
                VERIFY_LOG(reply.err);
                on_close();
            }
        );
    }
}

static void
quit_orion_dialog_root(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(quit_orion_dialog_parent_class)->root(widget);

    QuitOrionDialog* self = QUIT_ORION_DIALOG(widget);
    MainWindow* win = MAIN_WINDOW(gtk_widget_get_root(widget));
    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::gtk::WeakRefWrapper self_weak(self);

    global_core_api->get_windows_by_query(profile_id, [self_weak, profile_id](orion::GetWindowsReply reply) {
        VERIFY_LOG(reply.err);

        auto windows = std::move(reply.windows);
        global_core_api->get_setting(profile_id, orion::settings::general::app_opens_with, [self_weak, windows](orion::GetSettingReply<orion::settings::AppOpensWith> reply) {
            VERIFY_LOG(reply.err);

            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            QuitOrionDialog* self = QUIT_ORION_DIALOG(self_strong.get());

            int64_t num_tabs = 0;
            for (const orion::WindowDto& window : windows) {
                num_tabs += window.num_tabs;
            }

            const std::string windows_word =
                orion::text::ngettext_string("tab group", "tab groups", static_cast<int>(windows.size()));
            const std::string tabs_word =
                orion::text::ngettext_string("tab", "tabs", static_cast<int>(num_tabs));

            const char* msgid = nullptr;
            switch (reply.value) {
                case orion::settings::AppOpensWith::all_windows_from_last_session:
                case orion::settings::AppOpensWith::all_non_private_windows_from_last_session:
                    msgid = "You have %1$d open %3$s containing %2$d %4$s that will be restored when Cirrus reopens.";
                    break;

                case orion::settings::AppOpensWith::new_window:
                case orion::settings::AppOpensWith::new_private_window:
                    msgid = "You have %1$d open %3$s containing %2$d %4$s that will be closed.";
                    break;

                default:
                    orion::log_error("Unexpected app_opens_with value: %d", static_cast<int>(reply.value));
                    msgid = "You have %1$d open %3$s containing %2$d %4$s.";
                    break;
            }

            const std::string body = orion::text::translatef(
                msgid,
                static_cast<int>(windows.size()),
                static_cast<int>(num_tabs),
                windows_word.c_str(),
                tabs_word.c_str()
            );
            gtk_label_set_text(self->body_label, body.c_str());
        });
    });
}

static void
quit_orion_dialog_init(QuitOrionDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->options_card_host, GTK_WIDGET(self->options_card_content));

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* quit_btn = cirrus_button_new(_("Quit Cirrus"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(quit_btn, 108, -1);
    g_signal_connect(quit_btn, "clicked", G_CALLBACK(on_quit_clicked), self);
    gtk_box_append(self->footer_box, quit_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Quit Cirrus"), body, 420, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);
}

static void
quit_orion_dialog_class_init(QuitOrionDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->root = quit_orion_dialog_root;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/quit_orion_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, QuitOrionDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, QuitOrionDialog, options_card_host);
    gtk_widget_class_bind_template_child(widget_class, QuitOrionDialog, options_card_content);
    gtk_widget_class_bind_template_child(widget_class, QuitOrionDialog, footer_box);

    gtk_widget_class_bind_template_child(widget_class, QuitOrionDialog, body_label);
    gtk_widget_class_bind_template_child(widget_class, QuitOrionDialog, show_warning_check_button);
}
