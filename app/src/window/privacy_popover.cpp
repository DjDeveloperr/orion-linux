#define ENABLE_VERBOSE_LOGS 0

#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include "app.h"
#include "cirruskit/cirrus_controls.h"
#include "privacy_popover.h"
#include "util/ref_util.h"
#include "util/text_util.h"
#include "util/uri_util.h"
#include "window/main_window/main_window.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

struct _PrivacyPopover
{
    GtkPopover parent;

    GtkBox* glass_host;
    GtkBox* root_box;
    GtkImage* website_icon;
    GtkLabel* website_label;
    GtkLabel* tracker_count_badge;
    GtkBox* segmented_slot;
    GtkBox* content_box;
    CirrusGlassCard* glass_card;
    CirrusSegmented* content_segmented;

    std::vector<std::string> tracker_domains;
    std::string tracker_status_message;
    guint64 tracker_summary_generation;
    bool tracker_summary_loading;
    GBinding* website_icon_binding;
    GWeakRef current_tab_content;
    gulong resources_changed_handler;
    gulong loading_changed_handler;
    guint tracker_refresh_timeout_id;
};

G_DEFINE_TYPE(PrivacyPopover, privacy_popover, GTK_TYPE_POPOVER)

static constexpr guint TRACKER_REFRESH_DELAY_MS = 250;
static constexpr guint TAB_TRACKERS = 0;
static constexpr guint TAB_REQUESTS = 1;

static void
cancel_scheduled_tracker_refresh(PrivacyPopover* self)
{
    if (!self->tracker_refresh_timeout_id)
        return;

    g_source_remove(self->tracker_refresh_timeout_id);
    self->tracker_refresh_timeout_id = 0;
}

static gboolean
refresh_tracker_report_cb(gpointer user_data)
{
    orion::log_verbose("refresh_tracker_report_cb");
    PrivacyPopover* self = PRIVACY_POPOVER(user_data);
    self->tracker_refresh_timeout_id = 0;

    if (!gtk_widget_get_visible(GTK_WIDGET(self)))
        return G_SOURCE_REMOVE;

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (root && MAIN_IS_WINDOW(root))
        privacy_popover_refresh(self, MAIN_WINDOW(root));

    return G_SOURCE_REMOVE;
}

static void
schedule_tracker_refresh(PrivacyPopover* self)
{
    if (self->tracker_refresh_timeout_id
        || !gtk_widget_get_visible(GTK_WIDGET(self)))
        return;

    self->tracker_refresh_timeout_id = g_timeout_add(
        TRACKER_REFRESH_DELAY_MS, refresh_tracker_report_cb, self);
}

static void
on_current_tab_resources_changed(OrionWebviewTabContent*, PrivacyPopover* self)
{
    schedule_tracker_refresh(self);
}

static void
on_current_tab_loading_changed(
    OrionWebviewTabContent* content, GParamSpec*, PrivacyPopover* self)
{
    if (!orion_webview_tab_content_get_is_loading(content))
        schedule_tracker_refresh(self);
}

static void
set_current_tab_content(PrivacyPopover* self, OrionWebviewTabContent* content)
{
    auto* previous = static_cast<OrionWebviewTabContent*>(
        g_weak_ref_get(&self->current_tab_content));
    if (previous == content) {
        if (previous)
            g_object_unref(previous);
        return;
    }

    if (previous) {
        if (self->resources_changed_handler)
            g_signal_handler_disconnect(previous, self->resources_changed_handler);
        if (self->loading_changed_handler)
            g_signal_handler_disconnect(previous, self->loading_changed_handler);
        g_object_unref(previous);
    }

    self->resources_changed_handler = 0;
    self->loading_changed_handler = 0;
    g_weak_ref_set(&self->current_tab_content, content);

    if (!content)
        return;

    self->resources_changed_handler = g_signal_connect(
        content,
        "current-page-resources-changed",
        G_CALLBACK(on_current_tab_resources_changed),
        self);
    self->loading_changed_handler = g_signal_connect(
        content,
        "notify::is-loading",
        G_CALLBACK(on_current_tab_loading_changed),
        self);
}

