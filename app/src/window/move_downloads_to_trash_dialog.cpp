#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "move_downloads_to_trash_dialog.h"

struct _MoveDownloadsToTrashDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* footer_box;
};

G_DEFINE_TYPE(MoveDownloadsToTrashDialog, move_downloads_to_trash_dialog, ADW_TYPE_DIALOG)

enum {
    SIGNAL_FINISHED,
    N_SIGNALS,
};

static guint obj_signals[N_SIGNALS];

static void
on_cancel_button_clicked(CirrusButton*, gpointer user_data)
{
    auto* win = static_cast<MoveDownloadsToTrashDialog*>(user_data);
    g_signal_emit(win, obj_signals[SIGNAL_FINISHED], 0, MoveDownloadsToTrashDialogResult::cancel);
    adw_dialog_close(ADW_DIALOG(win));
}

static void
on_confirm_button_clicked(CirrusButton*, gpointer user_data)
{
    auto* win = static_cast<MoveDownloadsToTrashDialog*>(user_data);
    g_signal_emit(win, obj_signals[SIGNAL_FINISHED], 0, MoveDownloadsToTrashDialogResult::confirm);
    adw_dialog_close(ADW_DIALOG(win));
}

AdwDialog*
move_downloads_to_trash_dialog_new()
{
    auto* dialog = static_cast<MoveDownloadsToTrashDialog*>(g_object_new(MOVE_DOWNLOADS_TO_TRASH_DIALOG_TYPE, NULL));
    if (dialog->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(dialog->chrome_card));
    }
    return ADW_DIALOG(dialog);
}

static void
move_downloads_to_trash_dialog_init(MoveDownloadsToTrashDialog* win)
{
    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_button_clicked), win);
    gtk_box_append(win->footer_box, cancel_btn);

    GtkWidget* trash_btn = cirrus_button_new(_("Move to Trash"), CK_BUTTON_DESTRUCTIVE);
    gtk_widget_set_size_request(trash_btn, 124, -1);
    g_signal_connect(trash_btn, "clicked", G_CALLBACK(on_confirm_button_clicked), win);
    gtk_box_append(win->footer_box, trash_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("Move Downloads to Trash"), body, 400, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);
}

static void
move_downloads_to_trash_dialog_class_init(MoveDownloadsToTrashDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/move_downloads_to_trash_dialog.ui");

    obj_signals[SIGNAL_FINISHED] = g_signal_new("finished", MOVE_DOWNLOADS_TO_TRASH_DIALOG_TYPE, GSignalFlags(0), 0, NULL, NULL,
        g_cclosure_marshal_generic, G_TYPE_NONE, 1, G_TYPE_INT);

    gtk_widget_class_bind_template_child(widget_class, MoveDownloadsToTrashDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, MoveDownloadsToTrashDialog, footer_box);
}
