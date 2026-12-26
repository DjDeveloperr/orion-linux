#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "profile_dialog.h"
#include "profiles_icon_selection_box.h"
#include "window/accelerator_widget/orion_accelerator_entry.h"

struct _ProfileDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* details_card_host;
    GtkBox* details_card_content;
    GtkBox* footer_box;

    GtkEntry* profile_name_entry;
    ProfilesIconSelectionBox* profiles_icon_selection_box;
    GtkWidget* setting_profile_template;
    GtkDropDown* setting_profile_template_dropdown;
    OrionAcceleratorEntry* accelerator_entry;
    CirrusButton* finish_button;

    orion::ProfileId id;
};

G_DEFINE_TYPE(ProfileDialog, profile_dialog, ADW_TYPE_DIALOG)

static void on_create_clicked(CirrusButton*, gpointer user_data);
static void on_edit_clicked(CirrusButton*, gpointer user_data);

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
set_sheet_chrome_title(GtkWidget* chrome_card, const char* title)
{
    if (!chrome_card) return;
    GtkWidget* root_box = cirrus_glass_card_get_child(CIRRUS_GLASS_CARD(chrome_card));
    if (!root_box) return;
    GtkWidget* header = gtk_widget_get_first_child(root_box);
    if (GTK_IS_CENTER_BOX(header)) {
        GtkWidget* center = gtk_center_box_get_center_widget(GTK_CENTER_BOX(header));
        if (GTK_IS_LABEL(center)) {
            gtk_label_set_text(GTK_LABEL(center), title ? title : "");
        }
    }
}

static AdwDialog*
profile_dialog_new_create_internal(
    ProfileDialogCreateDoneCb done_cb,
    const char* title,
    const char* finish_button_label,
    bool show_profile_template_selection
)
{
    ProfileDialog* dialog = PROFILE_DIALOG(g_object_new(PROFILE_DIALOG_TYPE, NULL));

    if (done_cb) {
        auto* done_cb_ptr = new ProfileDialogCreateDoneCb(std::move(done_cb));
        g_object_set_data_full(
            G_OBJECT(dialog),
            "profile-dialog-create-done-cb",
            done_cb_ptr,
            [](gpointer data){ delete static_cast<ProfileDialogCreateDoneCb*>(data); }
        );
    }

    adw_dialog_set_title(ADW_DIALOG(dialog), title);
    set_sheet_chrome_title(dialog->chrome_card, title);
    cirrus_button_set_label(dialog->finish_button, finish_button_label);

    gtk_widget_set_visible(GTK_WIDGET(dialog->setting_profile_template), show_profile_template_selection);
    gtk_widget_set_visible(GTK_WIDGET(dialog->setting_profile_template_dropdown), show_profile_template_selection);
    gtk_drop_down_set_selected(dialog->setting_profile_template_dropdown, 0); // default to "Clean Profile"

    g_signal_connect(dialog->finish_button, "clicked", G_CALLBACK(on_create_clicked), dialog);

    if (dialog->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(dialog->chrome_card));
    }

    return ADW_DIALOG(dialog);
}

AdwDialog*
profile_dialog_new_create(ProfileDialogCreateDoneCb done_cb)
{
    return profile_dialog_new_create_internal(
        std::move(done_cb),
        _("New Profile"),
        _("Create"),
        true
    );
}

AdwDialog*
profile_dialog_new_import(ProfileDialogCreateDoneCb done_cb)
{
    return profile_dialog_new_create_internal(
        std::move(done_cb),
        _("Import Profile"),
        _("Import"),
        false
    );
}