static void
unbind_website_icon(PrivacyPopover* self)
{
    if (!self->website_icon_binding)
        return;

    g_binding_unbind(self->website_icon_binding);
    g_clear_object(&self->website_icon_binding);
}

static gboolean
transform_tab_icon(
    GBinding*, const GValue* source_value, GValue* target_value, gpointer)
{
    GIcon* icon = G_ICON(g_value_get_object(source_value));
    if (icon) {
        g_value_set_object(target_value, icon);
    } else {
        g_value_take_object(target_value, g_themed_icon_new("ph-globe-simple-symbolic"));
    }
    return TRUE;
}

static void
bind_website_icon(PrivacyPopover* self, OrionWebviewTabContent* content)
{
    unbind_website_icon(self);

    if (!content) {
        gtk_image_set_from_icon_name(self->website_icon, "ph-globe-simple-symbolic");
        return;
    }

    GBinding* binding = g_object_bind_property_full(
        content,
        "icon",
        self->website_icon,
        "gicon",
        G_BINDING_SYNC_CREATE,
        transform_tab_icon,
        nullptr,
        nullptr,
        nullptr);
    self->website_icon_binding = G_BINDING(g_object_ref(binding));
}

static void
clear_content_list(PrivacyPopover* self)
{
    while (GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(self->content_box)))
        gtk_box_remove(self->content_box, child);
}

static void
append_empty_state(
    PrivacyPopover* self,
    const char* icon_name,
    const char* title,
    const char* subtitle)
{
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_hexpand(box, TRUE);
    gtk_widget_set_vexpand(box, TRUE);
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(box, 18);
    gtk_widget_set_margin_bottom(box, 18);
    gtk_widget_set_margin_start(box, 12);
    gtk_widget_set_margin_end(box, 12);

    if (icon_name && *icon_name) {
        GtkWidget* icon = gtk_image_new_from_icon_name(icon_name);
        gtk_image_set_pixel_size(GTK_IMAGE(icon), 24);
        gtk_widget_set_opacity(icon, 0.58);
        gtk_box_append(GTK_BOX(box), icon);
    }

    if (title && *title) {
        GtkWidget* title_lbl = gtk_label_new(title);
        gtk_widget_add_css_class(title_lbl, "cirrus-row-title");
        gtk_label_set_justify(GTK_LABEL(title_lbl), GTK_JUSTIFY_CENTER);
        gtk_box_append(GTK_BOX(box), title_lbl);
    }

    if (subtitle && *subtitle) {
        GtkWidget* sub_lbl = gtk_label_new(subtitle);
        gtk_widget_add_css_class(sub_lbl, "cirrus-row-subtitle");
        gtk_label_set_wrap(GTK_LABEL(sub_lbl), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(sub_lbl), 38);
        gtk_label_set_justify(GTK_LABEL(sub_lbl), GTK_JUSTIFY_CENTER);
        gtk_box_append(GTK_BOX(box), sub_lbl);
    }

    gtk_box_append(self->content_box, box);
}

