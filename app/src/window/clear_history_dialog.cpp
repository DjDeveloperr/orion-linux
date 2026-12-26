#include <chrono>
#include <gdk/gdk.h>

#include <common/src/log.h>

#include "../app.h"
#include "clear_history_dialog.h"
#include "window/main_window/main_window.h"

struct _ClearHistoryDialog
{
    AdwDialog parent;

    AdwComboRow* time_range_row;
    GtkCheckButton* history_check;
    GtkCheckButton* cookies_check;
    GtkCheckButton* cache_check;
    GtkButton* clear_button;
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
        gtk_check_button_get_active(self->history_check) ||
        gtk_check_button_get_active(self->cookies_check) ||
        gtk_check_button_get_active(self->cache_check);
    gtk_widget_set_sensitive(GTK_WIDGET(self->clear_button), any);
}

static void
on_option_toggled(GtkCheckButton* check, gpointer user_data)
{
    update_clear_button_sensitivity(CLEAR_HISTORY_DIALOG(user_data));
}

static void
on_clear_clicked(GtkButton* button, gpointer user_data)
{
    ClearHistoryDialog* self = CLEAR_HISTORY_DIALOG(user_data);
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(button));
    MainWindow* win = (root && MAIN_IS_WINDOW(root)) ? MAIN_WINDOW(root) : nullptr;
    if (!win) {
        adw_dialog_close(ADW_DIALOG(self));
        return;
    }

    guint range_idx = adw_combo_row_get_selected(self->time_range_row);
    bool clear_history = gtk_check_button_get_active(self->history_check);
    bool clear_cookies = gtk_check_button_get_active(self->cookies_check);
    bool clear_cache = gtk_check_button_get_active(self->cache_check);

    // Map dropdown index to GTimeSpan (microseconds; 0 = all time) and seconds
    GTimeSpan webkit_timespan = 0;
    int64_t range_seconds = 0;
    switch (range_idx) {
        case 0: // Last Hour
            webkit_timespan = G_TIME_SPAN_HOUR;
            range_seconds = 3600;
            break;
        case 1: // Last 24 Hours
            webkit_timespan = G_TIME_SPAN_DAY;
            range_seconds = 86400;
            break;
        case 2: // Last 7 Days
            webkit_timespan = 7LL * G_TIME_SPAN_DAY;
            range_seconds = 7LL * 86400;
            break;
        case 3: // Last 4 Weeks
            webkit_timespan = 28LL * G_TIME_SPAN_DAY;
            range_seconds = 28LL * 86400;
            break;
        case 4: // All Time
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
on_cancel_clicked(GtkButton* button, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

static void
clear_history_dialog_init(ClearHistoryDialog* self)
{
    gtk_widget_init_template(GTK_WIDGET(self));
    update_clear_button_sensitivity(self);
}

static void
clear_history_dialog_class_init(ClearHistoryDialogClass* klass)
{
    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/clear_history_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, ClearHistoryDialog, time_range_row);
    gtk_widget_class_bind_template_child(widget_class, ClearHistoryDialog, history_check);
    gtk_widget_class_bind_template_child(widget_class, ClearHistoryDialog, cookies_check);
    gtk_widget_class_bind_template_child(widget_class, ClearHistoryDialog, cache_check);
    gtk_widget_class_bind_template_child(widget_class, ClearHistoryDialog, clear_button);

    gtk_widget_class_bind_template_callback(widget_class, on_option_toggled);
    gtk_widget_class_bind_template_callback(widget_class, on_clear_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_cancel_clicked);
}