AdwDialog*
profile_dialog_new_edit(orion::ProfileId id)
{
    ProfileDialog* dialog = PROFILE_DIALOG(g_object_new(PROFILE_DIALOG_TYPE, NULL));

    adw_dialog_set_title(ADW_DIALOG(dialog), _("Edit Profile"));
    set_sheet_chrome_title(dialog->chrome_card, _("Edit Profile"));
    cirrus_button_set_label(dialog->finish_button, _("Save"));
    gtk_widget_set_visible(GTK_WIDGET(dialog->setting_profile_template), FALSE);
    g_signal_connect(dialog->finish_button, "clicked", G_CALLBACK(on_edit_clicked), dialog);
    dialog->id = id;

    if (dialog->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(dialog->chrome_card));
    }

    gtk_widget_set_sensitive(GTK_WIDGET(dialog), FALSE);

    auto wrapped_ref = std::make_shared<orion::gtk::WeakRefWrapper>(dialog);
    global_core_api->get_profiles({id}, [wrapped_ref](orion::GetProfilesReply reply){
        VERIFY_LOG(reply.err);
        ProfileDialog* dialog = PROFILE_DIALOG(wrapped_ref->get());
        if (dialog)
        {
            if (reply.profiles.size() != 1)
            {
                orion::log_warning("couldn't get profile for editing, does it exist?");
                adw_dialog_close(ADW_DIALOG(dialog));
            }
            else
            {
                orion::ProfileDto dto = reply.profiles.at(0);
                gtk_editable_set_text(GTK_EDITABLE(dialog->profile_name_entry), dto.name.c_str());
                profiles_icon_selection_set_selection(dialog->profiles_icon_selection_box, dto.icon_name.c_str());
                orion_accelerator_entry_set_accelerator_from_string(dialog->accelerator_entry, dto.keyboard_shortcut.c_str());
                gtk_widget_set_sensitive(GTK_WIDGET(dialog), TRUE);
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
on_create_clicked(CirrusButton*, gpointer user_data)
{
    ProfileDialog* dialog = PROFILE_DIALOG(user_data);
    const char* icon_name = profiles_icon_selection_get_current_selection(dialog->profiles_icon_selection_box);
    const char* name = gtk_editable_get_text(GTK_EDITABLE(dialog->profile_name_entry));
    if (icon_name != NULL && strlen(name) > 0)
    {
        orion::CreateProfileQuery query;
        query.name = name;
        query.icon_name = icon_name;
        query.keyboard_shortcut = orion_accelerator_entry_get_accelerator_string(dialog->accelerator_entry);

        ProfileDialogCreateDoneCb done_cb;
        auto* done_cb_ptr = static_cast<ProfileDialogCreateDoneCb*>(
            g_object_get_data(G_OBJECT(dialog), "profile-dialog-create-done-cb")
        );
        if (done_cb_ptr) {
            done_cb = *done_cb_ptr;
        }

        orion::gtk::WeakRefWrapper dialog_weak(dialog);
        global_core_api->create_profile(query, [dialog_weak, done_cb = std::move(done_cb)](orion::CreateProfileReply reply){
            VERIFY_LOG(reply.err);

            if (done_cb) {
                done_cb(reply);
            }

            auto dialog_strong = dialog_weak.lock();
            if (!dialog_strong) return;
            ProfileDialog* dialog = PROFILE_DIALOG(dialog_strong.get());
            adw_dialog_close(ADW_DIALOG(dialog));
        });
    }
}

static void
on_edit_clicked(CirrusButton*, gpointer user_data)
{
    ProfileDialog* dialog = PROFILE_DIALOG(user_data);

    const char* icon_name = profiles_icon_selection_get_current_selection(dialog->profiles_icon_selection_box);
    const char* name = gtk_editable_get_text(GTK_EDITABLE(dialog->profile_name_entry));
    if (icon_name != NULL && strlen(name) > 0)
    {
        orion::UpdateProfileQuery query;
        query.id = dialog->id;
        query.update_name = true;
        query.name = name;
        query.update_icon_name = true;
        query.icon_name = icon_name;
        query.keyboard_shortcut = orion_accelerator_entry_get_accelerator_string(dialog->accelerator_entry);
        global_core_api->update_profile(query, [](orion::Error err){VERIFY_LOG(err);});
        adw_dialog_close(ADW_DIALOG(user_data));
    }
}

static void
on_profile_name_entry_changed(GtkEntry* entry, gpointer user_data)
{
    gtk_widget_set_sensitive(GTK_WIDGET(user_data), gtk_entry_get_text_length(entry) > 0);
}

static void
profile_dialog_finalize(GObject* object)
{
    ProfileDialog* self = PROFILE_DIALOG(object);
    std::destroy_at(&self->id);
    G_OBJECT_CLASS(profile_dialog_parent_class)->finalize(object);
}

static void
profile_dialog_init(ProfileDialog* win)
{
    std::construct_at(&win->id);

    g_type_ensure(PROFILES_ICON_SELECTION_BOX_TYPE);

    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    wrap_in_section_card(win->details_card_host, GTK_WIDGET(win->details_card_content));

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), win);
    gtk_box_append(win->footer_box, cancel_btn);

    GtkWidget* finish_btn = cirrus_button_new(_("Create"), CK_BUTTON_PRIMARY);
    gtk_widget_set_size_request(finish_btn, 96, -1);
    gtk_widget_set_sensitive(finish_btn, FALSE);
    win->finish_button = CIRRUS_BUTTON(finish_btn);
    gtk_box_append(win->footer_box, finish_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("New Profile"), body, 460, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);

    g_signal_connect(win->profile_name_entry, "changed", G_CALLBACK(on_profile_name_entry_changed), win->finish_button);
}

static void
profile_dialog_class_init(ProfileDialogClass* klass)
{
    G_OBJECT_CLASS(klass)->finalize = profile_dialog_finalize;
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/profile_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, ProfileDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, ProfileDialog, details_card_host);
    gtk_widget_class_bind_template_child(widget_class, ProfileDialog, details_card_content);
    gtk_widget_class_bind_template_child(widget_class, ProfileDialog, footer_box);

    gtk_widget_class_bind_template_child(widget_class, ProfileDialog, profile_name_entry);
    gtk_widget_class_bind_template_child(widget_class, ProfileDialog, profiles_icon_selection_box);
    gtk_widget_class_bind_template_child(widget_class, ProfileDialog, setting_profile_template);
    gtk_widget_class_bind_template_child(widget_class, ProfileDialog, setting_profile_template_dropdown);
    gtk_widget_class_bind_template_child(widget_class, ProfileDialog, accelerator_entry);
}
