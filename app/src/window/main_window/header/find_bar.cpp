#include "find_bar.h"

#include <format>

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

#include "cirruskit/cirrus_controls.h"
#include "util/action_util.h"
#include "util/ref_util.h"
#include "util/text_util.h"
#include "window/main_window/main_window.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"

struct _FindBar
{
    AdwBin parent_type;

    GtkSearchEntry* find_bar_entry;
    GtkLabel* find_bar_count_label;
    GtkBox* find_bar_controls_box;
    CirrusButton* find_bar_previous_button;
    CirrusButton* find_bar_next_button;
    CirrusButton* find_bar_done_button;

    guint find_total_matches;
    guint find_current_index;
    gboolean search_active;
    GWeakRef attached_window;
};

G_DEFINE_TYPE(FindBar, find_bar, ADW_TYPE_BIN)

static MainWindow*
find_bar_get_main_window(FindBar* self)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !MAIN_IS_WINDOW(root)) return nullptr;
    return MAIN_WINDOW(root);
}

static void
find_bar_register_on_window(FindBar* self, MainWindow* win)
{
    if (!win) return;
    g_object_set_data(G_OBJECT(win), "dew-find-bar", self);
    g_weak_ref_set(&self->attached_window, G_OBJECT(win));
}

static void
find_bar_set_nav_sensitive(FindBar* self, gboolean prev_sensitive, gboolean next_sensitive)
{
    if (self->find_bar_previous_button)
    {
        gtk_widget_set_sensitive(GTK_WIDGET(self->find_bar_previous_button), prev_sensitive);
    }
    if (self->find_bar_next_button)
    {
        gtk_widget_set_sensitive(GTK_WIDGET(self->find_bar_next_button), next_sensitive);
    }
}

static void
find_bar_update_ui_state(FindBar* self)
{
    const char* text = gtk_editable_get_text(GTK_EDITABLE(self->find_bar_entry));
    if (!text || text[0] == '\0')
    {
        gtk_label_set_text(self->find_bar_count_label, "");
        gtk_widget_set_visible(GTK_WIDGET(self->find_bar_count_label), FALSE);
        find_bar_set_nav_sensitive(self, FALSE, FALSE);
        return;
    }

    if (self->find_total_matches == 0)
    {
        gtk_label_set_text(self->find_bar_count_label, _("No Results"));
        gtk_widget_set_visible(GTK_WIDGET(self->find_bar_count_label), TRUE);
        find_bar_set_nav_sensitive(self, FALSE, FALSE);
        return;
    }

    guint current = (self->find_current_index >= 1 && self->find_current_index <= self->find_total_matches)
        ? self->find_current_index
        : 1;
    std::string count_text = std::format("{} of {}", current, self->find_total_matches);
    gtk_label_set_text(self->find_bar_count_label, count_text.c_str());
    gtk_widget_set_visible(GTK_WIDGET(self->find_bar_count_label), TRUE);

    if (self->find_total_matches <= 1)
    {
        find_bar_set_nav_sensitive(self, FALSE, FALSE);
        return;
    }

    MainWindow* win = find_bar_get_main_window(self);
    gboolean wrap_around = win
        ? orion::gtk::get_boolean_action_state(G_ACTION_MAP(win), "find-wrap-around")
        : TRUE;
    gboolean can_prev = wrap_around || (current > 1);
    gboolean can_next = wrap_around || (current < self->find_total_matches);
    find_bar_set_nav_sensitive(self, can_prev, can_next);
}

static void
find_bar_close(FindBar* self)
{
    MainWindow* win = find_bar_get_main_window(self);
    if (!win) return;

    self->search_active = FALSE;
    main_window_hide_find_bar(win);

    OrionWebviewTabContent* content = main_window_get_current_tab_content(win);
    if (!content) return;
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (WebKitWebView* webview = orion_webview_tab_content_get_webview(content))
    {
        gtk_widget_grab_focus(GTK_WIDGET(webview));
        return;
    }
#endif
    gtk_widget_grab_focus(GTK_WIDGET(content));
}

