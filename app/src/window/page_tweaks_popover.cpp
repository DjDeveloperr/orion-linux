#define ENABLE_VERBOSE_LOGS 0

#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include <core/settings.h>

#include <common/src/defer.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"

#include "page_tweaks_popover.h"

#include "util/action_util.h"
#include "util/css_util.h"
#include "util/settings_util.h"

#include "window/main_window/main_window.h"

namespace {
    struct CppWrapper {
        orion::ObserverId settings_observer;
    };

    constexpr guint THEME_AUTO = 0;
    constexpr guint THEME_LIGHT = 1;
    constexpr guint THEME_DARK = 2;
}

// TODO: rename this to PageTweaksDialog
struct _PageTweaksPopover
{
    AdwDialog parent;

    GtkLabel* font_size_badge;
    CirrusSegmented* theme_segmented;
    GtkDropDown* font_drop_down;
    CirrusSwitch* disable_sticky_switch;
    GtkLabel* erase_elements_label;

    bool explicit_light_mode;

    GtkExpressionWatch* font_size_watch;
    GtkExpressionWatch* dark_mode_enabled_watch;
    GtkExpressionWatch* font_family_watch;
    GtkExpressionWatch* disable_sticky_watch;

    GtkExpressionWatch* uri_watch;

    CppWrapper wrapper;
};

G_DEFINE_TYPE(PageTweaksPopover, page_tweaks_popover, ADW_TYPE_DIALOG)

static void on_font_drop_down_notify_selected(GtkDropDown* drop_down, GParamSpec* pspec, PageTweaksPopover* self);
static void on_disable_sticky_switch_toggled(CirrusSwitch* sw, PageTweaksPopover* self);
static void on_theme_segmented_changed(CirrusSegmented* seg, guint selected, PageTweaksPopover* self);
static void on_decrease_font_size_clicked(CirrusButton* button, PageTweaksPopover* self);
static void on_increase_font_size_clicked(CirrusButton* button, PageTweaksPopover* self);
static void on_erase_clicked(CirrusButton* button, PageTweaksPopover* self);
static void on_reset_clicked(CirrusButton* button, PageTweaksPopover* self);

static MainWindow*
get_host_main_window(PageTweaksPopover* self)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    return (root && MAIN_IS_WINDOW(root)) ? MAIN_WINDOW(root) : nullptr;
}

AdwDialog*
page_tweaks_popover_new()
{
    return ADW_DIALOG(g_object_new(PAGE_TWEAKS_POPOVER_TYPE, NULL));
}

static void
enable_page_tweaks_for_site(orion::ProfileId id, std::string domain)
{
    auto setting = WEBSITE_SETTING(enable_page_tweaks, domain);

    orion::DeleteSettingForWebsiteQuery query {
        .profile_id = id,
        .website = domain,
        .key_name = setting.key_name(),
    };
    global_core_api->delete_setting_for_website(query, [](orion::Error err){ VERIFY_LOG(err); });
}

static void
font_size_notify(gpointer data)
{
    PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(data);
    if (!self->font_size_badge || !self->font_size_watch) return;

    GValue val = G_VALUE_INIT;
    if (gtk_expression_watch_evaluate(self->font_size_watch, &val)) {
        const char* str = g_value_get_string(&val);
        gtk_label_set_text(self->font_size_badge, (str && *str) ? str : "100%");
    } else {
        gtk_label_set_text(self->font_size_badge, "100%");
    }
    g_value_unset(&val);
}

static void
dark_mode_enabled_notify(gpointer data)
{
    PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(data);
    if (!self->theme_segmented || !self->dark_mode_enabled_watch) return;

    GValue val = G_VALUE_INIT;
    if (gtk_expression_watch_evaluate(self->dark_mode_enabled_watch, &val)) {
        if (g_value_get_boolean(&val)) {
            self->explicit_light_mode = false;
            cirrus_segmented_set_selected(self->theme_segmented, THEME_DARK);
        } else {
            cirrus_segmented_set_selected(
                self->theme_segmented,
                self->explicit_light_mode ? THEME_LIGHT : THEME_AUTO);
        }
    }

    g_value_unset(&val);
}

