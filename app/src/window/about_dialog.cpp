#include <gtk/gtk.h>
#include <glib/gi18n.h>
#include <string>
#include <sstream>

#include "app.h"
#include "about_dialog.h"
#include "util/webkit_util.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

struct _AboutDialog
{
	AdwDialog parent;
};

G_DEFINE_TYPE(AboutDialog, about_dialog, ADW_TYPE_DIALOG)

AdwDialog*
about_dialog_new()
{
	return ADW_DIALOG(g_object_new(ABOUT_DIALOG_TYPE, NULL));
}

static void
about_dialog_init(AboutDialog* win)
{
	gtk_widget_init_template(GTK_WIDGET(win));
}

static void
on_button_clicked(GtkButton* button, gpointer user_data)
{
	g_print("Button clicked!\n");
}

static void
about_dialog_class_init(AboutDialogClass* klass)
{
	gtk_widget_class_set_template_from_resource(GTK_WIDGET_CLASS(klass), GRESOURCE_PREFIX "/src/window/about_window.ui");

	gtk_widget_class_bind_template_callback(GTK_WIDGET_CLASS(klass), on_button_clicked);
}

AdwDialog*
about_dialog_new_adw()
{
    const char* developers[] = {
        "DjDeveloperr",
        "DoublOne Studios (upstream Orion)",
        NULL,
    };

    std::string version = APPLICATION_VERSION " (WebKit " + orion::webkit::get_webkit_version() + ")";
    orion::log_debug("WebKit version: %s", orion::webkit::get_webkit_version().c_str());

    AdwDialog* dialog = adw_about_dialog_new_from_appdata(
        // This loads the release notes from the app metainfo file into "What's New" section
        GRESOURCE_PREFIX "/app.metainfo.xml", // path to the app metainfo file
        APPLICATION_VERSION // release notes version
    );

    g_object_set(G_OBJECT(dialog),
        "application-name", APPLICATION_NAME,
        "application-icon", "orion-logo",
        "version", version.c_str(),
        "website", "https://github.com/DjDeveloperr/dew",
        "comments", _("Liquid Glass WebKit browser for Linux."),
        "copyright", "© DjDeveloperr; based on Orion by DoublOne Studios & Kagi",
        "issue-url", "https://github.com/DjDeveloperr/dew/issues/new",
        "support-url", "https://github.com/DjDeveloperr/dew/issues",
        "license-type", GTK_LICENSE_APACHE_2_0,
        "developers", developers,
        NULL);

    return ADW_DIALOG(dialog);
}
