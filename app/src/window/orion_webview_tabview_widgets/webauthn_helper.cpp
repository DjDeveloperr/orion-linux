#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

#include "webauthn_helper.h"

#include "scripts/webauthn_scripts.h"
#include "platform/user_auth/user_auth.h"
#include "util/jsc_util.h"
#include "util/ref_util.h"

#include <common/src/defer.h>
#include <common/src/log.h>

#include <adwaita.h>
#include <gio/gio.h>
#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <jsc/jsc.h>
#include <libsoup/soup.h>
#include <webkit/webkit.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace orion::gtk {

namespace {

constexpr const char* kWebAuthnMessageHandlerName = "orionWebAuthn";

struct PasskeyMetadata {
    std::string credential_id;
    std::string rp_id;
    std::string user_handle;
    std::string user_name;
    std::string display_name;
};

struct PasskeyAssertion {
    std::string credential_id;
    std::string authenticator_data;
    std::string signature;
    std::string user_handle;
};

std::string
xdg_config_home()
{
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0] != '\0') {
        return std::string(xdg);
    }
    const char* home = std::getenv("HOME");
    if (home && home[0] != '\0') {
        return std::string(home) + "/.config";
    }
    return "";
}

std::string
xdg_data_home()
{
    const char* xdg = std::getenv("XDG_DATA_HOME");
    if (xdg && xdg[0] != '\0') {
        return std::string(xdg);
    }
    const char* home = std::getenv("HOME");
    if (home && home[0] != '\0') {
        return std::string(home) + "/.local/share";
    }
    return "";
}

bool
is_regular_file(const std::string& path)
{
    struct stat st{};
    return !path.empty() && stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool
is_executable_file(const std::string& path)
{
    return is_regular_file(path) && access(path.c_str(), X_OK) == 0;
}

std::string
ascii_lower_trim_strip_dot(const std::string& input)
{
    size_t start = 0;
    while (start < input.size() && std::isspace(static_cast<unsigned char>(input[start]))) {
        ++start;
    }
    size_t end = input.size();
    while (end > start && std::isspace(static_cast<unsigned char>(input[end - 1]))) {
        --end;
    }
    std::string out;
    out.reserve(end - start);
    for (size_t i = start; i < end; ++i) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(input[i]))));
    }
    if (!out.empty() && out.back() == '.') {
        out.pop_back();
    }
    return out;
}

bool
is_valid_hostname_syntax(const std::string& host)
{
    if (host.empty() || host.size() > 253) {
        return false;
    }
    if (host.front() == '.' || host.back() == '.' || host.front() == '-' || host.back() == '-') {
        return false;
    }
    size_t label_len = 0;
    char prev = '\0';
    for (size_t i = 0; i < host.size(); ++i) {
        const char ch = host[i];
        if (ch == '.') {
            if (label_len == 0 || label_len > 63 || prev == '-') {
                return false;
            }
            label_len = 0;
        } else if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-') {
            if (label_len == 0 && ch == '-') {
                return false;
            }
            ++label_len;
            if (label_len > 63) {
                return false;
            }
        } else {
            return false;
        }
        prev = ch;
    }
    return label_len > 0 && label_len <= 63 && prev != '-';
}

std::string
strip_b64_padding(std::string s)
{
    while (!s.empty() && s.back() == '=') {
        s.pop_back();
    }
    return s;
}

