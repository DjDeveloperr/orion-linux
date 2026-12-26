#include "window/icloud_account_dialog.h"

#include "app_password_storage.h"

#include <ctime>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace orion::gtk {

namespace {

std::string
format_relative_sync_time(int64_t last_sync_ts)
{
    if (last_sync_ts <= 0) {
        return "Never synced";
    }
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    int64_t delta = now - last_sync_ts;
    if (delta < 0) {
        delta = 0;
    }
    if (delta < 60) {
        return "Last synced just now";
    }
    if (delta < 3600) {
        return "Last synced " + std::to_string(delta / 60) + "m ago";
    }
    if (delta < 86400) {
        return "Last synced " + std::to_string(delta / 3600) + "h ago";
    }
    return "Last synced " + std::to_string(delta / 86400) + "d ago";
}

struct AccountDialogState {
    AdwDialog* dialog = nullptr;
    GtkStack* stack = nullptr;
    GtkLabel* error_label = nullptr;
    GtkWidget* spinner = nullptr;

    // Sign-in page widgets
    AdwEntryRow* apple_id_row = nullptr;
    AdwPasswordEntryRow* password_row = nullptr;
    GtkButton* sign_in_button = nullptr;

    // 2FA page widgets
    GtkLabel* twofa_message_label = nullptr;
    AdwEntryRow* twofa_code_row = nullptr;
    GtkButton* twofa_verify_button = nullptr;

    // Escrow passcode page widgets
    GtkLabel* passcode_message_label = nullptr;
    AdwComboRow* bottle_combo_row = nullptr;
    AdwPasswordEntryRow* passcode_row = nullptr;
    GtkButton* passcode_unlock_button = nullptr;
    std::vector<orion::icp::EscrowBottle> bottles;

    // Signed-in management page widgets
    AdwActionRow* account_info_row = nullptr;
    AdwActionRow* sync_info_row = nullptr;
    GtkButton* sign_out_button = nullptr;

    bool busy = false;
    bool login_in_flight = false;
    bool closed = false;

