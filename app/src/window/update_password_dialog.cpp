#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <gdk/gdk.h>
#include <glib/gi18n.h>
#include <common/src/log.h>
#include <webkit/webkit.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "update_password_dialog.h"
#include "util/text_util.h"
#include "window/main_window/main_window.h"

struct _UpdatePasswordDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* main_card_host;
    GtkBox* main_card_content;
    GtkBox* footer_box;

    gboolean request_handled;
    UpdatePasswordDialogArgs args;
};

G_DEFINE_TYPE(UpdatePasswordDialog, update_password_dialog, ADW_TYPE_DIALOG)

enum {
    SIGNAL_UPDATE_PASSWORD,
    SIGNAL_DO_NOT_UPDATE,
    LAST_SIGNAL
};

static guint signals[LAST_SIGNAL] = { 0 };

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 14, 16, 14, 16);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

static void
on_update_password_dialog_map(GtkWidget*, gpointer user_data)
{
    UpdatePasswordDialog* self = UPDATE_PASSWORD_DIALOG(user_data);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

AdwDialog*
update_password_dialog_new(const UpdatePasswordDialogArgs& args)
{
    UpdatePasswordDialog* dialog = UPDATE_PASSWORD_DIALOG(g_object_new(UPDATE_PASSWORD_DIALOG_TYPE, NULL));
    dialog->args = args;
    return ADW_DIALOG(dialog);
}

static void
on_update_password_dialog_close(AdwDialog* dialog, gpointer)
{
    UpdatePasswordDialog* self = UPDATE_PASSWORD_DIALOG(dialog);

    if (!self->request_handled)
    {
        orion::log_debug("User closed dialog -> default behaviour");
    }
}

static void
on_update_password_button_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_debug("on_update_password_button_clicked");
    UpdatePasswordDialog* self = UPDATE_PASSWORD_DIALOG(user_data);
    self->request_handled = TRUE;
    g_signal_emit(self, signals[SIGNAL_UPDATE_PASSWORD], 0);
    orion::gtk::WeakRefWrapper self_weak(self);

    // Update the password item in the backend
    orion::UpdatePasswordItemQuery query{
        .id = self->args.password_item_id,
        .password = self->args.new_password,
        .update_password = true,
    };

    global_core_api->update_password_item(query, [self_weak](orion::Error err){
        VERIFY_LOG(err);
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        UpdatePasswordDialog* self = UPDATE_PASSWORD_DIALOG(self_strong.get());
        adw_dialog_close(ADW_DIALOG(self));
    });
}

static void
on_do_not_update_button_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_debug("on_do_not_update_button_clicked");
    UpdatePasswordDialog* self = UPDATE_PASSWORD_DIALOG(user_data);
    self->request_handled = TRUE;
    g_signal_emit(self, signals[SIGNAL_DO_NOT_UPDATE], 0);
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
update_password_finalize(GObject* object)
{
    UpdatePasswordDialog* self = UPDATE_PASSWORD_DIALOG(object);
    std::destroy_at(&self->args);

    G_OBJECT_CLASS(update_password_dialog_parent_class)->finalize(object);
}

static void
update_password_dialog_init(UpdatePasswordDialog* self)
{
    std::construct_at(&self->args);
    self->request_handled = FALSE;

    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->main_card_host, GTK_WIDGET(self->main_card_content));

    // Action footer: Do Not Update (secondary) + Update Password (primary)
    GtkWidget* do_not_update_btn = cirrus_button_new(_("Do Not Update"), CK_BUTTON_SECONDARY);
    g_signal_connect(do_not_update_btn, "clicked", G_CALLBACK(on_do_not_update_button_clicked), self);
    gtk_box_append(self->footer_box, do_not_update_btn);

    GtkWidget* update_btn = cirrus_button_new(_("Update Password"), CK_BUTTON_PRIMARY);
    g_signal_connect(update_btn, "clicked", G_CALLBACK(on_update_password_button_clicked), self);
    gtk_box_append(self->footer_box, update_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Update Password"), body, 440, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "map", G_CALLBACK(on_update_password_dialog_map), self);
    g_signal_connect(self, "closed", G_CALLBACK(on_update_password_dialog_close), NULL);
}

static void
update_password_dialog_class_init(UpdatePasswordDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    G_OBJECT_CLASS(klass)->finalize = update_password_finalize;
    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/update_password_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, UpdatePasswordDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, UpdatePasswordDialog, main_card_host);
    gtk_widget_class_bind_template_child(widget_class, UpdatePasswordDialog, main_card_content);
    gtk_widget_class_bind_template_child(widget_class, UpdatePasswordDialog, footer_box);

    signals[SIGNAL_UPDATE_PASSWORD] = g_signal_new(
        "update-password",
        UPDATE_PASSWORD_DIALOG_TYPE,
        G_SIGNAL_RUN_LAST,
        0, // no class handler slot
        NULL, NULL,
        g_cclosure_marshal_VOID__VOID,
        G_TYPE_NONE, 0);

    signals[SIGNAL_DO_NOT_UPDATE] = g_signal_new(
        "do-not-update",
        UPDATE_PASSWORD_DIALOG_TYPE,
        G_SIGNAL_RUN_LAST,
        0, // no class handler slot
        NULL, NULL,
        g_cclosure_marshal_VOID__VOID,
        G_TYPE_NONE, 0);
}

#endif