std::string
json_escape(const std::string& input)
{
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char ch : input) {
        switch (ch) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

std::string
get_jsc_string_prop(JSCValue* obj, const char* name)
{
    if (!obj || !jsc_value_is_object(obj) || !jsc_value_object_has_property(obj, name)) {
        return "";
    }
    JSCValue* prop = jsc_value_object_get_property(obj, name);
    if (!prop) {
        return "";
    }
    defer([prop] { g_object_unref(prop); });
    if (!jsc_value_is_string(prop)) {
        return "";
    }
    return orion::jsc::value_to_string(prop);
}

void
reply_with_json(WebKitScriptMessageReply* reply, const std::string& json)
{
    JSCContext* ctx = jsc_context_new();
    defer([ctx] { g_object_unref(ctx); });
    JSCValue* value = jsc_value_new_string(ctx, json.c_str());
    if (!value) {
        webkit_script_message_reply_return_error_message(reply, "internal JSON error");
        return;
    }
    defer([value] { g_object_unref(value); });
    webkit_script_message_reply_return_value(reply, value);
}

void
reply_with_error(
    WebKitScriptMessageReply* reply,
    const std::string& error_name,
    const std::string& error_message)
{
    const std::string json =
        std::string("{\"ok\":false,\"errorName\":\"") + json_escape(error_name) +
        "\",\"errorMessage\":\"" + json_escape(error_message) + "\"}";
    reply_with_json(reply, json);
}

struct SubprocessContext {
    std::function<void(bool ok, int exit_status, std::string stdout_text)> callback;
};

void
on_subprocess_communicate_done(GObject* source, GAsyncResult* result, gpointer user_data)
{
    std::unique_ptr<SubprocessContext> ctx(static_cast<SubprocessContext*>(user_data));
    GSubprocess* proc = G_SUBPROCESS(source);
    char* stdout_buf = nullptr;
    char* stderr_buf = nullptr;
    GError* err = nullptr;
    defer([&] {
        g_free(stdout_buf);
        g_free(stderr_buf);
        if (err) {
            g_error_free(err);
        }
    });

    const gboolean comm_ok = g_subprocess_communicate_utf8_finish(
        proc, result, &stdout_buf, &stderr_buf, &err);
    if (!comm_ok || err) {
        ctx->callback(false, -1, "");
        return;
    }

    const gboolean exited = g_subprocess_get_if_exited(proc);
    const int status = exited ? g_subprocess_get_exit_status(proc) : -1;
    std::string out = stdout_buf ? std::string(stdout_buf) : std::string();
    ctx->callback(exited && status == 0, status, std::move(out));
}

void
run_helper_async(
    const std::vector<std::string>& args,
    std::function<void(bool ok, int exit_status, std::string stdout_text)> callback)
{
    if (args.empty()) {
        callback(false, -1, "");
        return;
    }

    std::vector<const char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& arg : args) {
        argv.push_back(arg.c_str());
    }
    argv.push_back(nullptr);

    GError* err = nullptr;
    GSubprocess* proc = g_subprocess_newv(
        argv.data(),
        static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE),
        &err);
    if (!proc) {
        if (err) {
            orion::log_warning("WebAuthn helper spawn failed: %s", err->message);
            g_error_free(err);
        }
        callback(false, -1, "");
        return;
    }

    auto* ctx = new SubprocessContext{std::move(callback)};
    g_subprocess_communicate_utf8_async(
        proc,
        nullptr,
        nullptr,
        on_subprocess_communicate_done,
        ctx);
    g_object_unref(proc);
}

bool
parse_passkey_list_json(const std::string& json_text, std::vector<PasskeyMetadata>* out)
{
    out->clear();
    if (json_text.empty()) {
        return false;
    }

    JSCContext* ctx = jsc_context_new();
    defer([ctx] { g_object_unref(ctx); });

    JSCValue* array = jsc_value_new_from_json(ctx, json_text.c_str());
    if (!array) {
        return false;
    }
    defer([array] { g_object_unref(array); });
    if (!jsc_value_is_array(array)) {
        return false;
    }

    JSCValue* len_val = jsc_value_object_get_property(array, "length");
    if (!len_val) {
        return false;
    }
    defer([len_val] { g_object_unref(len_val); });
    const gint32 length = jsc_value_to_int32(len_val);

    for (gint32 i = 0; i < length; ++i) {
        JSCValue* obj = jsc_value_object_get_property_at_index(array, static_cast<guint>(i));
        if (!obj) {
            continue;
        }
        defer([obj] { g_object_unref(obj); });
        if (!jsc_value_is_object(obj)) {
            continue;
        }

        PasskeyMetadata meta{
            .credential_id = strip_b64_padding(get_jsc_string_prop(obj, "credentialId")),
            .rp_id = get_jsc_string_prop(obj, "rpId"),
            .user_handle = strip_b64_padding(get_jsc_string_prop(obj, "userHandle")),
            .user_name = get_jsc_string_prop(obj, "userName"),
            .display_name = get_jsc_string_prop(obj, "displayName"),
        };
        if (!meta.credential_id.empty() && !meta.rp_id.empty()) {
            out->push_back(std::move(meta));
        }
    }
    return true;
}

