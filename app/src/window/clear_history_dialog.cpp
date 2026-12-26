#include <algorithm>
#include <chrono>
#include <gdk/gdk.h>
#include <glib/gi18n.h>

#include <common/src/log.h>

#include "../app.h"
#include "cirruskit/cirrus_controls.h"
#include "clear_history_dialog.h"
#include "window/main_window/main_window.h"

struct _ClearHistoryDialog
{
    AdwDialog parent;

    CirrusSegmented* time_range_segmented;
    CirrusSwitch* history_switch;
    CirrusSwitch* cookies_switch;
    CirrusSwitch* cache_switch;
    CirrusButton* clear_button;
};

G_DEFINE_TYPE(ClearHistoryDialog, clear_history_dialog, ADW_TYPE_DIALOG)

AdwDialog*
clear_history_dialog_new()
{
    return ADW_DIALOG(g_object_new(CLEAR_HISTORY_DIALOG_TYPE, NULL));
}

static void
update_clear_button_sensitivity(ClearHistoryDialog* self)
{
    gboolean any =
        cirrus_switch_get_active(self->history_switch) ||
        cirrus_switch_get_active(self->cookies_switch) ||
        cirrus_switch_get_active(self->cache_switch);
    gtk_widget_set_sensitive(GTK_WIDGET(self->clear_button), any);
}

static void
on_option_toggled(CirrusSwitch*, gpointer user_data)
{
    update_clear_button_sensitivity(CLEAR_HISTORY_DIALOG(user_data));
}