static void
append_tracker_row(PrivacyPopover* self, const std::string& domain, bool add_divider)
{
    if (add_divider) {
        GtkWidget* sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_add_css_class(sep, "cirrus-row-divider");
        gtk_widget_set_margin_start(sep, 8);
        gtk_widget_set_margin_end(sep, 8);
        gtk_box_append(self->content_box, sep);
    }

    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_hexpand(row, TRUE);
    gtk_widget_add_css_class(row, "cirrus-setting-row");
    gtk_widget_set_margin_top(row, 6);
    gtk_widget_set_margin_bottom(row, 6);
    gtk_widget_set_margin_start(row, 8);
    gtk_widget_set_margin_end(row, 8);

    GtkWidget* icon = gtk_image_new_from_icon_name("shield-safe-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 14);
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
    gtk_widget_set_opacity(icon, 0.65);
    gtk_box_append(GTK_BOX(row), icon);

    GtkWidget* label = gtk_label_new(domain.c_str());
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(label, "cirrus-row-title");
    gtk_box_append(GTK_BOX(row), label);

    GtkWidget* badge = gtk_label_new(_("Prevented"));
    gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(badge, "cirrus-mono-badge");
    gtk_box_append(GTK_BOX(row), badge);

    gtk_box_append(self->content_box, row);
}

static void
render_active_report(PrivacyPopover* self)
{
    clear_content_list(self);

    if (cirrus_segmented_get_selected(self->content_segmented) == TAB_REQUESTS) {
        append_empty_state(
            self,
            "shield-safe-symbolic",
            _("Blocked Requests"),
            _("Blocked request details are not available yet."));
        return;
    }

    if (self->tracker_summary_loading) {
        append_empty_state(
            self,
            nullptr,
            _("Checking Trackers…"),
            _("Loading tracker information…"));
        return;
    }

    if (self->tracker_domains.empty()) {
        const char* subtitle = self->tracker_status_message.empty()
            ? _("No known trackers were prevented on this website.")
            : self->tracker_status_message.c_str();
        const char* title = self->tracker_status_message.empty()
            ? _("No Trackers Blocked")
            : _("Tracking Prevention");
        append_empty_state(self, "shield-safe-symbolic", title, subtitle);
        return;
    }

    bool first = true;
    for (const std::string& domain : self->tracker_domains) {
        append_tracker_row(self, domain, !first);
        first = false;
    }
}

static void
update_tracker_toggle_label(PrivacyPopover* self)
{
    const int count = static_cast<int>(self->tracker_domains.size());
    std::string seg_text = orion::text::translatef("Trackers (%1$d)", count);
    cirrus_segmented_set_label(self->content_segmented, TAB_TRACKERS, seg_text.c_str());

    std::string badge_text = std::to_string(count);
    gtk_label_set_text(self->tracker_count_badge, badge_text.c_str());
}

static void
on_segmented_selected_changed(CirrusSegmented*, guint, PrivacyPopover* self)
{
    render_active_report(self);
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

struct TrackerSummaryRequest {
    orion::gtk::WeakRefWrapper popover;
    guint64 generation;
    std::string first_party_domain;
    std::unordered_set<std::string> resource_domains;
};

static void
get_itp_summary_ready_cb(GObject* source_object, GAsyncResult* result, gpointer user_data)
{
    std::unique_ptr<TrackerSummaryRequest> request(
        static_cast<TrackerSummaryRequest*>(user_data));

    GError* error = nullptr;
    GList* summary = webkit_network_session_get_itp_summary_finish(
        WEBKIT_NETWORK_SESSION(source_object), result, &error);

    auto popover_ref = request->popover.lock();
    if (!popover_ref) {
        if (error)
            g_error_free(error);
        g_list_free_full(
            summary,
            reinterpret_cast<GDestroyNotify>(webkit_itp_third_party_unref));
        return;
    }

    PrivacyPopover* self = PRIVACY_POPOVER(popover_ref.get());
    if (request->generation != self->tracker_summary_generation) {
        if (error)
            g_error_free(error);
        g_list_free_full(
            summary,
            reinterpret_cast<GDestroyNotify>(webkit_itp_third_party_unref));
        return;
    }

    self->tracker_summary_loading = false;
    self->tracker_domains.clear();
    self->tracker_status_message.clear();

    if (error) {
        orion::log_warning("Failed to get ITP summary: %s", error->message);
        self->tracker_status_message = _("Tracker information could not be loaded.");
        g_error_free(error);
    } else {
        // last_update_time is session history. Use it only for presentation order,
        // never as proof that a tracker appeared in this particular navigation.
        std::vector<std::pair<std::string, gint64>> matching_domains;
        std::set<std::string> seen_domains;

        for (GList* item = summary; item; item = item->next) {
            auto* third_party = static_cast<WebKitITPThirdParty*>(item->data);
            const char* third_party_domain = webkit_itp_third_party_get_domain(third_party);
            if (!third_party_domain || !*third_party_domain)
                continue;

            std::string domain = third_party_domain;
            std::ranges::transform(domain, domain.begin(), [](unsigned char ch) {
                return static_cast<char>(g_ascii_tolower(ch));
            });
            if (!request->resource_domains.contains(domain))
                continue;

            for (GList* fp_item = webkit_itp_third_party_get_first_parties(third_party);
                 fp_item;
                 fp_item = fp_item->next) {
                auto* first_party = static_cast<WebKitITPFirstParty*>(fp_item->data);
                const char* first_party_domain = webkit_itp_first_party_get_domain(first_party);
                if (!first_party_domain
                    || g_ascii_strcasecmp(first_party_domain, request->first_party_domain.c_str()))
                    continue;

                // A granted Storage Access API exception means this third party is
                // currently allowed to use its website data under the first party.
                if (webkit_itp_first_party_get_website_data_access_allowed(first_party))
                    continue;

                if (seen_domains.insert(domain).second) {
                    GDateTime* last_updated =
                        webkit_itp_first_party_get_last_update_time(first_party);
                    matching_domains.emplace_back(
                        std::move(domain),
                        last_updated ? g_date_time_to_unix(last_updated) : -1);
                }
                break;
            }
        }

        std::ranges::sort(matching_domains, [](const auto& lhs, const auto& rhs) {
            if (lhs.second != rhs.second)
                return lhs.second > rhs.second;
            return lhs.first < rhs.first;
        });
        self->tracker_domains.reserve(matching_domains.size());
        for (auto& [domain, last_updated] : matching_domains)
            self->tracker_domains.push_back(std::move(domain));
    }

    g_list_free_full(
        summary,
        reinterpret_cast<GDestroyNotify>(webkit_itp_third_party_unref));

    update_tracker_toggle_label(self);
    render_active_report(self);
}

#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

GtkPopover*
privacy_popover_new()
{
    PrivacyPopover* self = PRIVACY_POPOVER(g_object_new(PRIVACY_POPOVER_TYPE, NULL));
    cirrus_segmented_set_selected_immediate(self->content_segmented, TAB_TRACKERS);
    return GTK_POPOVER(self);
}

void
privacy_popover_refresh(PrivacyPopover* self, MainWindow* main_window)
{
    g_return_if_fail(PRIVACY_IS_POPOVER(self));
    g_return_if_fail(MAIN_IS_WINDOW(main_window));

    cancel_scheduled_tracker_refresh(self);
    ++self->tracker_summary_generation;
    self->tracker_summary_loading = false;
    self->tracker_domains.clear();
    self->tracker_status_message.clear();

    OrionWebviewTabContent* content = main_window_get_current_tab_content(main_window);
    set_current_tab_content(self, content);
    bind_website_icon(self, content);
    if (!content) {
        gtk_label_set_text(self->website_label, _("This Page"));
        self->tracker_status_message = _("No website is selected.");
        update_tracker_toggle_label(self);
        render_active_report(self);
        return;
    }

    const std::string uri = orion_webview_tab_content_get_uri(content).uri();

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    const std::string first_party_domain = orion::registrable_domain_from_uri(uri);
    gtk_label_set_text(
        self->website_label,
        first_party_domain.empty() ? _("This Page") : first_party_domain.c_str());

    if (first_party_domain.empty()) {
        self->tracker_status_message = _("Tracker information is unavailable for this page.");
        update_tracker_toggle_label(self);
        render_active_report(self);
        return;
    }

    WebKitWebView* web_view = orion_webview_tab_content_get_webview(content);
    WebKitNetworkSession* network_session = web_view
        ? webkit_web_view_get_network_session(web_view)
        : nullptr;
    if (!network_session) {
        self->tracker_status_message = _("Tracker information is unavailable for this page.");
        update_tracker_toggle_label(self);
        render_active_report(self);
        return;
    }

    if (!webkit_network_session_get_itp_enabled(network_session)) {
        self->tracker_status_message = _("Tracking prevention is disabled for this website.");
        update_tracker_toggle_label(self);
        render_active_report(self);
        return;
    }

    self->tracker_summary_loading = true;
    cirrus_segmented_set_label(self->content_segmented, TAB_TRACKERS, _("Trackers (…)"));
    gtk_label_set_text(self->tracker_count_badge, "…");
    render_active_report(self);

    auto* request = new TrackerSummaryRequest {
        .popover = orion::gtk::WeakRefWrapper(self),
        .generation = self->tracker_summary_generation,
        .first_party_domain = first_party_domain,
        .resource_domains = orion_webview_tab_content_get_current_page_resource_domains(content),
    };
    webkit_network_session_get_itp_summary(
        network_session, nullptr, get_itp_summary_ready_cb, request);
#else
    gtk_label_set_text(self->website_label, uri.empty() ? _("This Page") : uri.c_str());
    self->tracker_status_message = _("Tracker information is unavailable in this build.");
    update_tracker_toggle_label(self);
    render_active_report(self);
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
}

static void
privacy_popover_map(GtkWidget* widget)
{
    if (gtk_popover_get_has_arrow(GTK_POPOVER(widget))) {
        gtk_popover_set_has_arrow(GTK_POPOVER(widget), FALSE);
    }
    GTK_WIDGET_CLASS(privacy_popover_parent_class)->map(widget);
    PrivacyPopover* self = PRIVACY_POPOVER(widget);
    if (self->glass_card) {
        cirrus_glass_card_animate_entrance(self->glass_card);
    }
}

static void
privacy_popover_init(PrivacyPopover* self)
{
    std::construct_at(&self->tracker_domains);
    std::construct_at(&self->tracker_status_message);
    g_weak_ref_init(&self->current_tab_content, nullptr);

    gtk_widget_init_template(GTK_WIDGET(self));

    // Wrap template root_box inside a pure-GPU CirrusGlassCard (CK_CARD_POPOVER)
    g_object_ref(self->root_box);
    gtk_box_remove(self->glass_host, GTK_WIDGET(self->root_box));
    GtkWidget* glass_card = cirrus_glass_card_new(CK_CARD_POPOVER, 16.0f);
    gtk_widget_set_hexpand(glass_card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(glass_card), GTK_WIDGET(self->root_box));
    gtk_box_append(self->glass_host, glass_card);
    g_object_unref(self->root_box);
    self->glass_card = CIRRUS_GLASS_CARD(glass_card);

    GtkWidget* seg = cirrus_segmented_new();
    gtk_widget_set_hexpand(seg, TRUE);
    cirrus_segmented_append(CIRRUS_SEGMENTED(seg), _("Trackers (0)"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(seg), _("Requests (–)"));
    cirrus_segmented_set_selected_immediate(CIRRUS_SEGMENTED(seg), TAB_TRACKERS);
    g_signal_connect(seg, "selected-changed", G_CALLBACK(on_segmented_selected_changed), self);
    gtk_box_append(self->segmented_slot, seg);
    self->content_segmented = CIRRUS_SEGMENTED(seg);

    render_active_report(self);
}

static void
privacy_popover_dispose(GObject* object)
{
    PrivacyPopover* self = PRIVACY_POPOVER(object);
    cancel_scheduled_tracker_refresh(self);
    set_current_tab_content(self, nullptr);
    unbind_website_icon(self);
    gtk_widget_dispose_template(GTK_WIDGET(self), PRIVACY_POPOVER_TYPE);
    G_OBJECT_CLASS(privacy_popover_parent_class)->dispose(object);
}

static void
privacy_popover_finalize(GObject* object)
{
    PrivacyPopover* self = PRIVACY_POPOVER(object);
    g_weak_ref_clear(&self->current_tab_content);
    std::destroy_at(&self->tracker_domains);
    std::destroy_at(&self->tracker_status_message);
    G_OBJECT_CLASS(privacy_popover_parent_class)->finalize(object);
}

static void
privacy_popover_class_init(PrivacyPopoverClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = privacy_popover_dispose;
    object_class->finalize = privacy_popover_finalize;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->map = privacy_popover_map;
    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/privacy_popover.ui");

    gtk_widget_class_bind_template_child(widget_class, PrivacyPopover, glass_host);
    gtk_widget_class_bind_template_child(widget_class, PrivacyPopover, root_box);
    gtk_widget_class_bind_template_child(widget_class, PrivacyPopover, website_icon);
    gtk_widget_class_bind_template_child(widget_class, PrivacyPopover, website_label);
    gtk_widget_class_bind_template_child(widget_class, PrivacyPopover, tracker_count_badge);
    gtk_widget_class_bind_template_child(widget_class, PrivacyPopover, segmented_slot);
    gtk_widget_class_bind_template_child(widget_class, PrivacyPopover, content_box);
}