static void
font_family_notify(gpointer data)
{
    PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(data);
    if (!self->font_drop_down || !self->font_family_watch) return;

    GValue val = G_VALUE_INIT;
    if (gtk_expression_watch_evaluate(self->font_family_watch, &val)) {
        GtkStringList* list = GTK_STRING_LIST(gtk_drop_down_get_model(self->font_drop_down));
        const char* value = g_value_get_string(&val);

        if (0 == g_strcmp0(value, gtk_string_list_get_string(list, gtk_drop_down_get_selected(self->font_drop_down)))) {
            // noop, constant selection
        } else if (!value || 0 == g_strcmp0(value, gtk_string_list_get_string(list, 0))) {
            g_signal_handlers_block_matched(
                self->font_drop_down,
                GSignalMatchType(G_SIGNAL_MATCH_DATA | G_SIGNAL_MATCH_FUNC),
                0, 0, nullptr, (gpointer)on_font_drop_down_notify_selected, self);

            gtk_drop_down_set_selected(self->font_drop_down, 0);

            g_signal_handlers_unblock_matched(
                self->font_drop_down,
                GSignalMatchType(G_SIGNAL_MATCH_DATA | G_SIGNAL_MATCH_FUNC),
                0, 0, nullptr, (gpointer)on_font_drop_down_notify_selected, self);
        } else {
            guint n_items = g_list_model_get_n_items(G_LIST_MODEL(list));
            if (n_items == 1) {
                orion::log_warning("font_family_notify(): font list includes no actual elements");
            } else {
                // binary search based on g_utf8_collate
                guint low = 1;
                guint high = n_items - 1;

                while (low <= high) {
                    guint mid = low + (high - low) / 2;
                    const char* mid_string = gtk_string_list_get_string(list, mid);
                    int cmp = g_utf8_collate(mid_string, value);

                    if (cmp == 0) {
                        g_signal_handlers_block_matched(
                            self->font_drop_down,
                            GSignalMatchType(G_SIGNAL_MATCH_DATA | G_SIGNAL_MATCH_FUNC),
                            0, 0, nullptr, (gpointer)on_font_drop_down_notify_selected, self);

                        gtk_drop_down_set_selected(self->font_drop_down, mid);

                        g_signal_handlers_unblock_matched(
                            self->font_drop_down,
                            GSignalMatchType(G_SIGNAL_MATCH_DATA | G_SIGNAL_MATCH_FUNC),
                            0, 0, nullptr, (gpointer)on_font_drop_down_notify_selected, self);
                        break;
                    } else if (cmp < 0) {
                        low = mid + 1;
                    } else {
                        if (mid == 0) break;
                        high = mid - 1;
                    }
                }
            }
        }
    }

    g_value_unset(&val);
}

static void
disable_sticky_enabled_notify(gpointer data)
{
    PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(data);
    if (!self->disable_sticky_switch || !self->disable_sticky_watch) return;

    GValue val = G_VALUE_INIT;
    if (gtk_expression_watch_evaluate(self->disable_sticky_watch, &val)) {
        gboolean enabled = g_value_get_boolean(&val);
        cirrus_switch_set_active(self->disable_sticky_switch, enabled);
    }

    g_value_unset(&val);
}

