#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <gdk/gdk.h>
#include <glib/gi18n.h>
#include <common/src/log.h>
#include <webkit/webkit.h>
#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "permissions_request_dialog.h"
#include "../util/text_util.h"
#include "orion_webview_tabview_widgets/permission_handler.h"

namespace //force internal linkage to avoid potential ODR violations
{
    struct PermissionReqestDialogCppWrapper
    {
        std::string website;
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr;
    };

    std::string sanitize_brand_text(std::string text)
    {
        const std::string from = "Orion";
        const std::string to = "Cirrus";
        size_t pos = 0;
        while ((pos = text.find(from, pos)) != std::string::npos) {
            text.replace(pos, from.size(), to);
            pos += to.size();
        }
        return text;
    }
}

struct _PermissionsRequestDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* info_card_host;
    GtkBox* info_card_content;
    GtkBox* footer_box;

    GtkLabel* perm_label;
    GtkLabel* change_label;
    gboolean request_handeled;
    PermissionHandler* handler;
    PermissionReqestDialogCppWrapper cpp_wrapper;
};

G_DEFINE_TYPE(PermissionsRequestDialog, permissions_request_dialog, ADW_TYPE_DIALOG)

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 16, 16, 16, 16);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

AdwDialog*
permissions_request_dialog_new(
    PermissionHandler* handler, const std::string& website, std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr)
{
    orion::log_debug("permissions_request_dialog_new");
    PermissionsRequestDialog* dialog = PERMISSIONS_REQUEST_DIALOG(g_object_new(PERMISSIONS_REQUEST_DIALOG_TYPE, NULL));

    dialog->cpp_wrapper.request_ultra_ptr = request_ultra_ptr;

    dialog->handler = handler;
    dialog->cpp_wrapper.website = website;

    gtk_label_set_text(dialog->perm_label, sanitize_brand_text(handler->primary_description(website)).c_str());
    gtk_label_set_text(dialog->change_label, sanitize_brand_text(handler->secondary_description()).c_str());

    return ADW_DIALOG(dialog);
}

