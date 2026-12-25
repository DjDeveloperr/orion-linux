#include <gdk/gdk.h>
#include <adwaita.h>

#include "../app.h"
#include "add_web_extension_dialog.h"
#include "core/webkit_bridge.h"
#include "util/text_util.h"

struct _AddWebExtensionDialog
{
	AdwDialog parent;
    WebExtensions::ExtensionInfo extension;
    std::shared_ptr<WebExtensions::WebExtensionInstallSource> source;
    GtkLabel* add_label;
    GtkLabel* details_label;
    GtkBox* permissions_box;
    int response;
};

G_DEFINE_TYPE(AddWebExtensionDialog, add_web_extension_dialog, ADW_TYPE_DIALOG)

static std::string
describe_permission(const std::string& permission)
{
    if(permission == "<all_urls>" || permission == "*://*/*" || permission == "http://*/*" || permission == "https://*/*") {
        return _("Read and change your data on all websites");
    }
    if(permission.find("://") != std::string::npos) {
        return orion::text::translatef(_("Read and change data on %1$s"), permission.c_str());
    }
    if(permission == "tabs" || permission == "activeTab") {
        return _("Read your browser tabs and active page");
    }
    if(permission == "storage" || permission == "unlimitedStorage") {
        return _("Store extension data locally");
    }
    if(permission == "cookies") {
        return _("Read and modify cookies");
    }
    if(permission == "history") {
        return _("Read your browsing history");
    }
    if(permission == "bookmarks") {
        return _("Read and modify your bookmarks");
    }
    if(permission == "notifications") {
        return _("Display notifications");
    }
    if(permission == "contextMenus") {
        return _("Add items to the right-click context menu");
    }
    if(permission == "webRequest" || permission == "webRequestBlocking" || permission == "declarativeNetRequest" || permission == "declarativeNetRequestWithHostAccess") {
        return _("Inspect or block network requests");
    }
    if(permission == "scripting") {
        return _("Inject scripts and styles into websites");
    }
    if(permission == "clipboardRead" || permission == "clipboardWrite") {
        return _("Read or write clipboard contents");
    }
    if(permission == "alarms") {
        return _("Schedule background tasks");
    }
    return permission;
}

static const char*
extension_type_label(orion::ExtensionType type, bool from_safari_bundle)
{
    if(type == orion::ExtensionType::safari || from_safari_bundle) {
        return _("Safari WebExtension");
    }
    if(type == orion::ExtensionType::firefox) {
        return _("Firefox Extension");
    }
    if(type == orion::ExtensionType::chrome) {
        return _("Chrome Extension");
    }
    return _("Web Extension");
}

static void
populate_dialog_metadata(
    AddWebExtensionDialog* win,
    const std::string& display_name,
    const std::string& details,
    const std::vector<std::string>& permissions)
{
    std::string add_label_text = orion::text::translatef(
        _("Would you like to add the web extension '%1$s'?"),
        display_name.c_str());
    gtk_label_set_text(win->add_label, add_label_text.c_str());
    gtk_label_set_text(win->details_label, details.c_str());
    gtk_widget_set_visible(GTK_WIDGET(win->details_label), !details.empty());

    while(GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(win->permissions_box))) {
        gtk_box_remove(win->permissions_box, child);
    }

    auto append_bullet = [&](const std::string& text) {
        std::string line = "• " + text;
        GtkWidget* label = gtk_label_new(line.c_str());
        gtk_widget_set_halign(label, GTK_ALIGN_START);
        gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
        gtk_label_set_wrap(GTK_LABEL(label), TRUE);
        gtk_box_append(win->permissions_box, label);
    };

    if(permissions.empty()) {
        append_bullet(_("No special permissions requested."));
        return;
    }

    std::vector<std::string> unique_descriptions;
    for(const auto& perm : permissions) {
        std::string desc = describe_permission(perm);
        bool exists = false;
        for(const auto& existing : unique_descriptions) {
            if(existing == desc) {
                exists = true;
                break;
            }
        }
        if(!exists) {
            unique_descriptions.push_back(std::move(desc));
        }
    }

    constexpr size_t kMaxDisplayed = 6;
    const size_t count = std::min(unique_descriptions.size(), kMaxDisplayed);
    for(size_t i = 0; i < count; ++i) {
        append_bullet(unique_descriptions[i]);
    }
    if(unique_descriptions.size() > kMaxDisplayed) {
        const size_t remaining = unique_descriptions.size() - kMaxDisplayed;
        append_bullet(orion::text::translatef(
            _("and %1$zu more permission(s)"), remaining));
    }
}

