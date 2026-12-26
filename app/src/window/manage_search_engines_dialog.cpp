#include <gdk/gdk.h>
#include <glib/gi18n.h>
#include <common/src/log.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "manage_search_engines_dialog.h"
#include "columnview/search_engines_columnview.h"
#include <vector>
#include <string>
#include <functional>

#include "util/action_util.h"
#include "window/add_search_engine_dialog.h"
#include "util/dialog_util.h"

struct _ManageSearchEnginesDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* list_card_host;
    GtkBox* list_card_content;
    GtkBox* footer_box;

    GtkColumnView* search_engines_column_view;
    GtkPopoverMenu* passwords_popover_menu;
};

G_DEFINE_TYPE(ManageSearchEnginesDialog, manage_search_engines_dialog, ADW_TYPE_DIALOG)

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 8, 10, 8, 10);
    gtk_widget_set_hexpand(card, TRUE);
    gtk_widget_set_vexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

AdwDialog*
manage_search_engines_dialog_new()
{
    auto* dialog = MANAGE_SEARCH_ENGINES_DIALOG(g_object_new(MANAGE_SEARCH_ENGINES_DIALOG_TYPE, NULL));
    if (dialog->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(dialog->chrome_card));
    }
    return ADW_DIALOG(dialog);
}

void
manage_search_engines_dialog_set_popover_menu(ManageSearchEnginesDialog* self, GtkPopoverMenu* popover_menu)
{
    if (self->passwords_popover_menu) {
        gtk_widget_unparent(GTK_WIDGET(self->passwords_popover_menu));
    }
    self->passwords_popover_menu = popover_menu;
    gtk_widget_set_parent(GTK_WIDGET(popover_menu), GTK_WIDGET(self));
}

static void
manage_search_engines_dialog_dispose(GObject* gobject)
{
    ManageSearchEnginesDialog* self = MANAGE_SEARCH_ENGINES_DIALOG(gobject);

    if (self->passwords_popover_menu) {
        gtk_widget_unparent(GTK_WIDGET(self->passwords_popover_menu));
        self->passwords_popover_menu = NULL;
    }

    G_OBJECT_CLASS(manage_search_engines_dialog_parent_class)->dispose(gobject);
}

static void
on_done_button_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_plus_button_clicked(CirrusButton*, gpointer user_data)
{
    AdwDialog* dialog = add_search_engine_dialog_new(orion::SearchEngineDto{});
    adw_dialog_present(dialog, GTK_WIDGET(user_data));
}

static void
on_minus_button_clicked(CirrusButton*, gpointer user_data)
{
    ManageSearchEnginesDialog* dialog = MANAGE_SEARCH_ENGINES_DIALOG(user_data);

    std::vector<orion::SearchEngineId> selected_ids;
    search_engines_column_view_get_selected_search_engine_ids(dialog->search_engines_column_view, &selected_ids);
    if (selected_ids.empty()) return;

    global_core_api->delete_search_engines(selected_ids, [](orion::Error err){
        VERIFY_LOG(err);
    });
}

static void
manage_search_engines_dialog_init(ManageSearchEnginesDialog* win)
{
    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    wrap_in_section_card(win->list_card_host, GTK_WIDGET(win->list_card_content));

    // Action footer: Add & Remove buttons (left), spacer, Done (right)
    GtkWidget* plus_btn = cirrus_button_new_icon("plus-large-symbolic", CK_BUTTON_SECONDARY);
    gtk_widget_set_tooltip_text(plus_btn, _("Add Search Engine"));
    g_signal_connect(plus_btn, "clicked", G_CALLBACK(on_plus_button_clicked), win);
    gtk_box_append(win->footer_box, plus_btn);

    GtkWidget* minus_btn = cirrus_button_new_icon("minus-large-symbolic", CK_BUTTON_SECONDARY);
    gtk_widget_set_tooltip_text(minus_btn, _("Remove Selected Search Engines"));
    g_signal_connect(minus_btn, "clicked", G_CALLBACK(on_minus_button_clicked), win);
    gtk_box_append(win->footer_box, minus_btn);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(win->footer_box, spacer);

    GtkWidget* done_btn = cirrus_button_new(_("Done"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(done_btn, 88, -1);
    g_signal_connect(done_btn, "clicked", G_CALLBACK(on_done_button_clicked), win);
    gtk_box_append(win->footer_box, done_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("Manage Search Engines"), body, 840, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);

    g_signal_connect(win->search_engines_column_view, "realize", G_CALLBACK(search_engines_column_view_realize), win);
    g_signal_connect(win->search_engines_column_view, "map", G_CALLBACK(search_engines_column_view_map), win);
    g_signal_connect(win->search_engines_column_view, "unmap", G_CALLBACK(search_engines_column_view_unmap), win);
}

static void
manage_search_engines_dialog_class_init(ManageSearchEnginesDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/manage_search_engines_dialog.ui");

    G_OBJECT_CLASS(klass)->dispose = manage_search_engines_dialog_dispose;

    gtk_widget_class_bind_template_child(widget_class, ManageSearchEnginesDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ManageSearchEnginesDialog, list_card_host);
    gtk_widget_class_bind_template_child(widget_class, ManageSearchEnginesDialog, list_card_content);
    gtk_widget_class_bind_template_child(widget_class, ManageSearchEnginesDialog, footer_box);

    gtk_widget_class_bind_template_child(widget_class, ManageSearchEnginesDialog, search_engines_column_view);
}
