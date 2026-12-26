#include <gtk/gtk.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "search_popover.h"
#include "search_recommendations.h"

struct _SearchPopover
{
    GtkPopover parent;
    GtkBox* glass_host;
    SearchRecommendations* search_recommendations_box;
    CirrusGlassCard* glass_card;
};

G_DEFINE_TYPE(SearchPopover, search_popover, GTK_TYPE_POPOVER)

GtkPopover*
search_popover_new()
{
    return GTK_POPOVER(g_object_new(SEARCH_POPOVER_TYPE, NULL));
}

static void
on_search_recommendations_link_clicked(SearchRecommendations*, gpointer user_data)
{
    SearchPopover* sp = SEARCH_POPOVER(user_data);
    gtk_popover_popdown(GTK_POPOVER(sp));
}

static void
search_popover_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(search_popover_parent_class)->map(widget);
    SearchPopover* self = SEARCH_POPOVER(widget);
    if (self->glass_card) {
        cirrus_glass_card_animate_entrance(self->glass_card);
    }
}

static void
search_popover_dispose(GObject* object)
{
    SearchPopover* self = SEARCH_POPOVER(object);
    self->glass_card = nullptr;
    gtk_widget_dispose_template(GTK_WIDGET(self), SEARCH_POPOVER_TYPE);
    G_OBJECT_CLASS(search_popover_parent_class)->dispose(object);
}

static void
search_popover_init(SearchPopover* self)
{
    g_type_ensure(SEARCH_RECOMMENDATIONS_TYPE);

    gtk_widget_init_template(GTK_WIDGET(self));

    // Wrap search_recommendations_box inside a pure-GPU CirrusGlassCard (CK_CARD_POPOVER)
    g_object_ref(self->search_recommendations_box);
    gtk_box_remove(self->glass_host, GTK_WIDGET(self->search_recommendations_box));
    GtkWidget* glass_card = cirrus_glass_card_new(CK_CARD_POPOVER, 16.0f);
    gtk_widget_set_hexpand(glass_card, TRUE);
    gtk_widget_set_vexpand(glass_card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(glass_card), GTK_WIDGET(self->search_recommendations_box));
    gtk_box_append(self->glass_host, glass_card);
    g_object_unref(self->search_recommendations_box);
    self->glass_card = CIRRUS_GLASS_CARD(glass_card);

    search_recommendations_hide_overlay(self->search_recommendations_box);

    g_signal_connect(
        self->search_recommendations_box,
        "link-clicked",
        G_CALLBACK(on_search_recommendations_link_clicked),
        self
    );
}

static void
search_popover_class_init(SearchPopoverClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = search_popover_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = search_popover_map;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/search_popover.ui");
    gtk_widget_class_bind_template_child(widget_class, SearchPopover, glass_host);
    gtk_widget_class_bind_template_child(widget_class, SearchPopover, search_recommendations_box);
}