static void
on_clear_clicked(CirrusButton* button, gpointer user_data)
{
    ClearHistoryDialog* self = CLEAR_HISTORY_DIALOG(user_data);
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(button));
    MainWindow* win = (root && MAIN_IS_WINDOW(root)) ? MAIN_WINDOW(root) : nullptr;
    if (!win) {
        adw_dialog_close(ADW_DIALOG(self));
        return;
    }

    guint range_idx = cirrus_segmented_get_selected(self->time_range_segmented);
    bool clear_history = cirrus_switch_get_active(self->history_switch);
    bool clear_cookies = cirrus_switch_get_active(self->cookies_switch);
    bool clear_cache = cirrus_switch_get_active(self->cache_switch);

    // Map segmented index to GTimeSpan (microseconds; 0 = all time) and seconds
    GTimeSpan webkit_timespan = 0;
    int64_t range_seconds = 0;
    switch (range_idx) {
        case 0: // Last Hour (1h)
            webkit_timespan = G_TIME_SPAN_HOUR;
            range_seconds = 3600;
            break;
        case 1: // Last 24 Hours (24h)
            webkit_timespan = G_TIME_SPAN_DAY;
            range_seconds = 86400;
            break;
        case 2: // Last 7 Days (7d)
            webkit_timespan = 7LL * G_TIME_SPAN_DAY;
            range_seconds = 7LL * 86400;
            break;
        case 3: // Last 4 Weeks (4w)
            webkit_timespan = 28LL * G_TIME_SPAN_DAY;
            range_seconds = 28LL * 86400;
            break;
        case 4: // All Time (All)
        default:
            webkit_timespan = 0;
            range_seconds = 0;
            break;
    }

    orion::ProfileId profile_id = main_window_get_current_profile_id(win);
    orion::gtk::WeakRefWrapper win_weak(G_OBJECT(win));

    if (clear_history) {
        if (range_seconds == 0) {
            const orion::ProfileHistoryQuery query{
                .profile_id = profile_id,
            };
            global_core_api->clear_history_entries(query, [win_weak](orion::Error err) {
                VERIFY_LOG(err);
                if (auto w = win_weak.lock()) {
                    main_window_invalidate_command_bar_library(MAIN_WINDOW(w.get()));
                }
            });
        } else {
            int64_t now_sec = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            int64_t cutoff_sec = std::max<int64_t>(0, now_sec - range_seconds);

            orion::GetHistoryEntryIdsQuery query{};
            query.profile_id = profile_id;
            query.visited_after = orion::UnixTimeUtc64(cutoff_sec);
            query.visited_before = orion::UnixTimeUtc64(now_sec + 86400);

            global_core_api->get_history_entry_ids(query, [win_weak](orion::GetHistoryEntryIdsReply reply) {
                VERIFY_LOG(reply.err);
                if (reply.err || reply.ids.empty()) return;
                global_core_api->delete_history_entries(reply.ids, [win_weak](orion::Error err) {
                    VERIFY_LOG(err);
                    if (auto w = win_weak.lock()) {
                        main_window_invalidate_command_bar_library(MAIN_WINDOW(w.get()));
                    }
                });
            });
        }
    }

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (clear_cookies || clear_cache) {
        unsigned int types_mask = 0;
        if (clear_cookies) {
            types_mask |= WEBKIT_WEBSITE_DATA_COOKIES
                | WEBKIT_WEBSITE_DATA_LOCAL_STORAGE
                | WEBKIT_WEBSITE_DATA_SESSION_STORAGE
                | WEBKIT_WEBSITE_DATA_INDEXEDDB_DATABASES
                | WEBKIT_WEBSITE_DATA_DOM_CACHE
                | WEBKIT_WEBSITE_DATA_SERVICE_WORKER_REGISTRATIONS
                | WEBKIT_WEBSITE_DATA_HSTS_CACHE
                | WEBKIT_WEBSITE_DATA_ITP;
        }
        if (clear_cache) {
            types_mask |= WEBKIT_WEBSITE_DATA_DISK_CACHE
                | WEBKIT_WEBSITE_DATA_MEMORY_CACHE
                | WEBKIT_WEBSITE_DATA_OFFLINE_APPLICATION_CACHE;
        }

        WebExtensionWebViewFactory& factory = main_window_get_current_webview_factory(win);
        WebKitNetworkSession* session = reinterpret_cast<WebKitNetworkSession*>(factory.network_session());
        if (session) {
            WebKitWebsiteDataManager* mgr = webkit_network_session_get_website_data_manager(session);
            if (mgr) {
                webkit_website_data_manager_clear(
                    mgr,
                    static_cast<WebKitWebsiteDataTypes>(types_mask),
                    webkit_timespan,
                    nullptr,
                    [](GObject* source, GAsyncResult* res, gpointer) {
                        GError* err = nullptr;
                        webkit_website_data_manager_clear_finish(
                            WEBKIT_WEBSITE_DATA_MANAGER(source), res, &err);
                        if (err) {
                            orion::log_error("ClearHistoryDialog: failed to clear website data: %s", err->message);
                            g_error_free(err);
                        } else {
                            orion::log_info("ClearHistoryDialog: cleared selected website data");
                        }
                    },
                    nullptr);
            }
        }
    }
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

    adw_dialog_close(ADW_DIALOG(self));
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
clear_history_dialog_init(ClearHistoryDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));

    GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_margin_top(body, 14);
    gtk_widget_set_margin_bottom(body, 18);
    gtk_widget_set_margin_start(body, 18);
    gtk_widget_set_margin_end(body, 18);

    GtkWidget* subtitle = gtk_label_new(_("Choose what to remove from this profile."));
    gtk_label_set_xalign(GTK_LABEL(subtitle), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(subtitle), TRUE);
    gtk_widget_add_css_class(subtitle, "cirrus-sheet-subtitle");
    gtk_box_append(GTK_BOX(body), subtitle);

    // Time range selector (CirrusSegmented pill control)
    GtkWidget* range_group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget* range_title = gtk_label_new(_("Time Range"));
    gtk_label_set_xalign(GTK_LABEL(range_title), 0.0f);
    gtk_widget_set_margin_start(range_title, 6);
    gtk_widget_add_css_class(range_title, "cirrus-section-title");
    gtk_box_append(GTK_BOX(range_group), range_title);

    GtkWidget* seg = cirrus_segmented_new();
    gtk_widget_set_hexpand(seg, TRUE);
    cirrus_segmented_append(CIRRUS_SEGMENTED(seg), _("1h"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(seg), _("24h"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(seg), _("7d"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(seg), _("4w"));
    cirrus_segmented_append(CIRRUS_SEGMENTED(seg), _("All"));
    cirrus_segmented_set_selected_immediate(CIRRUS_SEGMENTED(seg), 4);
    self->time_range_segmented = CIRRUS_SEGMENTED(seg);
    gtk_box_append(GTK_BOX(range_group), seg);
    gtk_box_append(GTK_BOX(body), range_group);

    // Data to Clear grouped section card (plain-text labels never break on '&')
    GtkBox* rows_box = nullptr;
    GtkWidget* data_section = cirrus_section_card_new(_("Data to Clear"), &rows_box);

    GtkWidget* history_sw = cirrus_switch_new(TRUE);
    self->history_switch = CIRRUS_SWITCH(history_sw);
    g_signal_connect(history_sw, "toggled", G_CALLBACK(on_option_toggled), self);
    cirrus_section_card_append_row(
        rows_box,
        cirrus_setting_row_new(
            _("Browsing History"),
            _("Visited pages and autocomplete suggestions"),
            history_sw));

    GtkWidget* cookies_sw = cirrus_switch_new(TRUE);
    self->cookies_switch = CIRRUS_SWITCH(cookies_sw);
    g_signal_connect(cookies_sw, "toggled", G_CALLBACK(on_option_toggled), self);
    cirrus_section_card_append_row(
        rows_box,
        cirrus_setting_row_new(
            _("Cookies & Site Data"),
            _("Sign-in sessions and site preferences"),
            cookies_sw));

    GtkWidget* cache_sw = cirrus_switch_new(TRUE);
    self->cache_switch = CIRRUS_SWITCH(cache_sw);
    g_signal_connect(cache_sw, "toggled", G_CALLBACK(on_option_toggled), self);
    cirrus_section_card_append_row(
        rows_box,
        cirrus_setting_row_new(
            _("Cached Images & Files"),
            _("Temporary assets stored to speed up loading"),
            cache_sw));

    gtk_box_append(GTK_BOX(body), data_section);

    // Action footer
    GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_halign(footer, GTK_ALIGN_END);
    gtk_widget_set_margin_top(footer, 4);

    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(GTK_BOX(footer), cancel_btn);

    GtkWidget* clear_btn = cirrus_button_new(_("Clear Data"), CK_BUTTON_DESTRUCTIVE);
    g_signal_connect(clear_btn, "clicked", G_CALLBACK(on_clear_clicked), self);
    self->clear_button = CIRRUS_BUTTON(clear_btn);
    gtk_box_append(GTK_BOX(footer), clear_btn);

    gtk_box_append(GTK_BOX(body), footer);

    GtkWidget* sheet = cirrus_sheet_chrome_new(
        _("Clear Browsing Data"), body, 440, ADW_DIALOG(self));
    adw_dialog_set_child(ADW_DIALOG(self), sheet);

    update_clear_button_sensitivity(self);
}

static void
clear_history_dialog_class_init(ClearHistoryDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(
        widget_class, GRESOURCE_PREFIX "/src/window/clear_history_dialog.ui");
}
