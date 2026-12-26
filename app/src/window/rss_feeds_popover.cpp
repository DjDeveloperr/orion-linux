#include <gtk/gtk.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "rss_feeds_popover.h"
#include "util/action_util.h"

struct _RssFeedsPopover
{
    GtkPopover parent;

    GtkBox* glass_host;
    GtkScrolledWindow* content_scroll;
    CirrusGlassCard* glass_card;
};

G_DEFINE_TYPE(RssFeedsPopover, rss_feeds_popover, GTK_TYPE_POPOVER)

GtkPopover*
rss_feeds_popover_new()
{
    return GTK_POPOVER(g_object_new(RSS_FEEDS_POPOVER_TYPE, NULL));
}

static void
rss_feeds_popover_map(GtkWidget* widget)
{
    if (gtk_popover_get_has_arrow(GTK_POPOVER(widget))) {
        gtk_popover_set_has_arrow(GTK_POPOVER(widget), FALSE);
    }
    GTK_WIDGET_CLASS(rss_feeds_popover_parent_class)->map(widget);
    RssFeedsPopover* self = RSS_FEEDS_POPOVER(widget);
    if (self->glass_card) {
        cirrus_glass_card_animate_entrance(self->glass_card);
    }
}

static void
rss_feeds_popover_dispose(GObject* object)
{
    gtk_widget_dispose_template(GTK_WIDGET(object), RSS_FEEDS_POPOVER_TYPE);
    G_OBJECT_CLASS(rss_feeds_popover_parent_class)->dispose(object);
}

static void //TODO: make these work, maybe with less menu button hacks
rss_feeds_popover_init(RssFeedsPopover* win)
{
    gtk_widget_init_template(GTK_WIDGET(win));

    // Wrap template content_scroll inside a pure-GPU CirrusGlassCard (CK_CARD_POPOVER)
    g_object_ref(win->content_scroll);
    gtk_box_remove(win->glass_host, GTK_WIDGET(win->content_scroll));
    GtkWidget* glass_card = cirrus_glass_card_new(CK_CARD_POPOVER, 16.0f);
    gtk_widget_set_hexpand(glass_card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(glass_card), GTK_WIDGET(win->content_scroll));
    gtk_box_append(win->glass_host, glass_card);
    g_object_unref(win->content_scroll);
    win->glass_card = CIRRUS_GLASS_CARD(glass_card);
}

static void
rss_feeds_popover_class_init(RssFeedsPopoverClass* klass) //TODO: add emojichooser popover to allow for
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = rss_feeds_popover_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = rss_feeds_popover_map;
    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/rss_feeds_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, RssFeedsPopover, glass_host);
    gtk_widget_class_bind_template_child(widget_class, RssFeedsPopover, content_scroll);
}