static gboolean
get_uri_is_in_filter(PageTweaksPopover*, const gchar* uri_c_str, const orion::DomainFilter* filter)
{
    if (!uri_c_str) return FALSE;
    if (!filter) return FALSE;

    orion::Uri uri = orion::Uri::parse_strict(uri_c_str);

    if (uri.known_scheme() != orion::Uri::Scheme::http &&
        uri.known_scheme() != orion::Uri::Scheme::https) {
        return FALSE;
    }

    return filter->is_match_or_subdomain(uri.authority());
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
static gchar*
get_font_family(
    PageTweaksPopover*,
    const gchar* uri_c_str,
    const orion::TypeToWebKitUserStyleSheetMap<std::string>* font_family_map)
{
    if (!uri_c_str) return nullptr;
    if (!font_family_map) return nullptr;

    orion::Uri uri = orion::Uri::parse_strict(uri_c_str);

    if (uri.known_scheme() != orion::Uri::Scheme::http &&
        uri.known_scheme() != orion::Uri::Scheme::https) {
        return nullptr;
    }

    for (auto& pair : *font_family_map) {
        const auto& filter_for_font_family = pair.second.first;
        if (filter_for_font_family.is_match_or_subdomain(uri.authority())) {
            return g_strdup(pair.first.c_str());
        }
    }

    return nullptr;
}

static gchar*
get_font_size_percentage_string(
    PageTweaksPopover*,
    const gchar* uri_c_str,
    const orion::TypeToWebKitUserStyleSheetMap<orion::settings::PageZoom>* font_size_map)
{
    if (!uri_c_str || !font_size_map) return g_strdup("100%");

    orion::Uri uri = orion::Uri::parse_strict(uri_c_str);

    if (uri.known_scheme() != orion::Uri::Scheme::http &&
        uri.known_scheme() != orion::Uri::Scheme::https) {
        return g_strdup("100%");
    }

    orion::settings::PageZoom zoom = orion::settings::PageZoom::not_set;
    for (auto& map_pair : *font_size_map) {
        const auto& filter_for_font_size = map_pair.second.first;
        if (filter_for_font_size.is_match_or_subdomain(uri.authority())) {
            zoom = map_pair.first;
            break;
        }
    }

#define CASE(percentage) \
    case orion::settings::PageZoom::zoom_##percentage: \
        return g_strdup(#percentage "%")
    switch (zoom) {
        case orion::settings::PageZoom::not_set:
        case orion::settings::PageZoom::zoom_100:
            return g_strdup("100%");
        CASE(50);
        CASE(75);
        CASE(80);
        CASE(85);
        CASE(90);
        CASE(95);
        CASE(115);
        CASE(125);
        CASE(150);
        CASE(175);
        CASE(200);
        CASE(250);
        CASE(300);
    }
#undef CASE

    return g_strdup("100%");
}
#else
static gchar*
get_font_family(PageTweaksPopover*, const gchar*, const void*)
{
    return nullptr;
}

static gchar*
get_font_size_percentage_string(PageTweaksPopover*, const gchar*, const gpointer)
{
    return g_strdup("100%");
}
#endif

static void
on_font_list_item_setup(GtkSignalListItemFactory*, GtkListItem* item, gpointer)
{
    GtkWidget* label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_list_item_set_child(item, label);
}

static void
on_font_list_item_bind(GtkSignalListItemFactory*, GtkListItem* item, gpointer)
{
    GtkWidget* child = gtk_list_item_get_child(item);
    if (!GTK_IS_LABEL(child)) return;

    auto* str_obj = GTK_STRING_OBJECT(gtk_list_item_get_item(item));
    const char* name = str_obj ? gtk_string_object_get_string(str_obj) : nullptr;

    gchar* text = get_font_label_for_string_list_item(item, name);
    gtk_label_set_text(GTK_LABEL(child), text ? text : "");
    g_free(text);

    PangoAttrList* attrs = get_font_attributes_for_string_list_item(item, name);
    gtk_label_set_attributes(GTK_LABEL(child), attrs);
    if (attrs) {
        pango_attr_list_unref(attrs);
    }
}

static void
on_font_list_item_unbind(GtkSignalListItemFactory*, GtkListItem* item, gpointer)
{
    GtkWidget* child = gtk_list_item_get_child(item);
    if (GTK_IS_LABEL(child)) {
        gtk_label_set_attributes(GTK_LABEL(child), nullptr);
    }
}

static GtkDropDown*
create_font_drop_down(PageTweaksPopover* win)
{
    GtkWidget* dd = gtk_drop_down_new(nullptr, nullptr);
    GtkDropDown* drop_down = GTK_DROP_DOWN(dd);
    gtk_drop_down_set_enable_search(drop_down, TRUE);
    gtk_widget_set_size_request(dd, 176, -1);

    // Expression must be set before factories so search works without overriding item rendering.
    GtkExpression* str_prop = gtk_property_expression_new(GTK_TYPE_STRING_OBJECT, nullptr, "string");
    GtkExpression* expr_params[1] = {str_prop};
    GtkExpression* label_expr = gtk_cclosure_expression_new(
        G_TYPE_STRING,
        nullptr,
        1,
        expr_params,
        G_CALLBACK(get_font_label_for_string_list_item),
        nullptr,
        nullptr);
    gtk_drop_down_set_expression(drop_down, label_expr);
    gtk_expression_unref(label_expr);

    GtkListItemFactory* factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup", G_CALLBACK(on_font_list_item_setup), nullptr);
    g_signal_connect(factory, "bind", G_CALLBACK(on_font_list_item_bind), nullptr);
    g_signal_connect(factory, "unbind", G_CALLBACK(on_font_list_item_unbind), nullptr);
    gtk_drop_down_set_list_factory(drop_down, factory);
    gtk_drop_down_set_factory(drop_down, factory);
    g_object_unref(factory);

    gtk_drop_down_set_model(drop_down, G_LIST_MODEL(orion_app_get_default_fonts_string_list()));
    g_signal_connect(drop_down, "notify::selected", G_CALLBACK(on_font_drop_down_notify_selected), win);
    return drop_down;
}

static void
page_tweaks_popover_init(PageTweaksPopover* win)
{
    std::construct_at(&win->wrapper);
    win->explicit_light_mode = false;

    gtk_widget_init_template(GTK_WIDGET(win));

    // Build pure CirrusKit layout inside the Tahoe sheet chrome
    GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_margin_top(body, 14);
    gtk_widget_set_margin_bottom(body, 18);
    gtk_widget_set_margin_start(body, 18);
    gtk_widget_set_margin_end(body, 18);

    // 1. Appearance section card
    GtkBox* appearance_rows = nullptr;
    GtkWidget* appearance_section = cirrus_section_card_new(_("Appearance"), &appearance_rows);

    // Zoom row: −  [100%]  +
    GtkWidget* zoom_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_valign(zoom_box, GTK_ALIGN_CENTER);

    GtkWidget* dec_btn = cirrus_button_new("\xE2\x88\x92", CK_BUTTON_SECONDARY);
    gtk_widget_set_tooltip_text(dec_btn, _("Decrease text size"));
    g_signal_connect(dec_btn, "clicked", G_CALLBACK(on_decrease_font_size_clicked), win);
    gtk_box_append(GTK_BOX(zoom_box), dec_btn);

    GtkWidget* zoom_badge = gtk_label_new("100%");
    gtk_label_set_width_chars(GTK_LABEL(zoom_badge), 5);
    gtk_label_set_xalign(GTK_LABEL(zoom_badge), 0.5f);
    gtk_widget_set_valign(zoom_badge, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(zoom_badge, "cirrus-mono-badge");
    win->font_size_badge = GTK_LABEL(zoom_badge);
    gtk_box_append(GTK_BOX(zoom_box), zoom_badge);

    GtkWidget* inc_btn = cirrus_button_new("+", CK_BUTTON_SECONDARY);
    gtk_widget_set_tooltip_text(inc_btn, _("Increase text size"));
    g_signal_connect(inc_btn, "clicked", G_CALLBACK(on_increase_font_size_clicked), win);
    gtk_box_append(GTK_BOX(zoom_box), inc_btn);

    cirrus_section_card_append_row(
        appearance_rows,
        cirrus_setting_row_new(_("Text Zoom"), _("Scale page text for this site"), zoom_box));

    // Theme override row: Auto / Light / Dark segmented control
    GtkWidget* theme_seg = cirrus_segmented_new();
    cirrus_segmented_append(CIRRUS_SEGMENTED(theme_seg), _("Auto"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(theme_seg), _("Light"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(theme_seg), _("Dark"));
    cirrus_segmented_set_selected_immediate(CIRRUS_SEGMENTED(theme_seg), THEME_AUTO);
    g_signal_connect(theme_seg, "selected-changed", G_CALLBACK(on_theme_segmented_changed), win);
    win->theme_segmented = CIRRUS_SEGMENTED(theme_seg);

    cirrus_section_card_append_row(
        appearance_rows,
        cirrus_setting_row_new(_("Theme"), nullptr, theme_seg));

    // Font family row
    win->font_drop_down = create_font_drop_down(win);
    cirrus_section_card_append_row(
        appearance_rows,
        cirrus_setting_row_new(_("Font"), nullptr, GTK_WIDGET(win->font_drop_down)));

    // Disable sticky headers row
    GtkWidget* sticky_sw = cirrus_switch_new(FALSE);
    win->disable_sticky_switch = CIRRUS_SWITCH(sticky_sw);
    g_signal_connect(sticky_sw, "toggled", G_CALLBACK(on_disable_sticky_switch_toggled), win);
    cirrus_section_card_append_row(
        appearance_rows,
        cirrus_setting_row_new(
            _("Disable Sticky Headers"),
            _("Unpin fixed headers while scrolling"),
            sticky_sw));

    gtk_box_append(GTK_BOX(body), appearance_section);

    // 2. Element Eraser section card
    GtkBox* eraser_rows = nullptr;
    GtkWidget* eraser_section = cirrus_section_card_new(_("Element Eraser"), &eraser_rows);

    GtkWidget* status_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_start(status_row, 14);
    gtk_widget_set_margin_end(status_row, 14);
    gtk_widget_set_margin_top(status_row, 10);
    gtk_widget_set_margin_bottom(status_row, 10);

    GtkWidget* shield_icon = gtk_image_new_from_icon_name("shield-half-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(shield_icon), 18);
    gtk_widget_set_valign(shield_icon, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(status_row), shield_icon);

    GtkWidget* eraser_text_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(eraser_text_box, TRUE);
    gtk_widget_set_valign(eraser_text_box, GTK_ALIGN_CENTER);

    GtkWidget* erase_label = gtk_label_new(_("Erase elements"));
    gtk_label_set_xalign(GTK_LABEL(erase_label), 0.0f);
    gtk_widget_add_css_class(erase_label, "cirrus-row-title");
    win->erase_elements_label = GTK_LABEL(erase_label);
    gtk_box_append(GTK_BOX(eraser_text_box), erase_label);

    GtkWidget* erase_sub = gtk_label_new(_("Hide distracting banners or popups on this site"));
    gtk_label_set_xalign(GTK_LABEL(erase_sub), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(erase_sub), TRUE);
    gtk_widget_add_css_class(erase_sub, "cirrus-row-subtitle");
    gtk_box_append(GTK_BOX(eraser_text_box), erase_sub);

    gtk_box_append(GTK_BOX(status_row), eraser_text_box);
    cirrus_section_card_append_row(eraser_rows, status_row);

    GtkWidget* action_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_box_set_homogeneous(GTK_BOX(action_row), TRUE);
    gtk_widget_set_margin_start(action_row, 14);
    gtk_widget_set_margin_end(action_row, 14);
    gtk_widget_set_margin_top(action_row, 10);
    gtk_widget_set_margin_bottom(action_row, 12);

    GtkWidget* erase_btn = cirrus_button_new(_("Erase Element"), CK_BUTTON_GLASS);
    cirrus_button_set_icon_name(CIRRUS_BUTTON(erase_btn), "plus-large-symbolic");
    gtk_widget_set_hexpand(erase_btn, TRUE);
    g_signal_connect(erase_btn, "clicked", G_CALLBACK(on_erase_clicked), win);
    gtk_box_append(GTK_BOX(action_row), erase_btn);

    GtkWidget* reset_btn = cirrus_button_new(_("Reset"), CK_BUTTON_SECONDARY);
    gtk_widget_set_hexpand(reset_btn, TRUE);
    g_signal_connect(reset_btn, "clicked", G_CALLBACK(on_reset_clicked), win);
    gtk_box_append(GTK_BOX(action_row), reset_btn);

    cirrus_section_card_append_row(eraser_rows, action_row);
    gtk_box_append(GTK_BOX(body), eraser_section);

    GtkWidget* sheet = cirrus_sheet_chrome_new(_("Page Tweaks"), body, 400, ADW_DIALOG(win));
    adw_dialog_set_child(ADW_DIALOG(win), sheet);

    // Reactive property watches bound to root MainWindow -> tab-view -> uri & profile-data-holder
    GtkExpression* root_expression = gtk_property_expression_new(GTK_TYPE_WIDGET, nullptr, "root");

    GtkExpression* tab_view_expression = gtk_property_expression_new(
        MAIN_WINDOW_TYPE, gtk_expression_ref(root_expression), "tab-view");
    GtkExpression* uri_expression = gtk_property_expression_new(
        orion_webview_tab_view_get_type(), tab_view_expression, "uri");

    GtkExpression* profile_data_holder_expression = gtk_property_expression_new(
        MAIN_WINDOW_TYPE, root_expression, "profile-data-holder");
    GtkExpression* font_size_map_expression = gtk_property_expression_new(
        APP_TYPE_PROFILE_DATA_HOLDER, gtk_expression_ref(profile_data_holder_expression),
        "page-tweaks-font-size-map");
    GtkExpression* dark_mode_list_expression = gtk_property_expression_new(
        APP_TYPE_PROFILE_DATA_HOLDER, gtk_expression_ref(profile_data_holder_expression),
        "page-tweaks-dark-mode-filter");
    GtkExpression* font_family_map_expression = gtk_property_expression_new(
        APP_TYPE_PROFILE_DATA_HOLDER, gtk_expression_ref(profile_data_holder_expression),
        "page-tweaks-font-family-map");
    GtkExpression* disable_sticky_list_expression = gtk_property_expression_new(
        APP_TYPE_PROFILE_DATA_HOLDER, profile_data_holder_expression,
        "page-tweaks-disable-sticky-filter");

    constexpr int n_params = 2;

    GtkExpression* font_size_params[n_params] = {gtk_expression_ref(uri_expression), font_size_map_expression};
    GtkExpression* font_size_expression = gtk_cclosure_expression_new(
        G_TYPE_STRING, nullptr, n_params, font_size_params,
        G_CALLBACK(get_font_size_percentage_string), nullptr, nullptr);
    win->font_size_watch = gtk_expression_watch(font_size_expression, win, font_size_notify, win, nullptr);
    gtk_expression_unref(font_size_expression);

    GtkExpression* dark_mode_params[n_params] = {gtk_expression_ref(uri_expression), dark_mode_list_expression};
    GtkExpression* dark_mode_enabled_expression = gtk_cclosure_expression_new(
        G_TYPE_BOOLEAN, nullptr, n_params, dark_mode_params,
        G_CALLBACK(get_uri_is_in_filter), nullptr, nullptr);
    win->dark_mode_enabled_watch = gtk_expression_watch(
        dark_mode_enabled_expression, win, dark_mode_enabled_notify, win, nullptr);
    gtk_expression_unref(dark_mode_enabled_expression);

    GtkExpression* font_family_params[n_params] = {gtk_expression_ref(uri_expression), font_family_map_expression};
    GtkExpression* font_family_expression = gtk_cclosure_expression_new(
        G_TYPE_STRING, nullptr, n_params, font_family_params,
        G_CALLBACK(get_font_family), nullptr, nullptr);
    win->font_family_watch = gtk_expression_watch(font_family_expression, win, font_family_notify, win, nullptr);
    gtk_expression_unref(font_family_expression);

    GtkExpression* disable_sticky_params[n_params] = {uri_expression, disable_sticky_list_expression};
    GtkExpression* disable_sticky_expression = gtk_cclosure_expression_new(
        G_TYPE_BOOLEAN, nullptr, n_params, disable_sticky_params,
        G_CALLBACK(get_uri_is_in_filter), nullptr, nullptr);
    win->disable_sticky_watch = gtk_expression_watch(
        disable_sticky_expression, win, disable_sticky_enabled_notify, win, nullptr);
    gtk_expression_unref(disable_sticky_expression);
}

static void
on_erase_clicked(CirrusButton*, PageTweaksPopover* self)
{
    MainWindow* win = get_host_main_window(self);
    if (!win) return;

    EraseElementsBar* bar = main_window_get_erase_elements_bar(win);
    erase_elements_bar_start(bar);

    adw_dialog_close(ADW_DIALOG(self));

    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    if (!view) return;

    orion::Uri uri = orion_webview_tab_view_get_uri(view);
    enable_page_tweaks_for_site(main_window_get_current_profile_id(win), uri.authority());
}

static void
on_reset_clicked(CirrusButton*, PageTweaksPopover* self)
{
    MainWindow* win = get_host_main_window(self);
    if (!win) return;

    EraseElementsBar* bar = main_window_get_erase_elements_bar(win);
    if (erase_elements_bar_get_is_running(bar)) {
        erase_elements_bar_reset_selectors(bar);
    } else {
        OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
        if (!view) return;

        orion::Uri uri = orion_webview_tab_view_get_uri(view);

        orion::DeleteSettingForWebsiteQuery query{};
        query.profile_id = main_window_get_current_profile_id(win);
        query.key_name = orion::settings::website::specific::page_tweaks_element_blocker_list.key_name();
        query.website = uri.authority();
        global_core_api->delete_setting_for_website(query, [](orion::Error err){
            VERIFY_LOG(err);
        });
    }
}

static void
apply_theme_override(PageTweaksPopover* self, bool force_dark)
{
    MainWindow* win = get_host_main_window(self);
    if (!win) return;

    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    if (!view) return;

    orion::Uri uri = orion_webview_tab_view_get_uri(view);

    if (force_dark) {
        orion::CreateSetSettingQueryForWebsiteBoolArg args{};
        args.profile_id = main_window_get_current_profile_id(win);
        args.key_name = orion::settings::website::specific::page_tweaks_force_dark_mode.key_name();
        args.website = uri.authority();
        args.value = true;
        args.default_value = orion::settings::website::specific::page_tweaks_force_dark_mode.default_value();
        orion::SetSettingQuery query = global_core_api->create_set_setting_query_for_website_bool(args);
        global_core_api->set_setting_raw(query, [](orion::SetSettingReply<std::string> reply){
            VERIFY_LOG(reply.err);
        });
    } else {
        orion::DeleteSettingForWebsiteQuery query{};
        query.profile_id = main_window_get_current_profile_id(win);
        query.key_name = orion::settings::website::specific::page_tweaks_force_dark_mode.key_name();
        query.website = uri.authority();
        global_core_api->delete_setting_for_website(query, [](orion::Error err){
            VERIFY_LOG(err);
        });
    }
    enable_page_tweaks_for_site(main_window_get_current_profile_id(win), uri.authority());
}

static void
on_theme_segmented_changed(CirrusSegmented*, guint selected, PageTweaksPopover* self)
{
    if (selected == THEME_DARK) {
        self->explicit_light_mode = false;
        apply_theme_override(self, true);
    } else {
        self->explicit_light_mode = (selected == THEME_LIGHT);
        apply_theme_override(self, false);
    }
}

static void
increment_font_size(MainWindow* win, int64_t by)
{
    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    if (!view) return;

    orion::Uri uri = orion_webview_tab_view_get_uri(view);

    auto setting = WEBSITE_SETTING(page_tweaks_font_size, uri.authority());
    orion::IncrementAndClampSettingQuery query{
        .profile_id = main_window_get_current_profile_id(win),
        .key = setting.key(),
        .realm = setting.realm(),
        .key_name = setting.key_name(),
        .by = by,
        .lower = 1,
        .upper = int64_t(enchantum::max<orion::settings::PageZoom>),
        .unset_value = int64_t(orion::settings::PageZoom::not_set),
        .starting_value = int64_t(orion::settings::PageZoom::zoom_100),
        .delete_if_eq_starting = true,
        .default_value = int64_t(setting.default_value())
    };
    global_core_api->increment_and_clamp_setting(query, [authority = uri.authority()](orion::SetSettingReply<int64_t> reply){
        VERIFY_LOG(reply.err);
        orion::log_verbose(
            "new page tweaks font size value for website %s: %s",
            authority.c_str(),
            enchantum::to_string(orion::settings::PageZoom(reply.new_value)).data());
    });

    enable_page_tweaks_for_site(main_window_get_current_profile_id(win), uri.authority());
}

static void
on_decrease_font_size_clicked(CirrusButton*, PageTweaksPopover* self)
{
    MainWindow* win = get_host_main_window(self);
    if (!win) return;

    increment_font_size(win, -1);
}

static void
on_increase_font_size_clicked(CirrusButton*, PageTweaksPopover* self)
{
    MainWindow* win = get_host_main_window(self);
    if (!win) return;

    increment_font_size(win, 1);
}

static void
on_font_drop_down_notify_selected(GtkDropDown* drop_down, GParamSpec*, PageTweaksPopover* self)
{
    GtkStringObject* string_object = GTK_STRING_OBJECT(gtk_drop_down_get_selected_item(drop_down));
    if (!string_object) return;
    const gchar* string = gtk_string_object_get_string(string_object);

    MainWindow* win = get_host_main_window(self);
    if (!win) return;

    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    if (!view) return;

    orion::Uri uri = orion_webview_tab_view_get_uri(view);

    if (0 == g_strcmp0(string, DEFAULT_FONT_FAMILY_NAME)) {
        orion::DeleteSettingForWebsiteQuery query {
            .profile_id = main_window_get_current_profile_id(win),
            .website = uri.authority(),
            .key_name = orion::settings::website::specific::page_tweaks_font_family.key_name()
        };
        global_core_api->delete_setting_for_website(query, [](orion::Error err){
            VERIFY_LOG(err);
        });
    } else {
        auto setting = WEBSITE_SETTING(page_tweaks_font_family, uri.authority());
        orion::SetSettingQuery query {
            .profile_id = main_window_get_current_profile_id(win),
            .key = setting.key(),
            .realm = setting.realm(),
            .key_name = setting.key_name(),
            .type = "text",
            .value = gtk_string_object_get_string(string_object),
            .default_value = setting.default_value()
        };
        global_core_api->set_setting_raw(query, [](orion::SetSettingReply<std::string> reply){
            VERIFY_LOG(reply.err);
        });
    }
    enable_page_tweaks_for_site(main_window_get_current_profile_id(win), uri.authority());
}

static void
on_disable_sticky_switch_toggled(CirrusSwitch* sw, PageTweaksPopover* self)
{
    MainWindow* win = get_host_main_window(self);
    if (!win) return;

    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    if (!view) return;

    orion::Uri uri = orion_webview_tab_view_get_uri(view);
    gboolean active = cirrus_switch_get_active(sw);

    if (active) {
        auto setting = WEBSITE_SETTING(page_tweaks_disable_sticky, uri.authority());
        orion::SetSettingQuery query {
            .profile_id = main_window_get_current_profile_id(win),
            .key = setting.key(),
            .realm = setting.realm(),
            .key_name = setting.key_name(),
            .type = "boolean",
            .value = orion::settings::marshal_value(bool(active)),
            .default_value = orion::settings::marshal_value(setting.default_value())
        };
        global_core_api->set_setting_raw(query, [](orion::SetSettingReply<std::string> reply){
            VERIFY_LOG(reply.err);
        });
    } else {
        orion::DeleteSettingForWebsiteQuery query{
            .profile_id = main_window_get_current_profile_id(win),
            .website = uri.authority(),
            .key_name = orion::settings::website::specific::page_tweaks_disable_sticky.key_name()
        };
        global_core_api->delete_setting_for_website(query, [](orion::Error err){
            VERIFY_LOG(err);
        });
    }
    enable_page_tweaks_for_site(main_window_get_current_profile_id(win), uri.authority());
}

static void
notify_uri(gpointer data)
{
    PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(data);

    MainWindow* win = get_host_main_window(self);
    if (!win) return;

    OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
    if (!view) return;

    orion::Uri uri = orion_webview_tab_view_get_uri(view);

    orion::gtk::WeakRefWrapper self_weak(self);

    orion::GetSettingForWebsiteOrDefaultQuery query {
        .profile_id = main_window_get_current_profile_id(win),
        .website = uri.authority(),
        .key_name = orion::settings::website::specific::page_tweaks_element_blocker_list.key_name()
    };
    global_core_api->get_setting_for_website_or_default(query, [self_weak](orion::GetSettingForWebsiteOrDefaultReply reply){
        VERIFY_LOG(reply.err);

        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(self_strong.get());

        unsigned long count = orion::count_css_selectors(reply.value);
        if (count > 0) {
            char* n_erase_elements_label = g_strdup_printf(
                ngettext("%lu element erased", "%lu elements erased", count),
                count
            );
            defer([n_erase_elements_label]{ g_free(n_erase_elements_label); });

            gtk_label_set_text(self->erase_elements_label, n_erase_elements_label);
        } else {
            gtk_label_set_text(self->erase_elements_label, _("Erase elements"));
        }
    });
}

static void
page_tweaks_popover_map(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(page_tweaks_popover_parent_class)->map(widget);

    PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(widget);

    GtkExpression* root_expression = gtk_property_expression_new(GTK_TYPE_WIDGET, nullptr, "root");
    GtkExpression* tab_view_expression = gtk_property_expression_new(MAIN_WINDOW_TYPE, root_expression, "tab-view");
    GtkExpression* uri_expression = gtk_property_expression_new(ORION_WEBVIEW_TAB_VIEW_TYPE, tab_view_expression, "uri");
    self->uri_watch = gtk_expression_watch(uri_expression, self, notify_uri, self, nullptr);
    gtk_expression_unref(uri_expression);

    notify_uri(self);
    font_size_notify(self);
    dark_mode_enabled_notify(self);
    font_family_notify(self);
    disable_sticky_enabled_notify(self);

    orion::gtk::WeakRefWrapper self_weak(self);
    self->wrapper.settings_observer = global_core_api->settings_change().add_observer([self_weak](const orion::SettingsChange& change){
        auto self_strong = self_weak.lock();
        if (!self_strong) return;
        PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(self_strong.get());

        MainWindow* win = get_host_main_window(self);
        if (!win) return;

        OrionWebviewTabView* view = main_window_get_webview_tab_view(win);
        if (!view) return;

        orion::Uri uri = orion_webview_tab_view_get_uri(view);
        std::string current_site = uri.authority();

        for (const auto& updated : change.updated) {
            std::string website;
            if (!orion::parse_website_specific_setting_key(updated.key, &website, nullptr)) continue;

            if (website == current_site &&
                updated.key_name == orion::settings::website::specific::page_tweaks_element_blocker_list.key_name()) {
                unsigned long count = orion::count_css_selectors(updated.new_value);
                if (count > 0) {
                    char* n_erase_elements_label = g_strdup_printf(
                        ngettext("%lu element erased", "%lu elements erased", count),
                        count
                    );
                    defer([n_erase_elements_label]{ g_free(n_erase_elements_label); });

                    gtk_label_set_text(self->erase_elements_label, n_erase_elements_label);
                } else {
                    gtk_label_set_text(self->erase_elements_label, _("Erase elements"));
                }
            }
        }
    });
}

static void
page_tweaks_popover_unmap(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(page_tweaks_popover_parent_class)->unmap(widget);

    PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(widget);
    g_clear_pointer(&self->uri_watch, gtk_expression_watch_unwatch);
    global_core_api->settings_change().clear_observer(&self->wrapper.settings_observer);
}

static void
page_tweaks_popover_dispose(GObject* object)
{
    PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(object);

    g_clear_pointer(&self->font_size_watch, gtk_expression_watch_unwatch);
    g_clear_pointer(&self->dark_mode_enabled_watch, gtk_expression_watch_unwatch);
    g_clear_pointer(&self->font_family_watch, gtk_expression_watch_unwatch);
    g_clear_pointer(&self->disable_sticky_watch, gtk_expression_watch_unwatch);
    g_clear_pointer(&self->uri_watch, gtk_expression_watch_unwatch);

    gtk_widget_dispose_template(GTK_WIDGET(self), PAGE_TWEAKS_POPOVER_TYPE);
    G_OBJECT_CLASS(page_tweaks_popover_parent_class)->dispose(object);
}

static void
page_tweaks_popover_finalize(GObject* object)
{
    PageTweaksPopover* self = PAGE_TWEAKS_POPOVER(object);

    std::destroy_at(&self->wrapper);

    G_OBJECT_CLASS(page_tweaks_popover_parent_class)->finalize(object);
}

static void
page_tweaks_popover_class_init(PageTweaksPopoverClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = page_tweaks_popover_dispose;
    object_class->finalize = page_tweaks_popover_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = page_tweaks_popover_map;
    widget_class->unmap = page_tweaks_popover_unmap;
    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/page_tweaks_popover.ui");
}