static void
find_bar_search(FindBar* self)
{
    MainWindow* win = find_bar_get_main_window(self);
    if (!win) return;
    find_bar_register_on_window(self, win);

    OrionWebviewTabContent* content = main_window_get_current_tab_content(win);
    if (!content) return;

    const char* text = gtk_editable_get_text(GTK_EDITABLE(self->find_bar_entry));
    if (text && text[0] != '\0')
    {
        self->search_active = TRUE;
        self->find_total_matches = 0;
        self->find_current_index = 0;

        if (orion_webview_tab_content_is_on_custom_widget(content))
        {
            find_bar_update_ui_state(self);
            return;
        }

        find_bar_set_nav_sensitive(self, FALSE, FALSE);

        gboolean ignore_case = orion::gtk::get_boolean_action_state(G_ACTION_MAP(win), "find-ignore-case");
        gboolean wrap_around = orion::gtk::get_boolean_action_state(G_ACTION_MAP(win), "find-wrap-around");
        std::string match_mode = orion::gtk::get_string_action_state(G_ACTION_MAP(win), "find-match-mode");
        gboolean starts_with = (match_mode == "starts-with");

        orion::gtk::WeakRefWrapper self_weak(G_OBJECT(self));
        orion_webview_tab_content_set_find_result_callback(content, [self_weak](guint match_count, gboolean found) {
            auto self_strong = self_weak.lock();
            if (!self_strong) return;
            FindBar* bar = APP_FIND_BAR(self_strong.get());
            bar->find_total_matches = found ? match_count : 0;
            bar->find_current_index = (found && match_count > 0) ? 1 : 0;
            find_bar_update_ui_state(bar);
        });
        orion_webview_tab_content_find_search(content, text, ignore_case, wrap_around, starts_with);
    }
    else
    {
        self->search_active = FALSE;
        orion_webview_tab_content_set_find_result_callback(content, nullptr);
        orion_webview_tab_content_find_finish(content);
        self->find_total_matches = 0;
        self->find_current_index = 0;
        find_bar_update_ui_state(self);
    }
}

void
find_bar_next_match(FindBar* self)
{
    g_return_if_fail(APP_IS_FIND_BAR(self));
    MainWindow* win = find_bar_get_main_window(self);
    if (!win) return;
    OrionWebviewTabContent* content = main_window_get_current_tab_content(win);
    if (!content) return;

    if (self->find_total_matches == 0) return;

    gboolean wrap_around = orion::gtk::get_boolean_action_state(G_ACTION_MAP(win), "find-wrap-around");
    if (self->find_current_index >= self->find_total_matches)
    {
        if (wrap_around)
        {
            self->find_current_index = 1;
        }
        else
        {
            return;
        }
    }
    else
    {
        self->find_current_index++;
    }

    orion_webview_tab_content_find_next(content);
    find_bar_update_ui_state(self);
}

void
find_bar_previous_match(FindBar* self)
{
    g_return_if_fail(APP_IS_FIND_BAR(self));
    MainWindow* win = find_bar_get_main_window(self);
    if (!win) return;
    OrionWebviewTabContent* content = main_window_get_current_tab_content(win);
    if (!content) return;

    if (self->find_total_matches == 0) return;

    gboolean wrap_around = orion::gtk::get_boolean_action_state(G_ACTION_MAP(win), "find-wrap-around");
    if (self->find_current_index <= 1)
    {
        if (wrap_around)
        {
            self->find_current_index = self->find_total_matches;
        }
        else
        {
            return;
        }
    }
    else
    {
        self->find_current_index--;
    }

    orion_webview_tab_content_find_previous(content);
    find_bar_update_ui_state(self);
}

static void
on_find_bar_entry_search_changed(GtkSearchEntry*, gpointer user_data)
{
    find_bar_search(APP_FIND_BAR(user_data));
}

static void
on_find_bar_entry_activate(GtkSearchEntry*, gpointer user_data)
{
    find_bar_next_match(APP_FIND_BAR(user_data));
}

static gboolean
on_find_bar_entry_key_pressed(GtkEventControllerKey*, guint keyval, guint, GdkModifierType state, gpointer user_data)
{
    // GtkSearchEntry's "activate" signal handles plain Enter as Next Match,
    // so intercept Shift+Enter (including numpad Enter) here for Previous Match.
    if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && (state & GDK_SHIFT_MASK))
    {
        find_bar_previous_match(APP_FIND_BAR(user_data));
        return TRUE;
    }
    return FALSE;
}

static gboolean
on_find_bar_key_pressed(GtkEventControllerKey*, guint keyval, guint, GdkModifierType, gpointer user_data)
{
    if (keyval == GDK_KEY_Escape)
    {
        find_bar_close(APP_FIND_BAR(user_data));
        return TRUE;
    }
    return FALSE;
}

static void
on_find_bar_previous_button_clicked(CirrusButton*, gpointer user_data)
{
    find_bar_previous_match(APP_FIND_BAR(user_data));
}

static void
on_find_bar_next_button_clicked(CirrusButton*, gpointer user_data)
{
    find_bar_next_match(APP_FIND_BAR(user_data));
}

static void
on_find_bar_done_button_clicked(CirrusButton*, gpointer user_data)
{
    find_bar_close(APP_FIND_BAR(user_data));
}

static void
on_find_bar_entry_stop_search(GtkSearchEntry*, gpointer user_data)
{
    find_bar_close(APP_FIND_BAR(user_data));
}

void
find_bar_refresh_search(FindBar* self)
{
    g_return_if_fail(APP_IS_FIND_BAR(self));
    find_bar_search(self);
}