    std::function<void(const orion::icp::Status&)> on_status_changed;
};

void
set_error_text(AccountDialogState* st, const std::string& text)
{
    if (!st || !st->error_label) {
        return;
    }
    gtk_label_set_text(st->error_label, text.c_str());
    gtk_widget_set_visible(GTK_WIDGET(st->error_label), !text.empty());
}

void
set_busy(AccountDialogState* st, bool busy)
{
    if (!st) {
        return;
    }
    st->busy = busy;
    if (st->spinner) {
        gtk_widget_set_visible(st->spinner, busy);
    }
    if (st->sign_in_button) gtk_widget_set_sensitive(GTK_WIDGET(st->sign_in_button), !busy);
    if (st->twofa_verify_button) gtk_widget_set_sensitive(GTK_WIDGET(st->twofa_verify_button), !busy);
    if (st->passcode_unlock_button) gtk_widget_set_sensitive(GTK_WIDGET(st->passcode_unlock_button), !busy);
    if (st->sign_out_button) gtk_widget_set_sensitive(GTK_WIDGET(st->sign_out_button), !busy);
    if (st->apple_id_row) gtk_widget_set_sensitive(GTK_WIDGET(st->apple_id_row), !busy);
    if (st->password_row) gtk_widget_set_sensitive(GTK_WIDGET(st->password_row), !busy);
    if (st->twofa_code_row) gtk_widget_set_sensitive(GTK_WIDGET(st->twofa_code_row), !busy);
    if (st->passcode_row) gtk_widget_set_sensitive(GTK_WIDGET(st->passcode_row), !busy);
    if (st->bottle_combo_row) gtk_widget_set_sensitive(GTK_WIDGET(st->bottle_combo_row), !busy);
}

struct StatusTaskCtx {
    std::shared_ptr<AccountDialogState> state;
    orion::icp::Status result;
};

void
finish_refresh_and_close(const std::shared_ptr<AccountDialogState>& state)
{
    auto* ctx = new StatusTaskCtx{state, {}};
    GTask* task = g_task_new(
        nullptr,
        nullptr,
        +[](GObject*, GAsyncResult* res, gpointer) {
            auto* c = static_cast<StatusTaskCtx*>(g_task_propagate_pointer(G_TASK(res), nullptr));
            if (!c) {
                return;
            }
            std::unique_ptr<StatusTaskCtx> guard(c);
            orion::invalidate_icp_password_cache();
            if (c->state->on_status_changed) {
                c->state->on_status_changed(c->result);
            }
            if (!c->state->closed && c->state->dialog) {
                adw_dialog_close(c->state->dialog);
            }
        },
        nullptr
    );
    g_task_set_task_data(task, ctx, nullptr);
    g_task_run_in_thread(
        task,
        +[](GTask* t, gpointer, gpointer task_data, GCancellable*) {
            auto* c = static_cast<StatusTaskCtx*>(task_data);
            c->result = orion::icp::get_status();
            g_task_return_pointer(t, c, nullptr);
        }
    );
    g_object_unref(task);
}

void
handle_login_reply_on_main(const std::shared_ptr<AccountDialogState>& st, const orion::icp::LoginReply& reply)
{
    if (!st || st->closed) {
        return;
    }
    set_busy(st.get(), false);

    if (reply.ok && reply.state == "done") {
        st->login_in_flight = false;
        set_error_text(st.get(), "");
        finish_refresh_and_close(st);
        return;
    }

    if (reply.ok && reply.state == "needs_2fa") {
        st->login_in_flight = true;
        set_error_text(st.get(), "");
        if (st->twofa_message_label) {
            const std::string msg = reply.message.empty()
                ? "Enter the 6-digit verification code sent to your Apple device."
                : reply.message;
            gtk_label_set_text(st->twofa_message_label, msg.c_str());
        }
        if (st->twofa_code_row) {
            gtk_editable_set_text(GTK_EDITABLE(st->twofa_code_row), "");
        }
        gtk_stack_set_visible_child_name(st->stack, "twofa");
        return;
    }

    if (reply.ok && reply.state == "needs_passcode") {
        st->login_in_flight = true;
        set_error_text(st.get(), "");
        st->bottles = reply.bottles;
        if (st->passcode_message_label) {
            const std::string msg = reply.message.empty()
                ? "Enter the device passcode for a trusted Apple device to unlock iCloud Keychain."
                : reply.message;
            gtk_label_set_text(st->passcode_message_label, msg.c_str());
        }
        if (st->bottle_combo_row) {
            GtkStringList* list = gtk_string_list_new(nullptr);
            for (const auto& b : st->bottles) {
                gtk_string_list_append(list, b.label.empty() ? "Apple Device" : b.label.c_str());
            }
            adw_combo_row_set_model(st->bottle_combo_row, G_LIST_MODEL(list));
            g_object_unref(list);
        }
        if (st->passcode_row) {
            gtk_editable_set_text(GTK_EDITABLE(st->passcode_row), "");
        }
        gtk_stack_set_visible_child_name(st->stack, "passcode");
        return;
    }

    const std::string err = !reply.error.empty()
        ? reply.error
        : "Sign-in failed. Verify your Apple ID, password, and Anisette server.";
    set_error_text(st.get(), err);
}

struct LoginTaskCtx {
    std::shared_ptr<AccountDialogState> state;
    std::string a;
    std::string b;
    int32_t bottle_index = 0;
    orion::icp::LoginReply reply;
};

void
on_sign_in_clicked(GtkButton*, gpointer user_data)
{
    auto* holder = static_cast<std::shared_ptr<AccountDialogState>*>(user_data);
    auto st = *holder;
    if (st->busy) {
        return;
    }

    const char* raw_id = gtk_editable_get_text(GTK_EDITABLE(st->apple_id_row));
    const char* raw_pw = gtk_editable_get_text(GTK_EDITABLE(st->password_row));
    std::string apple_id = raw_id ? raw_id : "";
    std::string password = raw_pw ? raw_pw : "";

    if (apple_id.empty() || password.empty()) {
        set_error_text(st.get(), "Enter both your Apple ID and password.");
        return;
    }

    // Clear password widget immediately once captured for the RPC call.
    gtk_editable_set_text(GTK_EDITABLE(st->password_row), "");
    set_error_text(st.get(), "");
    set_busy(st.get(), true);

    auto* ctx = new LoginTaskCtx{st, std::move(apple_id), std::move(password), 0, {}};
    GTask* task = g_task_new(
        nullptr,
        nullptr,
        +[](GObject*, GAsyncResult* res, gpointer) {
            auto* c = static_cast<LoginTaskCtx*>(g_task_propagate_pointer(G_TASK(res), nullptr));
            if (!c) {
                return;
            }
            std::unique_ptr<LoginTaskCtx> guard(c);
            handle_login_reply_on_main(c->state, c->reply);
        },
        nullptr
    );
    g_task_set_task_data(task, ctx, nullptr);
    g_task_run_in_thread(
        task,
        +[](GTask* t, gpointer, gpointer task_data, GCancellable*) {
            auto* c = static_cast<LoginTaskCtx*>(task_data);
            c->reply = orion::icp::login_start(c->a, c->b);
            // Zero transient password buffer after RPC finishes.
            std::fill(c->b.begin(), c->b.end(), '\0');
            c->b.clear();
            g_task_return_pointer(t, c, nullptr);
        }
    );
    g_object_unref(task);
}

void
on_twofa_verify_clicked(GtkButton*, gpointer user_data)
{
    auto* holder = static_cast<std::shared_ptr<AccountDialogState>*>(user_data);
    auto st = *holder;
    if (st->busy) {
        return;
    }

    const char* raw_code = gtk_editable_get_text(GTK_EDITABLE(st->twofa_code_row));
    std::string code = raw_code ? raw_code : "";
    if (code.empty()) {
        set_error_text(st.get(), "Enter the 6-digit verification code.");
        return;
    }

    gtk_editable_set_text(GTK_EDITABLE(st->twofa_code_row), "");
    set_error_text(st.get(), "");
    set_busy(st.get(), true);

    auto* ctx = new LoginTaskCtx{st, std::move(code), {}, 0, {}};
    GTask* task = g_task_new(
        nullptr,
        nullptr,
        +[](GObject*, GAsyncResult* res, gpointer) {
            auto* c = static_cast<LoginTaskCtx*>(g_task_propagate_pointer(G_TASK(res), nullptr));
            if (!c) {
                return;
            }
            std::unique_ptr<LoginTaskCtx> guard(c);
            handle_login_reply_on_main(c->state, c->reply);
        },
        nullptr
    );
    g_task_set_task_data(task, ctx, nullptr);
    g_task_run_in_thread(
        task,
        +[](GTask* t, gpointer, gpointer task_data, GCancellable*) {
            auto* c = static_cast<LoginTaskCtx*>(task_data);
            c->reply = orion::icp::login_2fa(c->a);
            std::fill(c->a.begin(), c->a.end(), '\0');
            c->a.clear();
            g_task_return_pointer(t, c, nullptr);
        }
    );
    g_object_unref(task);
}

void
on_passcode_unlock_clicked(GtkButton*, gpointer user_data)
{
    auto* holder = static_cast<std::shared_ptr<AccountDialogState>*>(user_data);
    auto st = *holder;
    if (st->busy) {
        return;
    }

    const char* raw_passcode = gtk_editable_get_text(GTK_EDITABLE(st->passcode_row));
    std::string passcode = raw_passcode ? raw_passcode : "";
    if (passcode.empty()) {
        set_error_text(st.get(), "Enter your device passcode.");
        return;
    }

    guint sel = adw_combo_row_get_selected(st->bottle_combo_row);
    int32_t bottle_index = 0;
    if (sel != GTK_INVALID_LIST_POSITION && sel < st->bottles.size()) {
        bottle_index = st->bottles[sel].index;
    }

    gtk_editable_set_text(GTK_EDITABLE(st->passcode_row), "");
    set_error_text(st.get(), "");
    set_busy(st.get(), true);

    auto* ctx = new LoginTaskCtx{st, std::move(passcode), {}, bottle_index, {}};
    GTask* task = g_task_new(
        nullptr,
        nullptr,
        +[](GObject*, GAsyncResult* res, gpointer) {
            auto* c = static_cast<LoginTaskCtx*>(g_task_propagate_pointer(G_TASK(res), nullptr));
            if (!c) {
                return;
            }
            std::unique_ptr<LoginTaskCtx> guard(c);
            handle_login_reply_on_main(c->state, c->reply);
        },
        nullptr
    );
    g_task_set_task_data(task, ctx, nullptr);
    g_task_run_in_thread(
        task,
        +[](GTask* t, gpointer, gpointer task_data, GCancellable*) {
            auto* c = static_cast<LoginTaskCtx*>(task_data);
            c->reply = orion::icp::login_passcode(c->a, c->bottle_index, true);
            std::fill(c->a.begin(), c->a.end(), '\0');
            c->a.clear();
            g_task_return_pointer(t, c, nullptr);
        }
    );
    g_object_unref(task);
}

void
on_sign_out_clicked(GtkButton*, gpointer user_data)
{
    auto* holder = static_cast<std::shared_ptr<AccountDialogState>*>(user_data);
    auto st = *holder;
    if (st->busy) {
        return;
    }
    set_error_text(st.get(), "");
    set_busy(st.get(), true);

    auto* ctx = new StatusTaskCtx{st, {}};
    GTask* task = g_task_new(
        nullptr,
        nullptr,
        +[](GObject*, GAsyncResult* res, gpointer) {
            auto* c = static_cast<StatusTaskCtx*>(g_task_propagate_pointer(G_TASK(res), nullptr));
            if (!c) {
                return;
            }
            std::unique_ptr<StatusTaskCtx> guard(c);
            orion::invalidate_icp_password_cache();
            if (c->state->on_status_changed) {
                c->state->on_status_changed(c->result);
            }
            if (!c->state->closed && c->state->dialog) {
                adw_dialog_close(c->state->dialog);
            }
        },
        nullptr
    );
    g_task_set_task_data(task, ctx, nullptr);
    g_task_run_in_thread(
        task,
        +[](GTask* t, gpointer, gpointer task_data, GCancellable*) {
            auto* c = static_cast<StatusTaskCtx*>(task_data);
            c->result = orion::icp::logout();
            g_task_return_pointer(t, c, nullptr);
        }
    );
    g_object_unref(task);
}

void
on_cancel_clicked(GtkButton*, gpointer user_data)
{
    auto* holder = static_cast<std::shared_ptr<AccountDialogState>*>(user_data);
    if ((*holder)->dialog) {
        adw_dialog_close((*holder)->dialog);
    }
}

void
on_dialog_closed(AdwDialog*, gpointer user_data)
{
    auto* holder = static_cast<std::shared_ptr<AccountDialogState>*>(user_data);
    auto st = *holder;
    st->closed = true;
    st->dialog = nullptr;
    if (st->login_in_flight) {
        st->login_in_flight = false;
        GTask* task = g_task_new(nullptr, nullptr, nullptr, nullptr);
        g_task_run_in_thread(
            task,
            +[](GTask* t, gpointer, gpointer, GCancellable*) {
                (void)orion::icp::login_cancel();
                g_task_return_boolean(t, TRUE);
            }
        );
        g_object_unref(task);
    }
}

} // namespace