bool
parse_assertion_json(const std::string& json_text, PasskeyAssertion* out)
{
    if (json_text.empty()) {
        return false;
    }

    JSCContext* ctx = jsc_context_new();
    defer([ctx] { g_object_unref(ctx); });

    JSCValue* obj = jsc_value_new_from_json(ctx, json_text.c_str());
    if (!obj) {
        return false;
    }
    defer([obj] { g_object_unref(obj); });
    if (!jsc_value_is_object(obj)) {
        return false;
    }

    out->credential_id = strip_b64_padding(get_jsc_string_prop(obj, "credentialId"));
    out->authenticator_data = strip_b64_padding(get_jsc_string_prop(obj, "authenticatorData"));
    out->signature = strip_b64_padding(get_jsc_string_prop(obj, "signature"));
    out->user_handle = strip_b64_padding(get_jsc_string_prop(obj, "userHandle"));

    return !out->credential_id.empty() &&
           !out->authenticator_data.empty() &&
           !out->signature.empty();
}

struct PendingGetRequest {
    orion::gtk::WeakRefWrapper webview_weak;
    WebKitScriptMessageReply* reply = nullptr;
    bool replied = false;
    std::string helper_path;
    WebAuthnValidatedOrigin validated;
    std::string challenge_b64url;
    std::set<std::string> allow_credentials;
    std::vector<PasskeyMetadata> candidates;
    size_t selected_index = 0;

    PendingGetRequest(OrionWebkitWebview* webview, WebKitScriptMessageReply* r)
        : webview_weak(webview)
        , reply(webkit_script_message_reply_ref(r))
    {
    }

    ~PendingGetRequest()
    {
        if (reply) {
            if (!replied) {
                reply_with_error(reply, "NotAllowedError", "Passkey request cancelled.");
                replied = true;
            }
            webkit_script_message_reply_unref(reply);
            reply = nullptr;
        }
    }

    void finish_error(const std::string& name, const std::string& message)
    {
        if (replied || !reply) {
            return;
        }
        replied = true;
        reply_with_error(reply, name, message);
    }

    void finish_json(const std::string& json)
    {
        if (replied || !reply) {
            return;
        }
        replied = true;
        reply_with_json(reply, json);
    }
};

void
sign_selected_passkey(std::shared_ptr<PendingGetRequest> req)
{
    auto webview_ref = req->webview_weak.lock();
    if (!webview_ref) {
        req->finish_error("NotAllowedError", "Tab closed during passkey sign-in.");
        return;
    }

    // Re-verify the webview is still on the same origin before signing.
    const char* current_uri_cstr = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(webview_ref.get()));
    const std::string current_uri = current_uri_cstr ? std::string(current_uri_cstr) : "";
    auto rechecked = webauthn_validate_origin_and_rp_id(current_uri, req->validated.rp_id);
    if (!rechecked || rechecked->origin != req->validated.origin) {
        req->finish_error("SecurityError", "Origin changed before passkey confirmation.");
        return;
    }

    if (req->selected_index >= req->candidates.size()) {
        req->finish_error("NotAllowedError", "No passkey selected.");
        return;
    }

    const PasskeyMetadata& chosen = req->candidates[req->selected_index];
    const std::string client_data_json =
        webauthn_build_client_data_json(req->challenge_b64url, req->validated.origin);
    const std::string client_data_b64url = webauthn_base64url_encode(client_data_json);

    std::vector<std::string> args = {
        req->helper_path,
        "sign",
        "--rp-id",
        req->validated.rp_id,
        "--credential-id",
        chosen.credential_id,
        "--client-data-json",
        client_data_b64url,
    };

    run_helper_async(
        args,
        [req, client_data_b64url](bool ok, int exit_status, std::string stdout_text) {
            if (!ok) {
                orion::log_warning("WebAuthn helper sign failed (exit=%d)", exit_status);
                req->finish_error("NotAllowedError", "Failed to sign passkey assertion.");
                return;
            }

            PasskeyAssertion assertion{};
            if (!parse_assertion_json(stdout_text, &assertion)) {
                orion::log_warning("WebAuthn helper returned invalid assertion JSON");
                req->finish_error("NotAllowedError", "Invalid passkey assertion payload.");
                return;
            }

            const std::string response_json =
                std::string("{\"ok\":true,\"credentialId\":\"") + json_escape(assertion.credential_id) +
                "\",\"clientDataJSON\":\"" + json_escape(client_data_b64url) +
                "\",\"authenticatorData\":\"" + json_escape(assertion.authenticator_data) +
                "\",\"signature\":\"" + json_escape(assertion.signature) +
                "\",\"userHandle\":\"" + json_escape(assertion.user_handle) + "\"}";
            req->finish_json(response_json);
        });
}

