#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "edit_bookmark_dialog.h"

struct _EditBookmarkDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* details_card_host;
    GtkBox* details_card_content;
    GtkBox* footer_box;

    std::optional<orion::BookmarkId> id;
    GtkEntry* title_entry;
    GtkEntry* address_entry;
    GtkEntry* invocation_keyword_entry;
};

G_DEFINE_TYPE(EditBookmarkDialog, edit_bookmark_dialog, ADW_TYPE_DIALOG)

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

AdwDialog*
edit_bookmark_dialog_new()
{
    auto* dialog = EDIT_BOOKMARK_DIALOG(g_object_new(EDIT_BOOKMARK_DIALOG_TYPE, NULL));
    if (dialog->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(dialog->chrome_card));
    }
    return ADW_DIALOG(dialog);
}

AdwDialog*
edit_bookmark_dialog_new_for_id(orion::BookmarkId id)
{
    EditBookmarkDialog* dialog = static_cast<EditBookmarkDialog*>(g_object_new(EDIT_BOOKMARK_DIALOG_TYPE, NULL));
    dialog->id = id;
    if (dialog->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(dialog->chrome_card));
    }

    auto wrapped_ref = std::make_shared<orion::gtk::WeakRefWrapper>(dialog);

    orion::GetBookmarksQuery query{
        .ids = {id},
    };
    global_core_api->get_bookmarks(query, [wrapped_ref](orion::GetBookmarksReply reply){
        VERIFY_LOG(reply.err);

        EditBookmarkDialog* dialog = EDIT_BOOKMARK_DIALOG(wrapped_ref->get());
        if (dialog)
        {
            if (!reply.bookmarks.empty())
            {
                orion::BookmarkDto bookmark = reply.bookmarks.at(0);
                gtk_editable_set_text(GTK_EDITABLE(dialog->title_entry), bookmark.name.c_str());
                gtk_editable_set_text(GTK_EDITABLE(dialog->address_entry), bookmark.address.c_str());
                gtk_editable_set_text(GTK_EDITABLE(dialog->invocation_keyword_entry), bookmark.invocation_keyword.c_str());
            }
            g_object_unref(dialog);
        }
    });
    return ADW_DIALOG(dialog);
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_remove_clicked(CirrusButton*, gpointer user_data)
{
    EditBookmarkDialog* dialog = EDIT_BOOKMARK_DIALOG(user_data);
    if (dialog->id)
    {
        auto id = dialog->id.value();
        global_core_api->delete_bookmarks({id}, [](orion::Error err){VERIFY_LOG(err);});
    }
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_save_clicked(CirrusButton*, gpointer user_data)
{
    EditBookmarkDialog* dialog = EDIT_BOOKMARK_DIALOG(user_data);
    if (dialog->id)
    {
        orion::UpdateBookmarkQuery query;

        query.id = dialog->id.value();

        query.update_name = true;
        query.update_address = true;
        query.update_invocation_keyword = true;

        query.name = gtk_editable_get_text(GTK_EDITABLE(dialog->title_entry));
        query.address = gtk_editable_get_text(GTK_EDITABLE(dialog->address_entry));
        query.invocation_keyword = gtk_editable_get_text(GTK_EDITABLE(dialog->invocation_keyword_entry));

        global_core_api->update_bookmark(query, [](orion::Error err){VERIFY_LOG(err);});
    }
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
edit_bookmark_dialog_finalize(GObject* object)
{
    EditBookmarkDialog* self = EDIT_BOOKMARK_DIALOG(object);
    std::destroy_at(&self->id);
    G_OBJECT_CLASS(edit_bookmark_dialog_parent_class)->finalize(object);
}

static void
edit_bookmark_dialog_init(EditBookmarkDialog* win)
{
    std::construct_at(&win->id);
    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    wrap_in_section_card(win->details_card_host, GTK_WIDGET(win->details_card_content));

    // Action footer: Remove Bookmark (destructive left), spacer, Cancel + Save (right)
    GtkWidget* remove_btn = cirrus_button_new(_("Remove Bookmark"), CK_BUTTON_DESTRUCTIVE);
    g_signal_connect(remove_btn, "clicked", G_CALLBACK(on_remove_clicked), win);
    gtk_box_append(win->footer_box, remove_btn);

    GtkWidget* spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(win->footer_box, spacer);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), win);
    gtk_box_append(win->footer_box, cancel_btn);

    GtkWidget* save_btn = cirrus_button_new(_("Save"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(save_btn, 88, -1);
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_save_clicked), win);
    gtk_box_append(win->footer_box, save_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("Edit Bookmark"), body, 480, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);
}

static void
edit_bookmark_dialog_class_init(EditBookmarkDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    G_OBJECT_CLASS(klass)->finalize = edit_bookmark_dialog_finalize;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/edit_bookmark_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, EditBookmarkDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, EditBookmarkDialog, details_card_host);
    gtk_widget_class_bind_template_child(widget_class, EditBookmarkDialog, details_card_content);
    gtk_widget_class_bind_template_child(widget_class, EditBookmarkDialog, footer_box);

    gtk_widget_class_bind_template_child(widget_class, EditBookmarkDialog, title_entry);
    gtk_widget_class_bind_template_child(widget_class, EditBookmarkDialog, address_entry);
    gtk_widget_class_bind_template_child(widget_class, EditBookmarkDialog, invocation_keyword_entry);
}