void
find_bar_set_text_and_search(FindBar* self, const std::string& text)
{
    g_return_if_fail(APP_IS_FIND_BAR(self));
    gtk_editable_set_text(GTK_EDITABLE(self->find_bar_entry), text.c_str());
    find_bar_search(self);
}

void
find_bar_focus_entry(FindBar* self)
{
    g_return_if_fail(APP_IS_FIND_BAR(self));
    if (MainWindow* win = find_bar_get_main_window(self))
    {
        find_bar_register_on_window(self, win);
    }

    const char* text = gtk_editable_get_text(GTK_EDITABLE(self->find_bar_entry));
    if (!self->search_active && text && text[0] != '\0')
    {
        find_bar_search(self);
    }

    gtk_widget_grab_focus(GTK_WIDGET(self->find_bar_entry));
    gtk_editable_select_region(GTK_EDITABLE(self->find_bar_entry), 0, -1);
}

static void
find_bar_unmap(GtkWidget* widget)
{
    FindBar* self = APP_FIND_BAR(widget);
    self->search_active = FALSE;
    self->find_total_matches = 0;
    self->find_current_index = 0;
    GTK_WIDGET_CLASS(find_bar_parent_class)->unmap(widget);
}

static void
find_bar_dispose(GObject* object)
{
    FindBar* self = APP_FIND_BAR(object);
    if (GObject* win = static_cast<GObject*>(g_weak_ref_get(&self->attached_window)))
    {
        if (g_object_get_data(win, "dew-find-bar") == self)
        {
            g_object_set_data(win, "dew-find-bar", nullptr);
        }
        g_object_unref(win);
    }
    g_weak_ref_clear(&self->attached_window);
    gtk_widget_dispose_template(GTK_WIDGET(object), APP_FIND_BAR_TYPE);
    G_OBJECT_CLASS(find_bar_parent_class)->dispose(object);
}

static void
find_bar_init(FindBar* self)
{
    g_weak_ref_init(&self->attached_window, nullptr);
    self->find_total_matches = 0;
    self->find_current_index = 0;
    self->search_active = FALSE;

    gtk_widget_init_template(GTK_WIDGET(self));

    // Crisp Tahoe GPU pill & circular controls for Prev / Next / Done
    GtkWidget* prev_btn = cirrus_button_new_icon("go-up-symbolic", CK_BUTTON_ICON_CIRCLE);
    gtk_widget_set_valign(prev_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focusable(prev_btn, FALSE);
    gtk_widget_set_sensitive(prev_btn, FALSE);
    gtk_widget_set_tooltip_text(prev_btn, _("Previous Match (Shift+Enter)"));
    g_signal_connect(prev_btn, "clicked", G_CALLBACK(on_find_bar_previous_button_clicked), self);
    gtk_box_append(self->find_bar_controls_box, prev_btn);
    self->find_bar_previous_button = CIRRUS_BUTTON(prev_btn);

    GtkWidget* next_btn = cirrus_button_new_icon("go-down-symbolic", CK_BUTTON_ICON_CIRCLE);
    gtk_widget_set_valign(next_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_focusable(next_btn, FALSE);
    gtk_widget_set_sensitive(next_btn, FALSE);
    gtk_widget_set_tooltip_text(next_btn, _("Next Match (Enter)"));
    g_signal_connect(next_btn, "clicked", G_CALLBACK(on_find_bar_next_button_clicked), self);
    gtk_box_append(self->find_bar_controls_box, next_btn);
    self->find_bar_next_button = CIRRUS_BUTTON(next_btn);

    GtkWidget* done_btn = cirrus_button_new(_("Done"), CK_BUTTON_GLASS);
    gtk_widget_set_valign(done_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(done_btn, 2);
    gtk_widget_set_tooltip_text(done_btn, _("Close Find Bar (Esc)"));
    g_signal_connect(done_btn, "clicked", G_CALLBACK(on_find_bar_done_button_clicked), self);
    gtk_box_append(self->find_bar_controls_box, done_btn);
    self->find_bar_done_button = CIRRUS_BUTTON(done_btn);

    // Ensure Escape closes the Find Bar from any focused child inside FindBar
    GtkEventController* key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(on_find_bar_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), key_ctrl);
}

static void
find_bar_class_init(FindBarClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = find_bar_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->unmap = find_bar_unmap;
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/main_window/header/find_bar.ui");

    gtk_widget_class_bind_template_callback(widget_class, on_find_bar_entry_search_changed);
    gtk_widget_class_bind_template_callback(widget_class, on_find_bar_entry_activate);
    gtk_widget_class_bind_template_callback(widget_class, on_find_bar_entry_key_pressed);
    gtk_widget_class_bind_template_callback(widget_class, on_find_bar_entry_stop_search);

    gtk_widget_class_bind_template_child(widget_class, FindBar, find_bar_entry);
    gtk_widget_class_bind_template_child(widget_class, FindBar, find_bar_count_label);
    gtk_widget_class_bind_template_child(widget_class, FindBar, find_bar_controls_box);
}