struct PasskeyDialogState {
    std::shared_ptr<PendingGetRequest> req;
    std::vector<GtkCheckButton*> radios;
    bool handled = false;
};

void
verify_and_sign_passkey(std::shared_ptr<PendingGetRequest> req, GtkWidget* parent)
{
    if (!req || req->selected_index >= req->candidates.size()) {
        if (req) {
            req->finish_error("NotAllowedError", "No passkey selected.");
        }
        return;
    }

    const PasskeyMetadata& item = req->candidates[req->selected_index];
    std::string user_label = !item.user_name.empty()
        ? item.user_name
        : (!item.display_name.empty() ? item.display_name : std::string(_("Passkey")));
    std::string subtitle = req->validated.rp_id;
    if (!user_label.empty()) {
        subtitle = subtitle.empty() ? user_label : (subtitle + " — " + user_label);
    }

    orion::auth::authenticate_user_async(
        orion::auth::UserAuthRequest{
            .parent = parent,
            .title = _("Sign in with Passkey"),
            .subtitle = std::move(subtitle),
            .action_label = _("Sign In"),
        },
        [req = std::move(req)](orion::auth::UserAuthResult auth_result) {
            if (!auth_result.verified) {
                req->finish_error(
                    "NotAllowedError",
                    "User verification was cancelled.");
                return;
            }
            sign_selected_passkey(req);
        });
}

void
present_passkey_confirmation_dialog(std::shared_ptr<PendingGetRequest> req)
{
    auto webview_ref = req->webview_weak.lock();
    if (!webview_ref) {
        req->finish_error("NotAllowedError", "Tab closed.");
        return;
    }

    GtkWidget* webview_widget = GTK_WIDGET(webview_ref.get());
    GtkWidget* parent = gtk_widget_get_ancestor(webview_widget, GTK_TYPE_WINDOW);
    if (!parent) {
        parent = webview_widget;
    }

    // Single passkey: prompt directly with user verification (password / fingerprint / YubiKey)
    if (req->candidates.size() == 1) {
        req->selected_index = 0;
        verify_and_sign_passkey(std::move(req), parent);
        return;
    }

    AdwDialog* dialog = adw_alert_dialog_new(_("Sign in with Passkey"), nullptr);
    adw_alert_dialog_format_body(
        ADW_ALERT_DIALOG(dialog),
        _("Choose an iCloud passkey to sign in to “%s”:"),
        req->validated.rp_id.c_str());

    GtkWidget* list_box = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list_box), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(list_box, "boxed-list");

    auto* state = new PasskeyDialogState{req, {}};
    GtkCheckButton* group_leader = nullptr;

    for (size_t i = 0; i < req->candidates.size(); ++i) {
        const PasskeyMetadata& item = req->candidates[i];
        std::string title = !item.user_name.empty()
            ? item.user_name
            : (!item.display_name.empty() ? item.display_name : std::string(_("Passkey")));
        std::string subtitle = (!item.display_name.empty() && item.display_name != title)
            ? item.display_name
            : item.rp_id;

        GtkWidget* row = adw_action_row_new();
        adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title.c_str());
        adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle.c_str());

        GtkWidget* radio = gtk_check_button_new();
        if (group_leader) {
            gtk_check_button_set_group(GTK_CHECK_BUTTON(radio), group_leader);
        } else {
            group_leader = GTK_CHECK_BUTTON(radio);
            gtk_check_button_set_active(GTK_CHECK_BUTTON(radio), TRUE);
        }
        adw_action_row_add_prefix(ADW_ACTION_ROW(row), radio);
        adw_action_row_set_activatable_widget(ADW_ACTION_ROW(row), radio);
        state->radios.push_back(GTK_CHECK_BUTTON(radio));

        gtk_list_box_append(GTK_LIST_BOX(list_box), row);
    }

    adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), list_box);
    adw_alert_dialog_add_responses(
        ADW_ALERT_DIALOG(dialog),
        "cancel", _("Cancel"),
        "signin", _("Continue"),
        nullptr);
    adw_alert_dialog_set_response_appearance(
        ADW_ALERT_DIALOG(dialog), "signin", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "signin");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");

    g_signal_connect_data(
        dialog,
        "response",
        G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer user_data) {
            auto* st = static_cast<PasskeyDialogState*>(user_data);
            if (st->handled) {
                return;
            }
            st->handled = true;
            if (!response || std::string_view(response) != "signin") {
                st->req->finish_error(
                    "NotAllowedError",
                    "The passkey request was cancelled by the user.");
                return;
            }
            size_t picked = 0;
            for (size_t i = 0; i < st->radios.size(); ++i) {
                if (gtk_check_button_get_active(st->radios[i])) {
                    picked = i;
                    break;
                }
            }
            st->req->selected_index = picked;

            auto webview_ref = st->req->webview_weak.lock();
            if (!webview_ref) {
                st->req->finish_error("NotAllowedError", "Tab closed.");
                return;
            }
            GtkWidget* webview_widget = GTK_WIDGET(webview_ref.get());
            GtkWidget* parent_win = gtk_widget_get_ancestor(webview_widget, GTK_TYPE_WINDOW);
            if (!parent_win) {
                parent_win = webview_widget;
            }
            verify_and_sign_passkey(st->req, parent_win);
        }),
        state,
        [](gpointer user_data, GClosure*) {
            delete static_cast<PasskeyDialogState*>(user_data);
        },
        G_CONNECT_DEFAULT);

    adw_dialog_present(dialog, parent);
}

