#include <gtk/gtk.h>
#include <glib/gi18n.h>
#include <common/src/log.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "window_list_popover.h"
#include "util/action_util.h"
#include "window/columnview/window_list_synced_devices_listview.h"

// TODO: rename this to WindowListDialog
struct _WindowListPopover
{
    AdwDialog parent;

    GtkBox* glass_host;
    GtkBox* content_box;
    GtkListView* synced_devices_list_view;

    CirrusGlassCard* glass_card;
};

G_DEFINE_TYPE(WindowListPopover, window_list_popover, ADW_TYPE_DIALOG)

// TODO: fix this hack
// This is a workaround - this stores the last window list popover needed to handle the "response" signal
static WindowListPopover* window_list_popover;

AdwDialog*
window_list_popover_new()
{
    auto popover = ADW_DIALOG(g_object_new(WINDOW_LIST_POPOVER_TYPE, NULL));
    window_list_popover = WINDOW_LIST_POPOVER(popover);
    return popover;
}

static void
on_view_stack_notify_visible_child(AdwViewStack*, GParamSpec*, gpointer user_data)
{
    gtk_widget_queue_resize(GTK_WIDGET(user_data));
    gtk_widget_queue_allocate(GTK_WIDGET(user_data));
}

static void
window_list_popover_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(window_list_popover_parent_class)->map(widget);
    WindowListPopover* self = WINDOW_LIST_POPOVER(widget);
    if (self->glass_card) {
        cirrus_glass_card_animate_entrance(self->glass_card);
    }
}

static void
window_list_popover_dispose(GObject* object)
{
    gtk_widget_dispose_template(GTK_WIDGET(object), WINDOW_LIST_POPOVER_TYPE);
    G_OBJECT_CLASS(window_list_popover_parent_class)->dispose(object);
}

static void
window_list_popover_init(WindowListPopover* win)
{
    gtk_widget_init_template(GTK_WIDGET(win));

    // Wrap template content_box inside a Tahoe Liquid Glass CirrusGlassCard sheet chrome
    g_object_ref(win->content_box);
    gtk_box_remove(win->glass_host, GTK_WIDGET(win->content_box));
    GtkWidget* sheet = cirrus_sheet_chrome_new(
        _("Windows"), GTK_WIDGET(win->content_box), 320, ADW_DIALOG(win));
    gtk_widget_set_hexpand(sheet, TRUE);
    gtk_widget_set_vexpand(sheet, TRUE);
    gtk_box_append(win->glass_host, sheet);
    g_object_unref(win->content_box);
    win->glass_card = CIRRUS_GLASS_CARD(sheet);

    g_signal_connect(
        win->synced_devices_list_view, "realize", G_CALLBACK(synced_devices_list_view_realize), NULL);
}

static void
window_list_popover_class_init(WindowListPopoverClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = window_list_popover_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = window_list_popover_map;
    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/window_list_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, WindowListPopover, glass_host);
    gtk_widget_class_bind_template_child(widget_class, WindowListPopover, content_box);
    gtk_widget_class_bind_template_child(widget_class, WindowListPopover, synced_devices_list_view);
    gtk_widget_class_bind_template_callback(widget_class, on_view_stack_notify_visible_child);
}
