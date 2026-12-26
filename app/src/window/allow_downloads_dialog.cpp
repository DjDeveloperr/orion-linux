#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "allow_downloads_dialog.h"

struct _AllowDownloadsDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* info_card_host;
    GtkBox* info_card_content;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(AllowDownloadsDialog, allow_downloads_dialog, ADW_TYPE_DIALOG)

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
on_deny_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_allow_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
allow_downloads_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(allow_downloads_dialog_parent_class)->map(widget);
    AllowDownloadsDialog* self = ALLOW_DOWNLOADS_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

AdwDialog*
allow_downloads_dialog_new()
{
    return ADW_DIALOG(g_object_new(ALLOW_DOWNLOADS_DIALOG_TYPE, NULL));
}

static void
allow_downloads_dialog_init(AllowDownloadsDialog* win)
{
    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    wrap_in_section_card(win->info_card_host, GTK_WIDGET(win->info_card_content));

    // Action footer: Deny (secondary) + Allow (primary)
    GtkWidget* deny_btn = cirrus_button_new(_("Deny"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(deny_btn, 96, -1);
    g_signal_connect(deny_btn, "clicked", G_CALLBACK(on_deny_clicked), win);
    gtk_box_append(win->footer_box, deny_btn);

    GtkWidget* allow_btn = cirrus_button_new(_("Allow"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(allow_btn, 96, -1);
    g_signal_connect(allow_btn, "clicked", G_CALLBACK(on_allow_clicked), win);
    gtk_box_append(win->footer_box, allow_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("Allow Downloads"), body, 440, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);
}

static void
allow_downloads_dialog_class_init(AllowDownloadsDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = allow_downloads_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/allow_downloads_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, AllowDownloadsDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, AllowDownloadsDialog, info_card_host);
    gtk_widget_class_bind_template_child(widget_class, AllowDownloadsDialog, info_card_content);
    gtk_widget_class_bind_template_child(widget_class, AllowDownloadsDialog, footer_box);
}