gboolean
on_webauthn_message_received(
    WebKitUserContentManager*,
    JSCValue* value,
    WebKitScriptMessageReply* reply,
    OrionWebkitWebview* self)
{
    if (!value || !jsc_value_is_object(value)) {
        reply_with_error(reply, "TypeError", "Invalid WebAuthn bridge message.");
        return TRUE;
    }

    const std::string action = get_jsc_string_prop(value, "action");
    if (action == "isAvailable") {
        const bool avail = webauthn_is_available();
        reply_with_json(reply, avail ? "{\"available\":true}" : "{\"available\":false}");
        return TRUE;
    }

    if (action != "get") {
        reply_with_error(reply, "NotSupportedError", "Unsupported WebAuthn action.");
        return TRUE;
    }

    const std::string helper = webauthn_find_helper_path();
    if (helper.empty() || !is_regular_file(webauthn_passkeys_store_path())) {
        reply_with_error(reply, "NotAllowedError", "iCloud Passkeys store is not available.");
        return TRUE;
    }

    const char* page_uri_cstr = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(self));
    const std::string page_uri = page_uri_cstr ? std::string(page_uri_cstr) : "";
    const std::string requested_rp_id = get_jsc_string_prop(value, "rpId");

    auto validated = webauthn_validate_origin_and_rp_id(page_uri, requested_rp_id);
    if (!validated) {
        reply_with_error(
            reply,
            "SecurityError",
            "The relying party ID is not a registrable domain suffix of, nor equal to, the current domain.");
        return TRUE;
    }

    const std::string challenge = strip_b64_padding(get_jsc_string_prop(value, "challenge"));
    if (!webauthn_is_valid_base64url(challenge)) {
        reply_with_error(reply, "TypeError", "Invalid WebAuthn challenge.");
        return TRUE;
    }

    auto req = std::make_shared<PendingGetRequest>(self, reply);
    req->helper_path = helper;
    req->validated = std::move(*validated);
    req->challenge_b64url = challenge;

    if (jsc_value_object_has_property(value, "allowCredentials")) {
        JSCValue* allow_val = jsc_value_object_get_property(value, "allowCredentials");
        if (allow_val) {
            defer([allow_val] { g_object_unref(allow_val); });
            if (jsc_value_is_array(allow_val)) {
                JSCValue* len_val = jsc_value_object_get_property(allow_val, "length");
                if (len_val) {
                    defer([len_val] { g_object_unref(len_val); });
                    const gint32 len = jsc_value_to_int32(len_val);
                    for (gint32 i = 0; i < len && i < 256; ++i) {
                        JSCValue* elem = jsc_value_object_get_property_at_index(
                            allow_val, static_cast<guint>(i));
                        if (!elem) {
                            continue;
                        }
                        defer([elem] { g_object_unref(elem); });
                        if (jsc_value_is_string(elem)) {
                            std::string id = strip_b64_padding(orion::jsc::value_to_string(elem));
                            if (webauthn_is_valid_base64url(id, 512)) {
                                req->allow_credentials.insert(std::move(id));
                            }
                        }
                    }
                }
            }
        }
    }

    std::vector<std::string> list_args = {
        req->helper_path,
        "list",
        "--rp-id",
        req->validated.rp_id,
    };

    run_helper_async(
        list_args,
        [req](bool ok, int exit_status, std::string stdout_text) {
            if (!ok) {
                orion::log_warning("WebAuthn helper list failed (exit=%d)", exit_status);
                req->finish_error("NotAllowedError", "Unable to query iCloud Passkeys.");
                return;
            }

            std::vector<PasskeyMetadata> listed;
            if (!parse_passkey_list_json(stdout_text, &listed)) {
                orion::log_warning("WebAuthn helper returned invalid list JSON");
                req->finish_error("NotAllowedError", "Unable to parse iCloud Passkeys list.");
                return;
            }

            req->candidates.clear();
            for (auto& item : listed) {
                if (ascii_lower_trim_strip_dot(item.rp_id) != req->validated.rp_id) {
                    continue;
                }
                if (!req->allow_credentials.empty() &&
                    req->allow_credentials.find(item.credential_id) == req->allow_credentials.end()) {
                    continue;
                }
                req->candidates.push_back(std::move(item));
            }

            if (req->candidates.empty()) {
                req->finish_error("NotAllowedError", "No matching passkeys found.");
                return;
            }

            present_passkey_confirmation_dialog(req);
        });

    return TRUE;
}

} // namespace

