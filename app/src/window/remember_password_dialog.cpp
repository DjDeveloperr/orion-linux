#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <gdk/gdk.h>
#include <glib/gi18n.h>
#include <common/src/log.h>
#include <webkit/webkit.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "remember_password_dialog.h"
#include "util/text_util.h"
#include "window/main_window/main_window.h"

// Test page: https://practicetestautomation.com/practice-test-login/

struct _RememberPasswordDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* main_card_host;
    GtkBox* main_card_content;
    GtkBox* footer_box;

    gboolean request_handled;
    RememberPasswordDialogArgs args;
};

G_DEFINE_TYPE(RememberPasswordDialog, remember_password_dialog, ADW_TYPE_DIALOG)

enum {
    SIGNAL_SAVE_PASSWORD,
    SIGNAL_NEVER_ALLOW,
    SIGNAL_NOT_NOW,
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
on_remember_password_dialog_map(GtkWidget*, gpointer user_data)
{
    RememberPasswordDialog* self = REMEMBER_PASSWORD_DIALOG(user_data);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

AdwDialog*
remember_password_dialog_new(const RememberPasswordDialogArgs& args)
{
    RememberPasswordDialog* dialog = REMEMBER_PASSWORD_DIALOG(g_object_new(REMEMBER_PASSWORD_DIALOG_TYPE, NULL));
    dialog->args = args;
    return ADW_DIALOG(dialog);
}

static void
on_remember_password_dialog_close(AdwDialog* dialog, gpointer)
{
    RememberPasswordDialog* self = REMEMBER_PASSWORD_DIALOG(dialog);

    if (!self->request_handled)
    {
        orion::log_debug("User closed dialog -> default behaviour");
    }
}

static void
on_save_password_button_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_debug("on_save_password_button_clicked");
    RememberPasswordDialog* self = REMEMBER_PASSWORD_DIALOG(user_data);
    self->request_handled = TRUE;
    g_signal_emit(self, signals[SIGNAL_SAVE_PASSWORD], 0);
    orion::gtk::WeakRefWrapper self_weak(self);

    MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(user_data)));
    orion::ProfileId profile_id = main_window_get_current_profile_id(main_window);

    orion::CreatePasswordItemQuery query{
        .profile_id = profile_id,
        .url = self->args.url,
        .username = self->args.username,
        .password = self->args.password,
    };

    global_core_api->create_password_item(query, [self_weak](orion::CreatePasswordItemReply reply){
        VERIFY_LOG(reply.err);
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        RememberPasswordDialog* self = REMEMBER_PASSWORD_DIALOG(self_strong.get());
        adw_dialog_close(ADW_DIALOG(self));
    });
}

static void
on_never_allow_button_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_debug("on_never_allow_button_clicked");
    RememberPasswordDialog* self = REMEMBER_PASSWORD_DIALOG(user_data);
    self->request_handled = TRUE;
    g_signal_emit(self, signals[SIGNAL_NEVER_ALLOW], 0);

    // Store this as a website record in password manager with a flag to never allow saving passwords for this website

    orion::gtk::WeakRefWrapper self_weak(self);

    MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(user_data)));
    orion::ProfileId profile_id = main_window_get_current_profile_id(main_window);

    orion::CreateNeverSavePasswordItemQuery query{
        .profile_id = profile_id,
        .url = self->args.url,
    };

    global_core_api->create_never_save_password_item(query, [self_weak](orion::CreateNeverSavePasswordItemReply reply){
        VERIFY_LOG(reply.err);
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        RememberPasswordDialog* self = REMEMBER_PASSWORD_DIALOG(self_strong.get());
        adw_dialog_close(ADW_DIALOG(self));
    });
}

static void
on_not_now_button_clicked(CirrusButton*, gpointer user_data)
{
    orion::log_debug("on_not_now_button_clicked");
    RememberPasswordDialog* self = REMEMBER_PASSWORD_DIALOG(user_data);
    self->request_handled = TRUE;
    g_signal_emit(self, signals[SIGNAL_NOT_NOW], 0);
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
remember_password_finalize(GObject* object)
{
    RememberPasswordDialog* self = REMEMBER_PASSWORD_DIALOG(object);
    std::destroy_at(&self->args);

    G_OBJECT_CLASS(remember_password_dialog_parent_class)->finalize(object);
}

static void
remember_password_dialog_init(RememberPasswordDialog* self)
{
    std::construct_at(&self->args);
    self->request_handled = FALSE;

    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->main_card_host, GTK_WIDGET(self->main_card_content));

    // Action footer: Never for This Website (destructive left), spacer, Not Now + Save Password (right)
    GtkWidget* never_btn = cirrus_button_new(_("Never for This Website"), CK_BUTTON_DESTRUCTIVE);
    g_signal_connect(never_btn, "clicked", G_CALLBACK(on_never_allow_button_clicked), self);
    gtk_box_append(self->footer_box, never_btn);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(self->footer_box, spacer);

    GtkWidget* not_now_btn = cirrus_button_new(_("Not Now"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(not_now_btn, 88, -1);
    g_signal_connect(not_now_btn, "clicked", G_CALLBACK(on_not_now_button_clicked), self);
    gtk_box_append(self->footer_box, not_now_btn);

    GtkWidget* save_btn = cirrus_button_new(_("Save Password"), CK_BUTTON_PRIMARY);
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_save_password_button_clicked), self);
    gtk_box_append(self->footer_box, save_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Remember Password"), body, 460, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "map", G_CALLBACK(on_remember_password_dialog_map), self);
    g_signal_connect(self, "closed", G_CALLBACK(on_remember_password_dialog_close), NULL);
}

static void
remember_password_dialog_class_init(RememberPasswordDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    G_OBJECT_CLASS(klass)->finalize = remember_password_finalize;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/remember_password_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, RememberPasswordDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, RememberPasswordDialog, main_card_host);
    gtk_widget_class_bind_template_child(widget_class, RememberPasswordDialog, main_card_content);
    gtk_widget_class_bind_template_child(widget_class, RememberPasswordDialog, footer_box);

    signals[SIGNAL_SAVE_PASSWORD] = g_signal_new(
        "save-password",
        REMEMBER_PASSWORD_DIALOG_TYPE,
        G_SIGNAL_RUN_LAST,
        0, // no class handler slot
        NULL, NULL,
        g_cclosure_marshal_VOID__VOID,
        G_TYPE_NONE, 0);

    signals[SIGNAL_NEVER_ALLOW] = g_signal_new(
        "never-allow",
        REMEMBER_PASSWORD_DIALOG_TYPE,
        G_SIGNAL_RUN_LAST,
        0, // no class handler slot
        NULL, NULL,
        g_cclosure_marshal_VOID__VOID,
        G_TYPE_NONE, 0);

    signals[SIGNAL_NOT_NOW] = g_signal_new(
        "not-now",
        REMEMBER_PASSWORD_DIALOG_TYPE,
        G_SIGNAL_RUN_LAST,
        0, // no class handler slot
        NULL, NULL,
        g_cclosure_marshal_VOID__VOID,
        G_TYPE_NONE, 0);
}

#endif
