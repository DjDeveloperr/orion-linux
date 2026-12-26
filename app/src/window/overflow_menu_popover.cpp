#include <gtk/gtk.h>
#include <glib/gi18n.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "overflow_menu_popover.h"

struct _OverflowMenuPopover
{
    GtkPopover parent;

    GtkBox* glass_host;
    GtkBox* content_box;
    CirrusGlassCard* glass_card;
};

G_DEFINE_TYPE(OverflowMenuPopover, overflow_menu_popover, GTK_TYPE_POPOVER)

GtkPopover*
overflow_menu_popover_new()
{
    return GTK_POPOVER(g_object_new(OVERFLOW_MENU_POPOVER_TYPE, NULL));
}

static void
overflow_menu_popover_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(overflow_menu_popover_parent_class)->map(widget);
    auto* self = G_TYPE_CHECK_INSTANCE_CAST(widget, OVERFLOW_MENU_POPOVER_TYPE, OverflowMenuPopover);
    if (self->glass_card) {
        cirrus_glass_card_animate_entrance(self->glass_card);
    }
}

static void
overflow_menu_popover_dispose(GObject* object)
{
    gtk_widget_dispose_template(GTK_WIDGET(object), OVERFLOW_MENU_POPOVER_TYPE);
    G_OBJECT_CLASS(overflow_menu_popover_parent_class)->dispose(object);
}

static void
overflow_menu_popover_init(OverflowMenuPopover* win)
{
    gtk_widget_init_template(GTK_WIDGET(win));

    // Wrap template content_box inside a pure-GPU CirrusGlassCard (CK_CARD_POPOVER)
    g_object_ref(win->content_box);
    gtk_box_remove(win->glass_host, GTK_WIDGET(win->content_box));
    GtkWidget* glass_card = cirrus_glass_card_new(CK_CARD_POPOVER, 16.0f);
    gtk_widget_set_hexpand(glass_card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(glass_card), GTK_WIDGET(win->content_box));
    gtk_box_append(win->glass_host, glass_card);
    g_object_unref(win->content_box);
    win->glass_card = CIRRUS_GLASS_CARD(glass_card);
}

static void
overflow_menu_popover_class_init(OverflowMenuPopoverClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = overflow_menu_popover_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = overflow_menu_popover_map;
    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/overflow_menu_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, OverflowMenuPopover, glass_host);
    gtk_widget_class_bind_template_child(widget_class, OverflowMenuPopover, content_box);
}