std::optional<WebAuthnValidatedOrigin>
webauthn_validate_origin_and_rp_id(
    const std::string& page_uri,
    const std::string& requested_rp_id)
{
    if (page_uri.empty()) {
        return std::nullopt;
    }

    GUri* parsed = g_uri_parse(page_uri.c_str(), G_URI_FLAGS_NONE, nullptr);
    if (!parsed) {
        return std::nullopt;
    }
    defer([parsed] { g_uri_unref(parsed); });

    const char* scheme_cstr = g_uri_get_scheme(parsed);
    const char* host_cstr = g_uri_get_host(parsed);
    if (!scheme_cstr || !host_cstr || host_cstr[0] == '\0') {
        return std::nullopt;
    }

    std::string scheme = ascii_lower_trim_strip_dot(scheme_cstr);
    std::string host = ascii_lower_trim_strip_dot(host_cstr);
    if (host.empty()) {
        return std::nullopt;
    }

    const bool is_https = (scheme == "https");
    const bool is_http_localhost = (scheme == "http" && host == "localhost");
    if (!is_https && !is_http_localhost) {
        return std::nullopt;
    }

    const gint port = g_uri_get_port(parsed);
    std::string origin = scheme + "://" + host;
    if (port > 0) {
        const bool is_default_port =
            (is_https && port == 443) || (!is_https && port == 80);
        if (!is_default_port) {
            origin += ":" + std::to_string(port);
        }
    }

    std::string rp_id = ascii_lower_trim_strip_dot(requested_rp_id);
    if (rp_id.empty()) {
        rp_id = host;
    } else {
        if (!is_valid_hostname_syntax(rp_id)) {
            return std::nullopt;
        }
        if (rp_id != host) {
            if (host == "localhost" ||
                g_hostname_is_ip_address(host.c_str()) ||
                g_hostname_is_ip_address(rp_id.c_str())) {
                return std::nullopt;
            }
            if (host.size() <= rp_id.size() + 1 ||
                host[host.size() - rp_id.size() - 1] != '.' ||
                host.compare(host.size() - rp_id.size(), rp_id.size(), rp_id) != 0) {
                return std::nullopt;
            }
            if (soup_tld_domain_is_public_suffix(rp_id.c_str())) {
                return std::nullopt;
            }
            if (soup_tld_get_base_domain(rp_id.c_str(), nullptr) == nullptr) {
                return std::nullopt;
            }
        }
    }

    return WebAuthnValidatedOrigin{
        .origin = std::move(origin),
        .host = std::move(host),
        .rp_id = std::move(rp_id),
    };
}