AdwDialog*
add_web_extension_dialog_new(const WebExtensions::ExtensionInfo& extension, std::shared_ptr<WebExtensions::WebExtensionInstallSource> source)
{
    AddWebExtensionDialog* win = ADD_WEB_EXTENSION_DIALOG(g_object_new(ADD_WEB_EXTENSION_DIALOG_TYPE, NULL));
    win->extension = extension;
    win->source = source;
    win->response = GTK_RESPONSE_NONE;

    std::string name = extension.displayName.value_or("");
    std::string version = extension.version.value_or("");
    orion::ExtensionType type = global_core_api->internal_store().get_extension_type(extension);
    bool from_safari_bundle = false;
    int manifest_version = 0;
    std::vector<std::string> permissions;

    if(source) {
        const auto inspection = WebExtensions::inspect_extension_package(source->file_path());
        if(inspection.ok()) {
            if(name.empty()) name = inspection.name;
            if(version.empty()) version = inspection.version;
            if(type == orion::ExtensionType::not_set) type = inspection.detected_type;
            from_safari_bundle = inspection.from_safari_bundle;
            manifest_version = inspection.manifest_version;
            permissions = inspection.permissions;
        }
    }

    std::string details = extension_type_label(type, from_safari_bundle);
    if(!version.empty()) {
        details += " • v" + version;
    }
    if(manifest_version > 0) {
        details += " • MV" + std::to_string(manifest_version);
    }

    populate_dialog_metadata(win, name, details, permissions);
    return ADW_DIALOG(win);
}

AdwDialog*
add_web_extension_dialog_new_from_inspection(const WebExtensions::ExtensionPackageInspection& inspection)
{
    AddWebExtensionDialog* win = ADD_WEB_EXTENSION_DIALOG(g_object_new(ADD_WEB_EXTENSION_DIALOG_TYPE, NULL));
    win->response = GTK_RESPONSE_NONE;

    std::string details = extension_type_label(inspection.detected_type, inspection.from_safari_bundle);
    if(!inspection.version.empty()) {
        details += " • v" + inspection.version;
    }
    if(inspection.manifest_version > 0) {
        details += " • MV" + std::to_string(inspection.manifest_version);
    }
    populate_dialog_metadata(win, inspection.name, details, inspection.permissions);
    return ADW_DIALOG(win);
}

WebExtensions::ExtensionInfo
add_web_extension_dialog_extension(AddWebExtensionDialog* win)
{
    return win->extension;
}

std::shared_ptr<WebExtensions::WebExtensionInstallSource>
add_web_extension_dialog_source(AddWebExtensionDialog* win)
{
    return win->source;
}

int
add_web_extension_dialog_response(AddWebExtensionDialog* win)
{
    return win->response;
}

static void
on_add_clicked(GtkButton* button, AddWebExtensionDialog* win)
{
    if(win->response == GTK_RESPONSE_NONE) {
        win->response = GTK_RESPONSE_OK;
    }
    adw_dialog_close(ADW_DIALOG(win));
}

static void
on_cancel_clicked(GtkButton* button, AddWebExtensionDialog* win)
{
    win->response = GTK_RESPONSE_CANCEL;
    adw_dialog_close(ADW_DIALOG(win));
}

static void
add_web_extension_dialog_init(AddWebExtensionDialog* win)
{
    std::construct_at(&win->extension);
    std::construct_at(&win->source);
	gtk_widget_init_template(GTK_WIDGET(win));
}

static void
add_web_extension_dialog_finalize(GObject* gobject)
{
    AddWebExtensionDialog* win = ADD_WEB_EXTENSION_DIALOG(gobject);
    std::destroy_at(&win->extension);
    std::destroy_at(&win->source);
    G_OBJECT_CLASS(add_web_extension_dialog_parent_class)->finalize(gobject);
}

static void
add_web_extension_dialog_class_init(AddWebExtensionDialogClass* klass)
{
    G_OBJECT_CLASS(klass)->finalize = add_web_extension_dialog_finalize;
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
	gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/add_web_extension_dialog.ui");
    gtk_widget_class_bind_template_callback(widget_class, on_add_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_cancel_clicked);
    gtk_widget_class_bind_template_child(widget_class, AddWebExtensionDialog, add_label);
    gtk_widget_class_bind_template_child(widget_class, AddWebExtensionDialog, details_label);
    gtk_widget_class_bind_template_child(widget_class, AddWebExtensionDialog, permissions_box);
}