static void
resolve_request(gpointer user_data, gboolean allow, gboolean remember_choice)
{
    PermissionsRequestDialog* dialog = PERMISSIONS_REQUEST_DIALOG(user_data);
    WebKitPermissionRequest* request = WEBKIT_PERMISSION_REQUEST(dialog->cpp_wrapper.request_ultra_ptr.get()->get());

    if (allow) {
        webkit_permission_request_allow(request);
    } else {
        webkit_permission_request_deny(request);
    }

    if (remember_choice)
    {
        if (allow) {
            dialog->handler->allow_persistently(dialog->cpp_wrapper.website);
        } else {
            dialog->handler->deny_persistently(dialog->cpp_wrapper.website);
        }
    }

    orion::log_debug(
        "user chose: permission is granted: %s, choice is remembered: %s",
        allow ? "TRUE" : "FALSE",
        remember_choice ? "TRUE" : "FALSE"
    );

    dialog->request_handeled = TRUE;

    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
on_allow_once_button_clicked(CirrusButton*, gpointer user_data)
{
    resolve_request(user_data, TRUE, FALSE);
}

static void
on_allow_always_button_clicked(CirrusButton*, gpointer user_data)
{
    resolve_request(user_data, TRUE, TRUE);
}

static void
on_never_allow_button_clicked(CirrusButton*, gpointer user_data)
{
    resolve_request(user_data, FALSE, TRUE);
}

static void
on_dont_allow_button_clicked(CirrusButton*, gpointer user_data)
{
    resolve_request(user_data, FALSE, FALSE);
}

static void
permissions_request_dialog_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(permissions_request_dialog_parent_class)->map(widget);
    PermissionsRequestDialog* self = PERMISSIONS_REQUEST_DIALOG(widget);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

static void
permissions_request_dialog_init(PermissionsRequestDialog* win)
{
    std::construct_at(&win->cpp_wrapper);
    win->request_handeled = FALSE;

    gtk_widget_init_template(GTK_WIDGET(win));
    adw_dialog_set_follows_content_size(ADW_DIALOG(win), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(win), TRUE);

    wrap_in_section_card(win->info_card_host, GTK_WIDGET(win->info_card_content));

    // Stacked Tahoe CirrusButtons matching macOS permission prompt hierarchy
    GtkWidget* allow_once_btn = cirrus_button_new(_("Allow Once"), CK_BUTTON_PRIMARY);
    gtk_widget_set_hexpand(allow_once_btn, TRUE);
    gtk_widget_set_halign(allow_once_btn, GTK_ALIGN_FILL);
    g_signal_connect(allow_once_btn, "clicked", G_CALLBACK(on_allow_once_button_clicked), win);
    gtk_box_append(win->footer_box, allow_once_btn);

    GtkWidget* allow_always_btn = cirrus_button_new(_("Always Allow for This Website"), CK_BUTTON_SECONDARY);
    gtk_widget_set_hexpand(allow_always_btn, TRUE);
    gtk_widget_set_halign(allow_always_btn, GTK_ALIGN_FILL);
    g_signal_connect(allow_always_btn, "clicked", G_CALLBACK(on_allow_always_button_clicked), win);
    gtk_box_append(win->footer_box, allow_always_btn);

    GtkWidget* never_allow_btn = cirrus_button_new(_("Never for This Website"), CK_BUTTON_DESTRUCTIVE);
    gtk_widget_set_hexpand(never_allow_btn, TRUE);
    gtk_widget_set_halign(never_allow_btn, GTK_ALIGN_FILL);
    g_signal_connect(never_allow_btn, "clicked", G_CALLBACK(on_never_allow_button_clicked), win);
    gtk_box_append(win->footer_box, never_allow_btn);

    GtkWidget* dont_allow_btn = cirrus_button_new(_("Don't Allow"), CK_BUTTON_SECONDARY);
    gtk_widget_set_hexpand(dont_allow_btn, TRUE);
    gtk_widget_set_halign(dont_allow_btn, GTK_ALIGN_FILL);
    gtk_widget_set_margin_top(dont_allow_btn, 4);
    g_signal_connect(dont_allow_btn, "clicked", G_CALLBACK(on_dont_allow_button_clicked), win);
    gtk_box_append(win->footer_box, dont_allow_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(win->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(win), nullptr);
    win->chrome_card = cirrus_sheet_chrome_new(_("Website Permission"), body, 400, ADW_DIALOG(win));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(win), win->chrome_card);
}

static void
permissions_request_dialog_finalize(GObject* object)
{
    orion::log_debug("permissions_request_dialog_finalize()");
    PermissionsRequestDialog* dialog = PERMISSIONS_REQUEST_DIALOG(object);

    if (!dialog->request_handeled && dialog->cpp_wrapper.request_ultra_ptr) {
        orion::log_debug("permissions_request_dialog: dialog closed -> cancelling request");
        WebKitPermissionRequest* request = WEBKIT_PERMISSION_REQUEST(dialog->cpp_wrapper.request_ultra_ptr.get()->get());
        webkit_permission_request_deny(request);
    }

    std::destroy_at(&dialog->cpp_wrapper);
    G_OBJECT_CLASS(permissions_request_dialog_parent_class)->finalize(object);
}

static void
permissions_request_dialog_class_init(PermissionsRequestDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->finalize = permissions_request_dialog_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = permissions_request_dialog_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/permissions_request_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, PermissionsRequestDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, PermissionsRequestDialog, info_card_host);
    gtk_widget_class_bind_template_child(widget_class, PermissionsRequestDialog, info_card_content);
    gtk_widget_class_bind_template_child(widget_class, PermissionsRequestDialog, footer_box);
    gtk_widget_class_bind_template_child(widget_class, PermissionsRequestDialog, perm_label);
    gtk_widget_class_bind_template_child(widget_class, PermissionsRequestDialog, change_label);
}

#endif