bool
webauthn_is_valid_base64url(const std::string& value, size_t max_len)
{
    if (value.empty() || value.size() > max_len) {
        return false;
    }
    for (unsigned char ch : value) {
        const bool ok =
            (ch >= 'A' && ch <= 'Z') ||
            (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') ||
            ch == '-' || ch == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::string
webauthn_base64url_encode(const std::string& raw)
{
    if (raw.empty()) {
        return "";
    }
    gchar* encoded = g_base64_encode(
        reinterpret_cast<const guchar*>(raw.data()),
        raw.size());
    if (!encoded) {
        return "";
    }
    defer([encoded] { g_free(encoded); });

    std::string out(encoded);
    for (char& ch : out) {
        if (ch == '+') {
            ch = '-';
        } else if (ch == '/') {
            ch = '_';
        }
    }
    while (!out.empty() && out.back() == '=') {
        out.pop_back();
    }
    return out;
}

std::string
webauthn_build_client_data_json(
    const std::string& challenge_b64url,
    const std::string& origin)
{
    return std::string("{\"type\":\"webauthn.get\",\"challenge\":\"") +
           json_escape(challenge_b64url) +
           "\",\"origin\":\"" + json_escape(origin) +
           "\",\"crossOrigin\":false}";
}

std::string
webauthn_passkeys_store_path()
{
    const std::string cfg = xdg_config_home();
    return cfg.empty() ? "" : (cfg + "/icp/passkeys.enc");
}

std::string
webauthn_find_helper_path()
{
    const char* env_helper = std::getenv("ORION_ICP_PASSKEYS_HELPER");
    if (env_helper && env_helper[0] != '\0' && is_executable_file(env_helper)) {
        return std::string(env_helper);
    }

    const std::string cfg = xdg_config_home();
    if (!cfg.empty()) {
        const std::string candidate = cfg + "/icp/orion-passkeys";
        if (is_executable_file(candidate)) {
            return candidate;
        }
    }

    const std::string data = xdg_data_home();
    if (!data.empty()) {
        const std::string candidate = data + "/icp/orion-passkeys";
        if (is_executable_file(candidate)) {
            return candidate;
        }
    }

    gchar* in_path = g_find_program_in_path("orion-icp-passkeys");
    if (in_path) {
        std::string found(in_path);
        g_free(in_path);
        return found;
    }
    return "";
}

bool
webauthn_is_available()
{
    return !webauthn_find_helper_path().empty() &&
           is_regular_file(webauthn_passkeys_store_path());
}

void
register_webauthn_handler(OrionWebkitWebview* webview)
{
    WebKitUserContentManager* mgr =
        webkit_web_view_get_user_content_manager(WEBKIT_WEB_VIEW(webview));
    if (!mgr) {
        return;
    }

    webkit_user_content_manager_register_script_message_handler_with_reply(
        mgr, kWebAuthnMessageHandlerName, nullptr);
    g_signal_connect(
        mgr,
        "script-message-with-reply-received::orionWebAuthn",
        G_CALLBACK(on_webauthn_message_received),
        webview);

    static const char* const kAllowList[] = {
        "https://*/*",
        "http://localhost/*",
        nullptr,
    };

    const std::string bridge_js = get_webauthn_bridge_script();
    WebKitUserScript* script = webkit_user_script_new(
        bridge_js.c_str(),
        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
        WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
        kAllowList,
        nullptr);
    webkit_user_content_manager_add_script(mgr, script);
    webkit_user_script_unref(script);
}

} // namespace orion::gtk

#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