std::string
format_icloud_status_summary(const orion::icp::Status& status)
{
    if (!status.connected) {
        return "Not connected";
    }
    if (status.syncing) {
        return "Connected · Syncing…";
    }
    if (!status.logged_in) {
        return "Connected · Not signed in";
    }

    std::string out = "Connected · ";
    out += std::to_string(status.password_count);
    out += (status.password_count == 1 ? " password" : " passwords");
    out += " · ";
    out += format_relative_sync_time(status.last_sync_ts);
    if (!status.last_error.empty()) {
        out += " · ";
        out += status.last_error;
    }
    return out;
}

void
icloud_account_dialog_present(
    GtkWidget* parent,
    const orion::icp::Status& initial_status,
    std::function<void(const orion::icp::Status&)> on_status_changed)
{
    auto state = std::make_shared<AccountDialogState>();
    state->on_status_changed = std::move(on_status_changed);

    AdwDialog* dialog = adw_dialog_new();
    state->dialog = dialog;
    adw_dialog_set_title(
        dialog,
        initial_status.logged_in ? "iCloud Keychain Account" : "Sign In to iCloud Keychain"
    );
    adw_dialog_set_content_width(dialog, 440);

    AdwToolbarView* toolbar_view = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    AdwHeaderBar* header = ADW_HEADER_BAR(adw_header_bar_new());
    adw_toolbar_view_add_top_bar(toolbar_view, GTK_WIDGET(header));

    GtkBox* outer = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 14));
    gtk_widget_set_margin_top(GTK_WIDGET(outer), 16);
    gtk_widget_set_margin_bottom(GTK_WIDGET(outer), 20);
    gtk_widget_set_margin_start(GTK_WIDGET(outer), 20);
    gtk_widget_set_margin_end(GTK_WIDGET(outer), 20);

    GtkStack* stack = GTK_STACK(gtk_stack_new());
    gtk_stack_set_transition_type(stack, GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
    state->stack = stack;
    gtk_box_append(outer, GTK_WIDGET(stack));

    // Shared spinner + error label beneath stack pages.
    GtkBox* status_box = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    gtk_widget_set_halign(GTK_WIDGET(status_box), GTK_ALIGN_CENTER);
    GtkWidget* spinner = GTK_WIDGET(adw_spinner_new());
    gtk_widget_set_visible(spinner, FALSE);
    state->spinner = spinner;
    gtk_box_append(status_box, spinner);

    GtkLabel* err_label = GTK_LABEL(gtk_label_new(""));
    gtk_label_set_wrap(err_label, TRUE);
    gtk_label_set_max_width_chars(err_label, 44);
    gtk_widget_add_css_class(GTK_WIDGET(err_label), "error");
    gtk_widget_set_visible(GTK_WIDGET(err_label), FALSE);
    state->error_label = err_label;
    gtk_box_append(status_box, GTK_WIDGET(err_label));
    gtk_box_append(outer, GTK_WIDGET(status_box));

    auto* holder = new std::shared_ptr<AccountDialogState>(state);
    g_object_set_data_full(
        G_OBJECT(dialog),
        "icp-account-state",
        holder,
        +[](gpointer p) { delete static_cast<std::shared_ptr<AccountDialogState>*>(p); }
    );
    g_signal_connect(dialog, "closed", G_CALLBACK(on_dialog_closed), holder);

    // ---- Page 1: Signed-in account management ----
    {
        GtkBox* page = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 16));
        AdwPreferencesGroup* grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
        adw_preferences_group_set_title(grp, "Connected Account");
        adw_preferences_group_set_description(
            grp, "Cirrus reads passwords and verification codes from your local iCloud Keychain daemon."
        );

        AdwActionRow* acc_row = ADW_ACTION_ROW(adw_action_row_new());
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(acc_row), "Apple ID");
        adw_action_row_set_subtitle(
            acc_row,
            initial_status.account.empty() ? "Signed in" : initial_status.account.c_str()
        );
        state->account_info_row = acc_row;
        adw_preferences_group_add(grp, GTK_WIDGET(acc_row));

        AdwActionRow* sync_row = ADW_ACTION_ROW(adw_action_row_new());
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(sync_row), "Keychain Status");
        const std::string summary = format_icloud_status_summary(initial_status);
        adw_action_row_set_subtitle(sync_row, summary.c_str());
        state->sync_info_row = sync_row;
        adw_preferences_group_add(grp, GTK_WIDGET(sync_row));

        gtk_box_append(page, GTK_WIDGET(grp));

        GtkBox* actions = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10));
        gtk_widget_set_halign(GTK_WIDGET(actions), GTK_ALIGN_END);
        GtkButton* close_btn = GTK_BUTTON(gtk_button_new_with_label("Close"));
        g_signal_connect(close_btn, "clicked", G_CALLBACK(on_cancel_clicked), holder);
        gtk_box_append(actions, GTK_WIDGET(close_btn));

        GtkButton* sign_out_btn = GTK_BUTTON(gtk_button_new_with_label("Sign Out"));
        gtk_widget_add_css_class(GTK_WIDGET(sign_out_btn), "destructive-action");
        g_signal_connect(sign_out_btn, "clicked", G_CALLBACK(on_sign_out_clicked), holder);
        state->sign_out_button = sign_out_btn;
        gtk_box_append(actions, GTK_WIDGET(sign_out_btn));

        gtk_box_append(page, GTK_WIDGET(actions));
        gtk_stack_add_named(stack, GTK_WIDGET(page), "signed_in");
    }

    // ---- Page 2: Apple ID Sign-In ----
    {
        GtkBox* page = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 16));
        AdwPreferencesGroup* grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
        adw_preferences_group_set_title(grp, "Apple Account");
        adw_preferences_group_set_description(
            grp, "Credentials are sent directly to the local daemon for read-only iCloud Keychain sync."
        );

        AdwEntryRow* id_row = ADW_ENTRY_ROW(adw_entry_row_new());
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(id_row), "Apple ID");
        state->apple_id_row = id_row;
        adw_preferences_group_add(grp, GTK_WIDGET(id_row));

        AdwPasswordEntryRow* pw_row = ADW_PASSWORD_ENTRY_ROW(adw_password_entry_row_new());
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pw_row), "Password");
        state->password_row = pw_row;
        adw_preferences_group_add(grp, GTK_WIDGET(pw_row));

        gtk_box_append(page, GTK_WIDGET(grp));

        GtkBox* actions = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10));
        gtk_widget_set_halign(GTK_WIDGET(actions), GTK_ALIGN_END);
        GtkButton* cancel_btn = GTK_BUTTON(gtk_button_new_with_label("Cancel"));
        g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), holder);
        gtk_box_append(actions, GTK_WIDGET(cancel_btn));

        GtkButton* sign_in_btn = GTK_BUTTON(gtk_button_new_with_label("Sign In"));
        gtk_widget_add_css_class(GTK_WIDGET(sign_in_btn), "suggested-action");
        g_signal_connect(sign_in_btn, "clicked", G_CALLBACK(on_sign_in_clicked), holder);
        state->sign_in_button = sign_in_btn;
        gtk_box_append(actions, GTK_WIDGET(sign_in_btn));

        gtk_box_append(page, GTK_WIDGET(actions));
        gtk_stack_add_named(stack, GTK_WIDGET(page), "sign_in");
    }

    // ---- Page 3: 2FA Verification ----
    {
        GtkBox* page = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 16));
        GtkLabel* msg = GTK_LABEL(gtk_label_new("Enter the 6-digit verification code sent to your Apple device."));
        gtk_label_set_wrap(msg, TRUE);
        gtk_label_set_xalign(msg, 0.0f);
        state->twofa_message_label = msg;
        gtk_box_append(page, GTK_WIDGET(msg));

        AdwPreferencesGroup* grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
        AdwEntryRow* code_row = ADW_ENTRY_ROW(adw_entry_row_new());
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(code_row), "Verification Code");
        state->twofa_code_row = code_row;
        adw_preferences_group_add(grp, GTK_WIDGET(code_row));
        gtk_box_append(page, GTK_WIDGET(grp));

        GtkBox* actions = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10));
        gtk_widget_set_halign(GTK_WIDGET(actions), GTK_ALIGN_END);
        GtkButton* cancel_btn = GTK_BUTTON(gtk_button_new_with_label("Cancel"));
        g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), holder);
        gtk_box_append(actions, GTK_WIDGET(cancel_btn));

        GtkButton* verify_btn = GTK_BUTTON(gtk_button_new_with_label("Verify"));
        gtk_widget_add_css_class(GTK_WIDGET(verify_btn), "suggested-action");
        g_signal_connect(verify_btn, "clicked", G_CALLBACK(on_twofa_verify_clicked), holder);
        state->twofa_verify_button = verify_btn;
        gtk_box_append(actions, GTK_WIDGET(verify_btn));

        gtk_box_append(page, GTK_WIDGET(actions));
        gtk_stack_add_named(stack, GTK_WIDGET(page), "twofa");
    }

    // ---- Page 4: Escrow Device Passcode Unlock ----
    {
        GtkBox* page = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 16));
        GtkLabel* msg = GTK_LABEL(gtk_label_new(
            "Select a trusted Apple device and enter its passcode to unlock iCloud Keychain. "
            "Warning: too many wrong passcode attempts can permanently reset the escrow record."
        ));
        gtk_label_set_wrap(msg, TRUE);
        gtk_label_set_xalign(msg, 0.0f);
        state->passcode_message_label = msg;
        gtk_box_append(page, GTK_WIDGET(msg));

        AdwPreferencesGroup* grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
        AdwComboRow* combo = ADW_COMBO_ROW(adw_combo_row_new());
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(combo), "Trusted Device");
        state->bottle_combo_row = combo;
        adw_preferences_group_add(grp, GTK_WIDGET(combo));

        AdwPasswordEntryRow* pc_row = ADW_PASSWORD_ENTRY_ROW(adw_password_entry_row_new());
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(pc_row), "Device Passcode");
        state->passcode_row = pc_row;
        adw_preferences_group_add(grp, GTK_WIDGET(pc_row));
        gtk_box_append(page, GTK_WIDGET(grp));

        GtkBox* actions = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10));
        gtk_widget_set_halign(GTK_WIDGET(actions), GTK_ALIGN_END);
        GtkButton* cancel_btn = GTK_BUTTON(gtk_button_new_with_label("Cancel"));
        g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), holder);
        gtk_box_append(actions, GTK_WIDGET(cancel_btn));

        GtkButton* unlock_btn = GTK_BUTTON(gtk_button_new_with_label("Unlock Keychain"));
        gtk_widget_add_css_class(GTK_WIDGET(unlock_btn), "suggested-action");
        g_signal_connect(unlock_btn, "clicked", G_CALLBACK(on_passcode_unlock_clicked), holder);
        state->passcode_unlock_button = unlock_btn;
        gtk_box_append(actions, GTK_WIDGET(unlock_btn));

        gtk_box_append(page, GTK_WIDGET(actions));
        gtk_stack_add_named(stack, GTK_WIDGET(page), "passcode");
    }

    gtk_stack_set_visible_child_name(
        stack, initial_status.logged_in ? "signed_in" : "sign_in"
    );

    adw_toolbar_view_set_content(toolbar_view, GTK_WIDGET(outer));
    adw_dialog_set_child(dialog, GTK_WIDGET(toolbar_view));
    adw_dialog_present(dialog, parent);
}

} // namespace orion::gtk
