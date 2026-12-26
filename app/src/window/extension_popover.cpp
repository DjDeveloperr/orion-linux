#include <gtk/gtk.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "extension_popover.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

#include <webextensions/webview_factory_host.h>

#include <window/main_window/main_window.h>

struct _ExtensionPopover
{
    GtkPopover parent;
    GtkBox* glass_host;
    AdwBin* content_bin;
    CirrusGlassCard* glass_card;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    WebKitWebView* content_webview;
#endif
    orion::ExtensionId id;
};

G_DEFINE_TYPE(ExtensionPopover, extension_popover, GTK_TYPE_POPOVER)

GtkPopover*
extension_popover_new(orion::ExtensionId id)
{
    ExtensionPopover* self = EXTENSION_POPOVER(g_object_new(EXTENSION_POPOVER_TYPE, NULL));
    self->id = id;
    return GTK_POPOVER(self);
}

static void
extension_popover_attached(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(extension_popover_parent_class)->root(widget);

    ExtensionPopover* self = EXTENSION_POPOVER(widget);
    orion::gtk::WeakRefWrapper weak_ref(self);
    WebExtensionWebViewFactory& factory = main_window_get_current_webview_factory(MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(widget))));
    factory.web_view_for_extension_popup(self->id, [weak_ref](WebViewRef web_view){
        auto ref = weak_ref.lock();
        if(!ref || !web_view) {
            return;
        }
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        ExtensionPopover* self = EXTENSION_POPOVER(ref.get());
        
        WebKitWebView* content_webview = WEBKIT_WEB_VIEW(web_view.release());
        self->content_webview = content_webview;
        adw_bin_set_child(self->content_bin, GTK_WIDGET(self->content_webview));
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    });
}

static void
extension_popover_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(extension_popover_parent_class)->map(widget);
    ExtensionPopover* self = EXTENSION_POPOVER(widget);
    if (self->glass_card) {
        cirrus_glass_card_animate_entrance(self->glass_card);
    }
}

static void
extension_popover_init(ExtensionPopover* self)
{
    std::construct_at(&self->id);
    gtk_widget_init_template(GTK_WIDGET(self));

    // Wrap extension popup content_bin inside a pure-GPU CirrusGlassCard (CK_CARD_POPOVER)
    g_object_ref(self->content_bin);
    gtk_box_remove(self->glass_host, GTK_WIDGET(self->content_bin));
    GtkWidget* glass_card = cirrus_glass_card_new(CK_CARD_POPOVER, 16.0f);
    gtk_widget_set_hexpand(glass_card, TRUE);
    gtk_widget_set_vexpand(glass_card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(glass_card), GTK_WIDGET(self->content_bin));
    gtk_box_append(self->glass_host, glass_card);
    g_object_unref(self->content_bin);
    self->glass_card = CIRRUS_GLASS_CARD(glass_card);
}

static void
extension_popover_dispose(GObject* gobject)
{
    ExtensionPopover* self = EXTENSION_POPOVER(gobject);
    self->glass_card = nullptr;
    gtk_widget_dispose_template(GTK_WIDGET(self), EXTENSION_POPOVER_TYPE);
    G_OBJECT_CLASS(extension_popover_parent_class)->dispose(gobject);
}

static void
extension_popover_finalize(GObject* gobject)
{
    ExtensionPopover* self = EXTENSION_POPOVER(gobject);
    std::destroy_at(&self->id);
    G_OBJECT_CLASS(extension_popover_parent_class)->finalize(gobject);
}

static void
extension_popover_class_init(ExtensionPopoverClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = extension_popover_dispose;
    object_class->finalize = extension_popover_finalize;
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/extension_popover.ui");
    widget_class->root = extension_popover_attached;
    widget_class->map = extension_popover_map;
    gtk_widget_class_bind_template_child(widget_class, ExtensionPopover, glass_host);
    gtk_widget_class_bind_template_child(widget_class, ExtensionPopover, content_bin);
}
