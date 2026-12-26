#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

#include "webauthn_helper.h"

#include "scripts/webauthn_scripts.h"
#include "platform/user_auth/user_auth.h"
#include "platform/webauthn_fido2.h"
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
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <sys/stat.h>
#include <thread>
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
base64url_encode_bytes(const std::vector<uint8_t>& raw)
{
    if (raw.empty()) {
        return "";
    }
    gchar* encoded = g_base64_encode(raw.data(), raw.size());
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
    return strip_b64_padding(std::move(out));
}

std::optional<std::vector<uint8_t>>
base64url_decode_bytes(const std::string& input)
{
    if (input.empty()) {
        return std::nullopt;
    }
    std::string b64 = input;
    for (char& ch : b64) {
        if (ch == '-') {
            ch = '+';
        } else if (ch == '_') {
            ch = '/';
        }
    }
    while (b64.size() % 4 != 0) {
        b64.push_back('=');
    }
    gsize out_len = 0;
    guchar* decoded = g_base64_decode(b64.c_str(), &out_len);
    if (!decoded) {
        return std::nullopt;
    }
    defer([decoded] { g_free(decoded); });
    return std::vector<uint8_t>(decoded, decoded + out_len);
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
    std::string user_verification = "preferred";
    std::string appid_extension;
    std::set<std::string> allow_credentials;
    std::vector<std::string> allow_credentials_ordered;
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
                std::string("{\"ok\":true,\"authenticatorAttachment\":\"platform\",\"usedAppId\":false,\"credentialId\":\"") +
                json_escape(assertion.credential_id) +
                "\",\"clientDataJSON\":\"" + json_escape(client_data_b64url) +
                "\",\"authenticatorData\":\"" + json_escape(assertion.authenticator_data) +
                "\",\"signature\":\"" + json_escape(assertion.signature) +
                "\",\"userHandle\":\"" + json_escape(assertion.user_handle) + "\"}";
            orion::log_info("WebAuthn: signed iCloud passkey assertion for rpId=%s origin=%s",
                            req->validated.rp_id.c_str(), req->validated.origin.c_str());
            req->finish_json(response_json);
        });
}

void
finish_fido2_assertion_item(
    std::shared_ptr<PendingGetRequest> req,
    const std::string& client_data_b64url,
    const orion::webauthn::Fido2AssertionItem& item)
{
    auto webview_ref = req->webview_weak.lock();
    if (!webview_ref) {
        req->finish_error("NotAllowedError", "Tab closed during security key sign-in.");
        return;
    }

    const char* current_uri_cstr = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(webview_ref.get()));
    const std::string current_uri = current_uri_cstr ? std::string(current_uri_cstr) : "";
    auto rechecked = webauthn_validate_origin_and_rp_id(current_uri, req->validated.rp_id);
    if (!rechecked || rechecked->origin != req->validated.origin) {
        req->finish_error("SecurityError", "Origin changed before security key confirmation.");
        return;
    }

    const std::string cred_id_b64   = base64url_encode_bytes(item.credential_id);
    const std::string auth_data_b64 = base64url_encode_bytes(item.authenticator_data);
    const std::string sig_b64       = base64url_encode_bytes(item.signature);
    const std::string user_b64      = base64url_encode_bytes(item.user_handle);

    const std::string response_json =
        std::string("{\"ok\":true,\"authenticatorAttachment\":\"cross-platform\",\"usedAppId\":") +
        (item.used_appid_extension ? "true" : "false") +
        ",\"credentialId\":\"" + json_escape(cred_id_b64) +
        "\",\"clientDataJSON\":\"" + json_escape(client_data_b64url) +
        "\",\"authenticatorData\":\"" + json_escape(auth_data_b64) +
        "\",\"signature\":\"" + json_escape(sig_b64) +
        "\",\"userHandle\":\"" + json_escape(user_b64) + "\"}";
    req->finish_json(response_json);
}

struct Fido2AccountPickerState {
    std::shared_ptr<PendingGetRequest> req;
    std::string client_data_b64url;
    std::vector<orion::webauthn::Fido2AssertionItem> assertions;
    std::vector<GtkCheckButton*> radios;
    bool handled = false;
};

void
present_fido2_account_picker(
    std::shared_ptr<PendingGetRequest> req,
    std::string client_data_b64url,
    std::vector<orion::webauthn::Fido2AssertionItem> assertions)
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

    AdwDialog* dialog = adw_alert_dialog_new(_("Choose Account"), nullptr);
    adw_alert_dialog_format_body(
        ADW_ALERT_DIALOG(dialog),
        _("Select an account on your security key to sign in to “%s”:"),
        req->validated.rp_id.c_str());

    GtkWidget* list_box = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list_box), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(list_box, "boxed-list");

    auto* state = new Fido2AccountPickerState{
        std::move(req),
        std::move(client_data_b64url),
        std::move(assertions),
        {},
        false,
    };

    GtkCheckButton* group_leader = nullptr;
    for (size_t i = 0; i < state->assertions.size(); ++i) {
        const auto& item = state->assertions[i];
        std::string title = !item.user_name.empty()
            ? item.user_name
            : (!item.user_display_name.empty() ? item.user_display_name : std::string(_("Passkey")));
        std::string subtitle = (!item.user_display_name.empty() && item.user_display_name != title)
            ? item.user_display_name
            : state->req->validated.rp_id;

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
        "signin", _("Sign In"),
        nullptr);
    adw_alert_dialog_set_response_appearance(
        ADW_ALERT_DIALOG(dialog), "signin", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "signin");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");

    g_signal_connect_data(
        dialog,
        "response",
        G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer user_data) {
            auto* st = static_cast<Fido2AccountPickerState*>(user_data);
            if (st->handled) {
                return;
            }
            st->handled = true;
            if (!response || std::string_view(response) != "signin") {
                st->req->finish_error("NotAllowedError", "The security key request was cancelled.");
                return;
            }
            size_t picked = 0;
            for (size_t i = 0; i < st->radios.size(); ++i) {
                if (gtk_check_button_get_active(st->radios[i])) {
                    picked = i;
                    break;
                }
            }
            if (picked < st->assertions.size()) {
                finish_fido2_assertion_item(st->req, st->client_data_b64url, st->assertions[picked]);
            } else {
                st->req->finish_error("NotAllowedError", "No account selected.");
            }
        }),
        state,
        [](gpointer user_data, GClosure*) {
            delete static_cast<Fido2AccountPickerState*>(user_data);
        },
        G_CONNECT_DEFAULT);

    adw_dialog_present(dialog, parent);
}

struct Fido2DialogState : std::enable_shared_from_this<Fido2DialogState> {
    std::shared_ptr<PendingGetRequest> req;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> in_flight{false};
    bool dialog_closed = false;
    bool finished = false;
    bool has_device = false;
    bool pin_mode = false;
    orion::webauthn::Fido2DeviceInfo device;

    AdwDialog* dialog = nullptr;
    GtkWidget* chip_box = nullptr;
    GtkWidget* chip_spinner = nullptr;
    GtkWidget* chip_label = nullptr;
    GtkWidget* pin_entry = nullptr;
    GtkWidget* error_label = nullptr;
    GtkWidget* continue_btn = nullptr;
    GtkWidget* cancel_btn = nullptr;

    void set_status(const std::string& text, bool active, bool spinning)
    {
        if (dialog_closed || !chip_label || !chip_box || !chip_spinner) {
            return;
        }
        gtk_label_set_text(GTK_LABEL(chip_label), text.c_str());
        if (active) {
            gtk_widget_add_css_class(chip_box, "orion-auth-chip-active");
        } else {
            gtk_widget_remove_css_class(chip_box, "orion-auth-chip-active");
        }
        gtk_widget_set_visible(chip_spinner, spinning ? TRUE : FALSE);
        if (spinning) {
            gtk_spinner_start(GTK_SPINNER(chip_spinner));
        } else {
            gtk_spinner_stop(GTK_SPINNER(chip_spinner));
        }
    }

    void set_error(const std::string& text)
    {
        if (dialog_closed || !error_label) {
            return;
        }
        if (text.empty()) {
            gtk_label_set_text(GTK_LABEL(error_label), "");
            gtk_widget_set_visible(error_label, FALSE);
        } else {
            gtk_label_set_text(GTK_LABEL(error_label), text.c_str());
            gtk_widget_set_visible(error_label, TRUE);
        }
    }

    void show_pin_prompt(bool focus_entry)
    {
        if (dialog_closed || !pin_entry || !continue_btn) {
            return;
        }
        pin_mode = true;
        gtk_widget_set_visible(pin_entry, TRUE);
        gtk_widget_set_sensitive(pin_entry, TRUE);
        gtk_widget_set_visible(continue_btn, TRUE);
        gtk_widget_set_sensitive(continue_btn, TRUE);
        gtk_button_set_label(GTK_BUTTON(continue_btn), _("Continue"));
        if (focus_entry) {
            gtk_widget_grab_focus(pin_entry);
        }
    }

    void close_dialog()
    {
        if (!dialog_closed && dialog) {
            dialog_closed = true;
            adw_dialog_force_close(dialog);
        }
    }
};

void
run_fido2_on_main(std::shared_ptr<Fido2DialogState> state, std::function<void(const std::shared_ptr<Fido2DialogState>&)> fn)
{
    struct IdlePack {
        std::shared_ptr<Fido2DialogState> state;
        std::function<void(const std::shared_ptr<Fido2DialogState>&)> fn;
    };
    auto* pack = new IdlePack{std::move(state), std::move(fn)};
    g_idle_add_full(
        G_PRIORITY_DEFAULT_IDLE,
        [](gpointer data) -> gboolean {
            auto* p = static_cast<IdlePack*>(data);
            p->fn(p->state);
            return G_SOURCE_REMOVE;
        },
        pack,
        [](gpointer data) {
            delete static_cast<IdlePack*>(data);
        });
}

void start_fido2_assertion(const std::shared_ptr<Fido2DialogState>& state, const std::string& pin);

void
start_fido2_discovery(const std::shared_ptr<Fido2DialogState>& state)
{
    if (state->cancelled.load() || state->dialog_closed || state->finished) {
        return;
    }

    state->set_error("");
    state->set_status(_("Insert your security key…"), false, true);

    std::thread([state]() {
        std::vector<orion::webauthn::Fido2DeviceInfo> found;
        while (!state->cancelled.load()) {
            found = orion::webauthn::discover_fido2_devices();
            if (!found.empty()) {
                break;
            }
            for (int i = 0; i < 7 && !state->cancelled.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        if (state->cancelled.load() || found.empty()) {
            return;
        }
        auto chosen = found.front();
        run_fido2_on_main(state, [chosen = std::move(chosen)](const std::shared_ptr<Fido2DialogState>& st) {
            if (st->dialog_closed || st->finished || st->cancelled.load()) {
                return;
            }
            st->device = chosen;
            st->has_device = true;

            const bool need_pin_upfront =
                st->device.supports_cbor &&
                st->device.client_pin_set &&
                (st->req->user_verification == "required" ||
                 st->req->allow_credentials_ordered.empty() ||
                 st->device.always_uv);

            if (need_pin_upfront) {
                st->set_status(
                    st->device.product_name + " — " + std::string(_("PIN required")),
                    false,
                    false);
                st->show_pin_prompt(true);
            } else {
                start_fido2_assertion(st, "");
            }
        });
    }).detach();
}

void
start_fido2_assertion(const std::shared_ptr<Fido2DialogState>& state, const std::string& pin)
{
    if (state->dialog_closed || state->finished || state->cancelled.load() || state->in_flight.load()) {
        return;
    }
    if (!state->has_device) {
        start_fido2_discovery(state);
        return;
    }

    state->in_flight.store(true);
    state->set_error("");
    if (state->pin_entry) {
        gtk_widget_set_sensitive(state->pin_entry, FALSE);
    }
    if (state->continue_btn) {
        gtk_widget_set_sensitive(state->continue_btn, FALSE);
    }
    state->set_status(
        std::string(_("Touch ")) + state->device.product_name + std::string(_(" to sign in…")),
        true,
        true);

    const std::string client_data_json =
        webauthn_build_client_data_json(state->req->challenge_b64url, state->req->validated.origin);
    const std::string client_data_b64url = webauthn_base64url_encode(client_data_json);

    orion::webauthn::Fido2AssertionRequest fido_req;
    fido_req.rp_id = state->req->validated.rp_id;
    fido_req.appid_extension = state->req->appid_extension;
    fido_req.client_data_json_bytes.assign(client_data_json.begin(), client_data_json.end());
    fido_req.user_verification = state->req->user_verification;
    fido_req.pin = pin;
    for (const auto& cred_b64 : state->req->allow_credentials_ordered) {
        auto decoded = base64url_decode_bytes(cred_b64);
        if (decoded && !decoded->empty()) {
            fido_req.allow_credentials.push_back(std::move(*decoded));
        }
    }

    const std::string hidraw_path = state->device.hidraw_path;
    std::thread([state, hidraw_path, fido_req = std::move(fido_req), client_data_b64url]() mutable {
        auto result = orion::webauthn::perform_fido2_get_assertion(
            hidraw_path,
            fido_req,
            state->cancelled,
            [state](const std::string& status_msg) {
                run_fido2_on_main(state, [status_msg](const std::shared_ptr<Fido2DialogState>& st) {
                    if (!st->dialog_closed && !st->finished) {
                        st->set_status(status_msg, true, true);
                    }
                });
            });

        run_fido2_on_main(
            state,
            [result = std::move(result), client_data_b64url](const std::shared_ptr<Fido2DialogState>& st) mutable {
                st->in_flight.store(false);
                if (st->dialog_closed || st->finished) {
                    return;
                }

                using orion::webauthn::Fido2Status;
                switch (result.status) {
                    case Fido2Status::Ok: {
                        st->finished = true;
                        st->close_dialog();
                        if (result.assertions.size() == 1) {
                            finish_fido2_assertion_item(st->req, client_data_b64url, result.assertions.front());
                        } else if (result.assertions.size() > 1) {
                            present_fido2_account_picker(
                                st->req,
                                client_data_b64url,
                                std::move(result.assertions));
                        } else {
                            st->req->finish_error("NotAllowedError", "Security key returned no assertion.");
                        }
                        break;
                    }
                    case Fido2Status::Cancelled: {
                        st->finished = true;
                        st->close_dialog();
                        st->req->finish_error("NotAllowedError", "The security key request was cancelled.");
                        break;
                    }
                    case Fido2Status::PinRequired: {
                        st->set_status(
                            st->device.product_name + " — " + std::string(_("PIN required")),
                            false,
                            false);
                        st->show_pin_prompt(true);
                        break;
                    }
                    case Fido2Status::PinInvalid: {
                        std::string err = _("Incorrect security key PIN.");
                        if (result.pin_retries_left > 0) {
                            err += " (" + std::to_string(result.pin_retries_left) + " " +
                                   std::string(result.pin_retries_left == 1 ? _("attempt remaining") : _("attempts remaining")) +
                                   ")";
                        }
                        st->set_status(st->device.product_name, false, false);
                        st->set_error(err);
                        if (st->pin_entry) {
                            gtk_editable_set_text(GTK_EDITABLE(st->pin_entry), "");
                        }
                        st->show_pin_prompt(true);
                        break;
                    }
                    case Fido2Status::PinAuthBlocked:
                    case Fido2Status::PinBlocked: {
                        st->set_status(st->device.product_name, false, false);
                        st->set_error(result.error_message.empty()
                            ? std::string(_("Security key PIN is locked."))
                            : result.error_message);
                        if (st->pin_entry) {
                            gtk_widget_set_sensitive(st->pin_entry, TRUE);
                        }
                        if (st->continue_btn) {
                            gtk_widget_set_visible(st->continue_btn, TRUE);
                            gtk_widget_set_sensitive(st->continue_btn, TRUE);
                            gtk_button_set_label(GTK_BUTTON(st->continue_btn), _("Try Again"));
                        }
                        break;
                    }
                    case Fido2Status::NoCredentials: {
                        st->set_status(st->device.product_name, false, false);
                        st->set_error(_("No matching passkey or security key credential found on this key."));
                        if (st->pin_entry && st->pin_mode) {
                            gtk_widget_set_sensitive(st->pin_entry, TRUE);
                        }
                        if (st->continue_btn) {
                            gtk_widget_set_visible(st->continue_btn, TRUE);
                            gtk_widget_set_sensitive(st->continue_btn, TRUE);
                            gtk_button_set_label(GTK_BUTTON(st->continue_btn), _("Try Again"));
                        }
                        break;
                    }
                    case Fido2Status::CredentialExcluded:
                    case Fido2Status::UnsupportedAlgorithm:
                    case Fido2Status::NoDevice:
                    case Fido2Status::Error: {
                        st->has_device = false;
                        st->set_status(_("Security key error"), false, false);
                        st->set_error(result.error_message.empty()
                            ? std::string(_("Failed to communicate with security key."))
                            : result.error_message);
                        if (st->continue_btn) {
                            gtk_widget_set_visible(st->continue_btn, TRUE);
                            gtk_widget_set_sensitive(st->continue_btn, TRUE);
                            gtk_button_set_label(GTK_BUTTON(st->continue_btn), _("Try Again"));
                        }
                        break;
                    }
                }
            });
    }).detach();
}

void
present_fido2_hardware_key_dialog(std::shared_ptr<PendingGetRequest> req)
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

    auto state = std::make_shared<Fido2DialogState>();
    state->req = std::move(req);

    AdwDialog* dialog = adw_dialog_new();
    adw_dialog_set_title(dialog, _("Sign in with Security Key"));
    adw_dialog_set_content_width(dialog, 372);
    adw_dialog_set_can_close(dialog, TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(dialog), "orion-auth-dialog");
    state->dialog = dialog;

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(root, 22);
    gtk_widget_set_margin_bottom(root, 18);
    gtk_widget_set_margin_start(root, 22);
    gtk_widget_set_margin_end(root, 22);

    GtkWidget* icon = gtk_image_new_from_icon_name("security-high-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 32);
    gtk_widget_set_halign(icon, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(icon, "orion-auth-icon");
    gtk_box_append(GTK_BOX(root), icon);

    GtkWidget* title_lbl = gtk_label_new(_("Sign in with Security Key"));
    gtk_widget_set_halign(title_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(title_lbl, "orion-auth-title");
    gtk_box_append(GTK_BOX(root), title_lbl);

    GtkWidget* sub_lbl = gtk_label_new(state->req->validated.rp_id.c_str());
    gtk_widget_set_halign(sub_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(sub_lbl), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_add_css_class(sub_lbl, "orion-auth-subtitle");
    gtk_box_append(GTK_BOX(root), sub_lbl);

    GtkWidget* chip_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(chip_box, GTK_ALIGN_FILL);
    gtk_widget_add_css_class(chip_box, "orion-auth-chip");

    GtkWidget* chip_spinner = gtk_spinner_new();
    gtk_widget_set_size_request(chip_spinner, 14, 14);
    gtk_box_append(GTK_BOX(chip_box), chip_spinner);

    GtkWidget* chip_label = gtk_label_new(_("Checking for security key…"));
    gtk_label_set_wrap(GTK_LABEL(chip_label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(chip_label), 0.0f);
    gtk_widget_set_hexpand(chip_label, TRUE);
    gtk_box_append(GTK_BOX(chip_box), chip_label);
    gtk_box_append(GTK_BOX(root), chip_box);

    state->chip_box = chip_box;
    state->chip_spinner = chip_spinner;
    state->chip_label = chip_label;

    GtkWidget* pin_entry = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(pin_entry), TRUE);
    gtk_widget_add_css_class(pin_entry, "orion-auth-entry");
    g_object_set(pin_entry, "placeholder-text", _("Enter security key PIN"), nullptr);
    gtk_widget_set_visible(pin_entry, FALSE);
    gtk_box_append(GTK_BOX(root), pin_entry);
    state->pin_entry = pin_entry;

    GtkWidget* error_label = gtk_label_new("");
    gtk_label_set_wrap(GTK_LABEL(error_label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(error_label), 0.0f);
    gtk_widget_add_css_class(error_label, "orion-auth-error");
    gtk_widget_set_visible(error_label, FALSE);
    gtk_box_append(GTK_BOX(root), error_label);
    state->error_label = error_label;

    GtkWidget* btn_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(btn_box, GTK_ALIGN_END);
    gtk_widget_set_margin_top(btn_box, 4);

    GtkWidget* cancel_btn = gtk_button_new_with_label(_("Cancel"));
    gtk_box_append(GTK_BOX(btn_box), cancel_btn);
    state->cancel_btn = cancel_btn;

    GtkWidget* continue_btn = gtk_button_new_with_label(_("Continue"));
    gtk_widget_add_css_class(continue_btn, "suggested-action");
    gtk_widget_set_visible(continue_btn, FALSE);
    gtk_box_append(GTK_BOX(btn_box), continue_btn);
    state->continue_btn = continue_btn;

    gtk_box_append(GTK_BOX(root), btn_box);
    adw_dialog_set_child(dialog, root);

    auto* submit_holder1 = new std::shared_ptr<Fido2DialogState>(state);
    g_signal_connect_data(
        continue_btn,
        "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto& st = *static_cast<std::shared_ptr<Fido2DialogState>*>(data);
            if (st->dialog_closed || st->finished || st->in_flight.load()) {
                return;
            }
            if (!st->has_device) {
                start_fido2_discovery(st);
                return;
            }
            std::string pin;
            if (st->pin_entry && gtk_widget_get_visible(st->pin_entry)) {
                const char* txt = gtk_editable_get_text(GTK_EDITABLE(st->pin_entry));
                pin = txt ? std::string(txt) : std::string();
                if (pin.empty() && st->pin_mode) {
                    st->set_error(_("Please enter your security key PIN."));
                    gtk_widget_grab_focus(st->pin_entry);
                    return;
                }
            }
            start_fido2_assertion(st, pin);
        }),
        submit_holder1,
        [](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<Fido2DialogState>*>(data); },
        G_CONNECT_DEFAULT);

    auto* submit_holder2 = new std::shared_ptr<Fido2DialogState>(state);
    g_signal_connect_data(
        pin_entry,
        "activate",
        G_CALLBACK(+[](GtkPasswordEntry*, gpointer data) {
            auto& st = *static_cast<std::shared_ptr<Fido2DialogState>*>(data);
            if (st->continue_btn && gtk_widget_get_sensitive(st->continue_btn)) {
                g_signal_emit_by_name(st->continue_btn, "clicked");
            }
        }),
        submit_holder2,
        [](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<Fido2DialogState>*>(data); },
        G_CONNECT_DEFAULT);

    auto* cancel_holder = new std::shared_ptr<Fido2DialogState>(state);
    g_signal_connect_data(
        cancel_btn,
        "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto& st = *static_cast<std::shared_ptr<Fido2DialogState>*>(data);
            st->cancelled.store(true);
            st->close_dialog();
            if (!st->finished) {
                st->finished = true;
                st->req->finish_error("NotAllowedError", "The security key request was cancelled.");
            }
        }),
        cancel_holder,
        [](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<Fido2DialogState>*>(data); },
        G_CONNECT_DEFAULT);

    auto* closed_holder = new std::shared_ptr<Fido2DialogState>(state);
    g_signal_connect_data(
        dialog,
        "closed",
        G_CALLBACK(+[](AdwDialog*, gpointer data) {
            auto& st = *static_cast<std::shared_ptr<Fido2DialogState>*>(data);
            st->dialog_closed = true;
            st->dialog = nullptr;
            st->chip_box = nullptr;
            st->chip_spinner = nullptr;
            st->chip_label = nullptr;
            st->pin_entry = nullptr;
            st->error_label = nullptr;
            st->continue_btn = nullptr;
            st->cancel_btn = nullptr;
            st->cancelled.store(true);
            if (!st->finished) {
                st->finished = true;
                st->req->finish_error("NotAllowedError", "The security key request was cancelled.");
            }
        }),
        closed_holder,
        [](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<Fido2DialogState>*>(data); },
        G_CONNECT_DEFAULT);

    adw_dialog_present(dialog, parent);
    start_fido2_discovery(state);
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
    const bool has_hw_key = !orion::webauthn::discover_fido2_devices().empty();
    if (has_hw_key) {
        adw_alert_dialog_add_responses(
            ADW_ALERT_DIALOG(dialog),
            "cancel", _("Cancel"),
            "security_key", _("Security Key"),
            "signin", _("Continue"),
            nullptr);
    } else {
        adw_alert_dialog_add_responses(
            ADW_ALERT_DIALOG(dialog),
            "cancel", _("Cancel"),
            "signin", _("Continue"),
            nullptr);
    }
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
            if (response && std::string_view(response) == "security_key") {
                present_fido2_hardware_key_dialog(st->req);
                return;
            }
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

// ============================================================================
// FIDO2 Security Key Registration (navigator.credentials.create)
// ============================================================================

struct PendingCreateRequest {
    orion::gtk::WeakRefWrapper webview_weak;
    WebKitScriptMessageReply* reply = nullptr;
    WebAuthnValidatedOrigin validated;
    std::string rp_name;
    std::string challenge_b64url;
    std::vector<uint8_t> user_id;
    std::string user_name;
    std::string user_display_name;
    std::vector<int64_t> pub_key_cred_params;
    std::vector<std::vector<uint8_t>> exclude_credentials;
    std::string resident_key = "discouraged";
    std::string user_verification = "preferred";
    std::string attestation = "none";
    bool finished = false;

    PendingCreateRequest(OrionWebkitWebview* webview, WebKitScriptMessageReply* r)
        : webview_weak(webview), reply(webkit_script_message_reply_ref(r)) {}

    ~PendingCreateRequest()
    {
        if (reply) {
            if (!finished) {
                reply_with_error(reply, "NotAllowedError", "The operation was cancelled.");
            }
            webkit_script_message_reply_unref(reply);
            reply = nullptr;
        }
    }

    void finish_json(const std::string& json)
    {
        if (finished || !reply) return;
        finished = true;
        reply_with_json(reply, json);
    }

    void finish_error(const std::string& error_name, const std::string& error_message)
    {
        if (finished || !reply) return;
        finished = true;
        reply_with_error(reply, error_name, error_message);
    }
};

std::string
webauthn_build_create_client_data_json(
    const std::string& challenge_b64url,
    const std::string& origin)
{
    return std::string("{\"type\":\"webauthn.create\",\"challenge\":\"") +
           json_escape(challenge_b64url) +
           "\",\"origin\":\"" + json_escape(origin) +
           "\",\"crossOrigin\":false}";
}

struct Fido2CreateDialogState {
    std::shared_ptr<PendingCreateRequest> req;
    std::atomic<bool> cancelled {false};
    std::atomic<bool> in_flight {false};
    bool dialog_closed = false;
    bool finished = false;
    bool has_device = false;
    bool pin_mode = false;
    orion::webauthn::Fido2DeviceInfo device;

    AdwDialog* dialog = nullptr;
    GtkWidget* chip_box = nullptr;
    GtkWidget* chip_spinner = nullptr;
    GtkWidget* chip_label = nullptr;
    GtkWidget* pin_entry = nullptr;
    GtkWidget* error_label = nullptr;
    GtkWidget* continue_btn = nullptr;
    GtkWidget* cancel_btn = nullptr;

    void set_status(const std::string& text, bool active_accent, bool spinning)
    {
        if (dialog_closed || !chip_label || !chip_box || !chip_spinner) {
            return;
        }
        gtk_label_set_text(GTK_LABEL(chip_label), text.c_str());
        if (active_accent) {
            gtk_widget_add_css_class(chip_box, "orion-auth-chip-active");
        } else {
            gtk_widget_remove_css_class(chip_box, "orion-auth-chip-active");
        }
        gtk_widget_set_visible(chip_spinner, spinning ? TRUE : FALSE);
        if (spinning) {
            gtk_spinner_start(GTK_SPINNER(chip_spinner));
        } else {
            gtk_spinner_stop(GTK_SPINNER(chip_spinner));
        }
    }

    void set_error(const std::string& text)
    {
        if (dialog_closed || !error_label) {
            return;
        }
        if (text.empty()) {
            gtk_label_set_text(GTK_LABEL(error_label), "");
            gtk_widget_set_visible(error_label, FALSE);
        } else {
            gtk_label_set_text(GTK_LABEL(error_label), text.c_str());
            gtk_widget_set_visible(error_label, TRUE);
        }
    }

    void show_pin_prompt(bool focus_entry)
    {
        if (dialog_closed || !pin_entry || !continue_btn) {
            return;
        }
        pin_mode = true;
        gtk_widget_set_visible(pin_entry, TRUE);
        gtk_widget_set_sensitive(pin_entry, TRUE);
        gtk_widget_set_visible(continue_btn, TRUE);
        gtk_widget_set_sensitive(continue_btn, TRUE);
        gtk_button_set_label(GTK_BUTTON(continue_btn), _("Continue"));
        if (focus_entry) {
            gtk_widget_grab_focus(pin_entry);
        }
    }

    void close_dialog()
    {
        if (!dialog_closed && dialog) {
            dialog_closed = true;
            adw_dialog_force_close(dialog);
        }
    }
};

void
run_fido2_create_on_main(
    std::shared_ptr<Fido2CreateDialogState> state,
    std::function<void(const std::shared_ptr<Fido2CreateDialogState>&)> fn)
{
    struct IdlePack {
        std::shared_ptr<Fido2CreateDialogState> state;
        std::function<void(const std::shared_ptr<Fido2CreateDialogState>&)> fn;
    };
    auto* pack = new IdlePack{std::move(state), std::move(fn)};
    g_idle_add_full(
        G_PRIORITY_DEFAULT_IDLE,
        [](gpointer data) -> gboolean {
            auto* p = static_cast<IdlePack*>(data);
            p->fn(p->state);
            return G_SOURCE_REMOVE;
        },
        pack,
        [](gpointer data) {
            delete static_cast<IdlePack*>(data);
        });
}

void start_fido2_make_credential(const std::shared_ptr<Fido2CreateDialogState>& state, const std::string& pin);

void
start_fido2_create_discovery(const std::shared_ptr<Fido2CreateDialogState>& state)
{
    if (state->cancelled.load() || state->dialog_closed || state->finished) {
        return;
    }

    state->set_error("");
    state->set_status(_("Insert your security key…"), false, true);

    std::thread([state]() {
        std::vector<orion::webauthn::Fido2DeviceInfo> found;
        while (!state->cancelled.load()) {
            found = orion::webauthn::discover_fido2_devices();
            if (!found.empty()) {
                break;
            }
            for (int i = 0; i < 7 && !state->cancelled.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        if (state->cancelled.load() || found.empty()) {
            return;
        }
        auto chosen = found.front();
        run_fido2_create_on_main(state, [chosen = std::move(chosen)](const std::shared_ptr<Fido2CreateDialogState>& st) {
            if (st->dialog_closed || st->finished || st->cancelled.load()) {
                return;
            }
            st->device = chosen;
            st->has_device = true;

            const bool need_pin_upfront =
                st->device.supports_cbor &&
                st->device.client_pin_set &&
                (st->req->user_verification == "required" ||
                 st->req->resident_key == "required" ||
                 st->req->resident_key == "preferred" ||
                 st->device.always_uv);

            if (need_pin_upfront) {
                st->set_status(
                    st->device.product_name + " — " + std::string(_("PIN required")),
                    false,
                    false);
                st->show_pin_prompt(true);
            } else {
                start_fido2_make_credential(st, "");
            }
        });
    }).detach();
}

void
start_fido2_make_credential(const std::shared_ptr<Fido2CreateDialogState>& state, const std::string& pin)
{
    if (state->dialog_closed || state->finished || state->cancelled.load() || state->in_flight.load()) {
        return;
    }
    if (!state->has_device) {
        start_fido2_create_discovery(state);
        return;
    }

    state->in_flight.store(true);
    state->set_error("");
    if (state->pin_entry) {
        gtk_widget_set_sensitive(state->pin_entry, FALSE);
    }
    if (state->continue_btn) {
        gtk_widget_set_sensitive(state->continue_btn, FALSE);
    }
    state->set_status(
        std::string(_("Touch ")) + state->device.product_name + std::string(_(" to register…")),
        true,
        true);

    const std::string client_data_json =
        webauthn_build_create_client_data_json(state->req->challenge_b64url, state->req->validated.origin);
    const std::string client_data_b64url = webauthn_base64url_encode(client_data_json);

    orion::webauthn::Fido2MakeCredentialRequest fido_req;
    fido_req.rp_id = state->req->validated.rp_id;
    fido_req.rp_name = state->req->rp_name;
    fido_req.user_id = state->req->user_id;
    fido_req.user_name = state->req->user_name;
    fido_req.user_display_name = state->req->user_display_name;
    fido_req.client_data_json_bytes.assign(client_data_json.begin(), client_data_json.end());
    fido_req.pub_key_cred_params = state->req->pub_key_cred_params;
    fido_req.exclude_credentials = state->req->exclude_credentials;
    fido_req.resident_key = state->req->resident_key;
    fido_req.user_verification = state->req->user_verification;
    fido_req.attestation = state->req->attestation;
    fido_req.pin = pin;

    const std::string hidraw_path = state->device.hidraw_path;
    std::thread([state, hidraw_path, fido_req = std::move(fido_req), client_data_b64url]() mutable {
        auto result = orion::webauthn::perform_fido2_make_credential(
            hidraw_path,
            fido_req,
            state->cancelled,
            [state](const std::string& status_msg) {
                run_fido2_create_on_main(state, [status_msg](const std::shared_ptr<Fido2CreateDialogState>& st) {
                    if (!st->dialog_closed && !st->finished) {
                        st->set_status(status_msg, true, true);
                    }
                });
            });

        run_fido2_create_on_main(
            state,
            [result = std::move(result), client_data_b64url](const std::shared_ptr<Fido2CreateDialogState>& st) mutable {
                st->in_flight.store(false);
                if (st->dialog_closed || st->finished) {
                    return;
                }

                using orion::webauthn::Fido2Status;
                switch (result.status) {
                    case Fido2Status::Ok: {
                        st->finished = true;
                        st->close_dialog();

                        const std::string cred_id_b64 = base64url_encode_bytes(result.credential_id);
                        const std::string att_obj_b64 = base64url_encode_bytes(result.attestation_object);
                        const std::string auth_data_b64 = base64url_encode_bytes(result.authenticator_data);
                        const std::string pub_key_b64 = base64url_encode_bytes(result.public_key_spki);

                        std::string transports_json = "[";
                        for (size_t i = 0; i < result.transports.size(); ++i) {
                            if (i > 0) transports_json.push_back(',');
                            transports_json += "\"" + json_escape(result.transports[i]) + "\"";
                        }
                        transports_json.push_back(']');

                        std::string json =
                            std::string("{\"ok\":true") +
                            ",\"credentialId\":\"" + json_escape(cred_id_b64) + "\"" +
                            ",\"clientDataJSON\":\"" + json_escape(client_data_b64url) + "\"" +
                            ",\"attestationObject\":\"" + json_escape(att_obj_b64) + "\"" +
                            ",\"authenticatorData\":\"" + json_escape(auth_data_b64) + "\"" +
                            ",\"publicKey\":\"" + json_escape(pub_key_b64) + "\"" +
                            ",\"publicKeyAlgorithm\":" + std::to_string(result.public_key_algorithm) +
                            ",\"transports\":" + transports_json +
                            ",\"residentKey\":" + (result.resident_key_created ? "true" : "false") +
                            ",\"authenticatorAttachment\":\"cross-platform\"}";
                        st->req->finish_json(json);
                        break;
                    }
                    case Fido2Status::Cancelled: {
                        st->finished = true;
                        st->close_dialog();
                        st->req->finish_error("NotAllowedError", "The security key registration was cancelled.");
                        break;
                    }
                    case Fido2Status::CredentialExcluded: {
                        st->finished = true;
                        st->close_dialog();
                        st->req->finish_error(
                            "InvalidStateError",
                            result.error_message.empty()
                                ? "This security key is already registered."
                                : result.error_message);
                        break;
                    }
                    case Fido2Status::UnsupportedAlgorithm: {
                        st->finished = true;
                        st->close_dialog();
                        st->req->finish_error(
                            "NotSupportedError",
                            result.error_message.empty()
                                ? "Requested credential algorithms are not supported by this security key."
                                : result.error_message);
                        break;
                    }
                    case Fido2Status::PinRequired: {
                        st->set_status(
                            st->device.product_name + " — " + std::string(_("PIN required")),
                            false,
                            false);
                        st->show_pin_prompt(true);
                        break;
                    }
                    case Fido2Status::PinInvalid: {
                        std::string err = _("Incorrect security key PIN.");
                        if (result.pin_retries_left > 0) {
                            err += " (" + std::to_string(result.pin_retries_left) + " " +
                                   std::string(result.pin_retries_left == 1 ? _("attempt remaining") : _("attempts remaining")) +
                                   ")";
                        }
                        st->set_status(st->device.product_name, false, false);
                        st->set_error(err);
                        if (st->pin_entry) {
                            gtk_editable_set_text(GTK_EDITABLE(st->pin_entry), "");
                        }
                        st->show_pin_prompt(true);
                        break;
                    }
                    case Fido2Status::PinAuthBlocked:
                    case Fido2Status::PinBlocked: {
                        st->set_status(st->device.product_name, false, false);
                        st->set_error(result.error_message.empty()
                            ? std::string(_("Security key PIN is locked."))
                            : result.error_message);
                        if (st->pin_entry) {
                            gtk_widget_set_sensitive(st->pin_entry, TRUE);
                        }
                        if (st->continue_btn) {
                            gtk_widget_set_visible(st->continue_btn, TRUE);
                            gtk_widget_set_sensitive(st->continue_btn, TRUE);
                            gtk_button_set_label(GTK_BUTTON(st->continue_btn), _("Try Again"));
                        }
                        break;
                    }
                    case Fido2Status::NoCredentials:
                    case Fido2Status::NoDevice:
                    case Fido2Status::Error: {
                        st->has_device = false;
                        st->set_status(_("Security key error"), false, false);
                        st->set_error(result.error_message.empty()
                            ? std::string(_("Failed to communicate with security key."))
                            : result.error_message);
                        if (st->continue_btn) {
                            gtk_widget_set_visible(st->continue_btn, TRUE);
                            gtk_widget_set_sensitive(st->continue_btn, TRUE);
                            gtk_button_set_label(GTK_BUTTON(st->continue_btn), _("Try Again"));
                        }
                        break;
                    }
                }
            });
    }).detach();
}

void
present_fido2_create_dialog(std::shared_ptr<PendingCreateRequest> req)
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

    auto state = std::make_shared<Fido2CreateDialogState>();
    state->req = std::move(req);

    AdwDialog* dialog = adw_dialog_new();
    adw_dialog_set_title(dialog, _("Register Security Key"));
    adw_dialog_set_content_width(dialog, 372);
    adw_dialog_set_can_close(dialog, TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(dialog), "orion-auth-dialog");
    state->dialog = dialog;

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(root, 22);
    gtk_widget_set_margin_bottom(root, 18);
    gtk_widget_set_margin_start(root, 22);
    gtk_widget_set_margin_end(root, 22);

    GtkWidget* icon = gtk_image_new_from_icon_name("security-high-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 32);
    gtk_widget_set_halign(icon, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(icon, "orion-auth-icon");
    gtk_box_append(GTK_BOX(root), icon);

    GtkWidget* title_lbl = gtk_label_new(_("Register Security Key"));
    gtk_widget_set_halign(title_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(title_lbl, "orion-auth-title");
    gtk_box_append(GTK_BOX(root), title_lbl);

    std::string subtitle = state->req->validated.rp_id;
    const std::string& acct = !state->req->user_name.empty()
        ? state->req->user_name
        : state->req->user_display_name;
    if (!acct.empty()) {
        subtitle += " — " + acct;
    }
    GtkWidget* sub_lbl = gtk_label_new(subtitle.c_str());
    gtk_widget_set_halign(sub_lbl, GTK_ALIGN_CENTER);
    gtk_label_set_ellipsize(GTK_LABEL(sub_lbl), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_add_css_class(sub_lbl, "orion-auth-subtitle");
    gtk_box_append(GTK_BOX(root), sub_lbl);

    GtkWidget* chip_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(chip_box, GTK_ALIGN_FILL);
    gtk_widget_add_css_class(chip_box, "orion-auth-chip");

    GtkWidget* chip_spinner = gtk_spinner_new();
    gtk_widget_set_size_request(chip_spinner, 14, 14);
    gtk_box_append(GTK_BOX(chip_box), chip_spinner);

    GtkWidget* chip_label = gtk_label_new(_("Checking for security key…"));
    gtk_label_set_wrap(GTK_LABEL(chip_label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(chip_label), 0.0f);
    gtk_widget_set_hexpand(chip_label, TRUE);
    gtk_box_append(GTK_BOX(chip_box), chip_label);
    gtk_box_append(GTK_BOX(root), chip_box);

    state->chip_box = chip_box;
    state->chip_spinner = chip_spinner;
    state->chip_label = chip_label;

    GtkWidget* pin_entry = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(pin_entry), TRUE);
    gtk_widget_add_css_class(pin_entry, "orion-auth-entry");
    g_object_set(pin_entry, "placeholder-text", _("Enter security key PIN"), nullptr);
    gtk_widget_set_visible(pin_entry, FALSE);
    gtk_box_append(GTK_BOX(root), pin_entry);
    state->pin_entry = pin_entry;

    GtkWidget* error_label = gtk_label_new("");
    gtk_label_set_wrap(GTK_LABEL(error_label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(error_label), 0.0f);
    gtk_widget_add_css_class(error_label, "orion-auth-error");
    gtk_widget_set_visible(error_label, FALSE);
    gtk_box_append(GTK_BOX(root), error_label);
    state->error_label = error_label;

    GtkWidget* btn_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(btn_box, GTK_ALIGN_END);
    gtk_widget_set_margin_top(btn_box, 4);

    GtkWidget* cancel_btn = gtk_button_new_with_label(_("Cancel"));
    gtk_box_append(GTK_BOX(btn_box), cancel_btn);
    state->cancel_btn = cancel_btn;

    GtkWidget* continue_btn = gtk_button_new_with_label(_("Continue"));
    gtk_widget_add_css_class(continue_btn, "suggested-action");
    gtk_widget_set_visible(continue_btn, FALSE);
    gtk_box_append(GTK_BOX(btn_box), continue_btn);
    state->continue_btn = continue_btn;

    gtk_box_append(GTK_BOX(root), btn_box);
    adw_dialog_set_child(dialog, root);

    auto* submit_holder1 = new std::shared_ptr<Fido2CreateDialogState>(state);
    g_signal_connect_data(
        continue_btn,
        "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto& st = *static_cast<std::shared_ptr<Fido2CreateDialogState>*>(data);
            if (st->dialog_closed || st->finished || st->in_flight.load()) {
                return;
            }
            if (!st->has_device) {
                start_fido2_create_discovery(st);
                return;
            }
            std::string pin;
            if (st->pin_entry && gtk_widget_get_visible(st->pin_entry)) {
                const char* txt = gtk_editable_get_text(GTK_EDITABLE(st->pin_entry));
                pin = txt ? std::string(txt) : std::string();
                if (pin.empty() && st->pin_mode) {
                    st->set_error(_("Please enter your security key PIN."));
                    gtk_widget_grab_focus(st->pin_entry);
                    return;
                }
            }
            start_fido2_make_credential(st, pin);
        }),
        submit_holder1,
        [](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<Fido2CreateDialogState>*>(data); },
        G_CONNECT_DEFAULT);

    auto* submit_holder2 = new std::shared_ptr<Fido2CreateDialogState>(state);
    g_signal_connect_data(
        pin_entry,
        "activate",
        G_CALLBACK(+[](GtkPasswordEntry*, gpointer data) {
            auto& st = *static_cast<std::shared_ptr<Fido2CreateDialogState>*>(data);
            if (st->continue_btn && gtk_widget_get_sensitive(st->continue_btn)) {
                g_signal_emit_by_name(st->continue_btn, "clicked");
            }
        }),
        submit_holder2,
        [](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<Fido2CreateDialogState>*>(data); },
        G_CONNECT_DEFAULT);

    auto* cancel_holder = new std::shared_ptr<Fido2CreateDialogState>(state);
    g_signal_connect_data(
        cancel_btn,
        "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto& st = *static_cast<std::shared_ptr<Fido2CreateDialogState>*>(data);
            st->cancelled.store(true);
            st->close_dialog();
            if (!st->finished) {
                st->finished = true;
                st->req->finish_error("NotAllowedError", "The security key registration was cancelled.");
            }
        }),
        cancel_holder,
        [](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<Fido2CreateDialogState>*>(data); },
        G_CONNECT_DEFAULT);

    auto* closed_holder = new std::shared_ptr<Fido2CreateDialogState>(state);
    g_signal_connect_data(
        dialog,
        "closed",
        G_CALLBACK(+[](AdwDialog*, gpointer data) {
            auto& st = *static_cast<std::shared_ptr<Fido2CreateDialogState>*>(data);
            st->dialog_closed = true;
            st->dialog = nullptr;
            st->chip_box = nullptr;
            st->chip_spinner = nullptr;
            st->chip_label = nullptr;
            st->pin_entry = nullptr;
            st->error_label = nullptr;
            st->continue_btn = nullptr;
            st->cancel_btn = nullptr;
            st->cancelled.store(true);
            if (!st->finished) {
                st->finished = true;
                st->req->finish_error("NotAllowedError", "The security key registration was cancelled.");
            }
        }),
        closed_holder,
        [](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<Fido2CreateDialogState>*>(data); },
        G_CONNECT_DEFAULT);

    adw_dialog_present(dialog, parent);
    start_fido2_create_discovery(state);
}

gboolean
handle_webauthn_create_message(
    JSCValue* value,
    WebKitScriptMessageReply* reply,
    OrionWebkitWebview* self)
{
    const char* page_uri_cstr = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(self));
    const std::string page_uri = page_uri_cstr ? std::string(page_uri_cstr) : "";
    const std::string requested_rp_id = get_jsc_string_prop(value, "rpId");

    auto validated = webauthn_validate_origin_and_rp_id(page_uri, requested_rp_id);
    if (!validated) {
        orion::log_warning("WebAuthn create: origin/rpId validation failed (uri=%s, rpId=%s)",
                           page_uri.c_str(), requested_rp_id.c_str());
        reply_with_error(
            reply,
            "SecurityError",
            "The relying party ID is not a registrable domain suffix of, nor equal to, the current domain.");
        return TRUE;
    }

    const std::string challenge = strip_b64_padding(get_jsc_string_prop(value, "challenge"));
    if (!webauthn_is_valid_base64url(challenge, 65536)) {
        reply_with_error(reply, "TypeError", "Invalid WebAuthn challenge.");
        return TRUE;
    }

    const std::string user_id_b64 = strip_b64_padding(get_jsc_string_prop(value, "userId"));
    if (!webauthn_is_valid_base64url(user_id_b64, 128)) {
        reply_with_error(reply, "TypeError", "Invalid WebAuthn user.id.");
        return TRUE;
    }
    auto user_id_bytes = base64url_decode_bytes(user_id_b64);
    if (!user_id_bytes || user_id_bytes->empty() || user_id_bytes->size() > 64) {
        reply_with_error(reply, "TypeError", "WebAuthn user.id must be between 1 and 64 bytes.");
        return TRUE;
    }

    auto req = std::make_shared<PendingCreateRequest>(self, reply);
    req->validated = std::move(*validated);
    req->rp_name = get_jsc_string_prop(value, "rpName");
    req->challenge_b64url = challenge;
    req->user_id = std::move(*user_id_bytes);
    req->user_name = get_jsc_string_prop(value, "userName");
    req->user_display_name = get_jsc_string_prop(value, "userDisplayName");

    const std::string rk = get_jsc_string_prop(value, "residentKey");
    if (rk == "required" || rk == "preferred" || rk == "discouraged") {
        req->resident_key = rk;
    }
    const std::string uv = get_jsc_string_prop(value, "userVerification");
    if (uv == "required" || uv == "preferred" || uv == "discouraged") {
        req->user_verification = uv;
    }
    const std::string att = get_jsc_string_prop(value, "attestation");
    if (att == "none" || att == "indirect" || att == "direct" || att == "enterprise") {
        req->attestation = att;
    }

    if (jsc_value_object_has_property(value, "pubKeyCredParams")) {
        JSCValue* params_val = jsc_value_object_get_property(value, "pubKeyCredParams");
        if (params_val) {
            defer([params_val] { g_object_unref(params_val); });
            if (jsc_value_is_array(params_val)) {
                JSCValue* len_val = jsc_value_object_get_property(params_val, "length");
                if (len_val) {
                    defer([len_val] { g_object_unref(len_val); });
                    const gint32 len = jsc_value_to_int32(len_val);
                    for (gint32 i = 0; i < len && i < 32; ++i) {
                        JSCValue* elem = jsc_value_object_get_property_at_index(params_val, static_cast<guint>(i));
                        if (!elem) continue;
                        defer([elem] { g_object_unref(elem); });
                        if (jsc_value_is_number(elem)) {
                            req->pub_key_cred_params.push_back(static_cast<int64_t>(jsc_value_to_int32(elem)));
                        }
                    }
                }
            }
        }
    }

    if (jsc_value_object_has_property(value, "excludeCredentials")) {
        JSCValue* excl_val = jsc_value_object_get_property(value, "excludeCredentials");
        if (excl_val) {
            defer([excl_val] { g_object_unref(excl_val); });
            if (jsc_value_is_array(excl_val)) {
                JSCValue* len_val = jsc_value_object_get_property(excl_val, "length");
                if (len_val) {
                    defer([len_val] { g_object_unref(len_val); });
                    const gint32 len = jsc_value_to_int32(len_val);
                    for (gint32 i = 0; i < len && i < 256; ++i) {
                        JSCValue* elem = jsc_value_object_get_property_at_index(excl_val, static_cast<guint>(i));
                        if (!elem) continue;
                        defer([elem] { g_object_unref(elem); });
                        if (jsc_value_is_string(elem)) {
                            std::string id = strip_b64_padding(orion::jsc::value_to_string(elem));
                            if (webauthn_is_valid_base64url(id, 2048)) {
                                if (auto decoded = base64url_decode_bytes(id); decoded && !decoded->empty()) {
                                    req->exclude_credentials.push_back(std::move(*decoded));
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    orion::log_info("WebAuthn: create request origin=%s rpId=%s user=%s rk=%s uv=%s excl=%zu",
                    req->validated.origin.c_str(),
                    req->validated.rp_id.c_str(),
                    req->user_name.c_str(),
                    req->resident_key.c_str(),
                    req->user_verification.c_str(),
                    req->exclude_credentials.size());

    present_fido2_create_dialog(std::move(req));
    return TRUE;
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

    if (action == "create") {
        return handle_webauthn_create_message(value, reply, self);
    }

    if (action != "get") {
        reply_with_error(reply, "NotSupportedError", "Unsupported WebAuthn action.");
        return TRUE;
    }

    const char* page_uri_cstr = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(self));
    const std::string page_uri = page_uri_cstr ? std::string(page_uri_cstr) : "";
    const std::string requested_rp_id = get_jsc_string_prop(value, "rpId");

    auto validated = webauthn_validate_origin_and_rp_id(page_uri, requested_rp_id);
    if (!validated) {
        orion::log_warning("WebAuthn: origin/rpId validation failed (uri=%s, rpId=%s)",
                           page_uri.c_str(), requested_rp_id.c_str());
        reply_with_error(
            reply,
            "SecurityError",
            "The relying party ID is not a registrable domain suffix of, nor equal to, the current domain.");
        return TRUE;
    }

    const std::string challenge = strip_b64_padding(get_jsc_string_prop(value, "challenge"));
    if (!webauthn_is_valid_base64url(challenge, 65536)) {
        orion::log_warning("WebAuthn: invalid challenge (len=%zu)", challenge.size());
        reply_with_error(reply, "TypeError", "Invalid WebAuthn challenge.");
        return TRUE;
    }

    const std::string helper = webauthn_find_helper_path();
    const bool has_icloud_store = !helper.empty() && is_regular_file(webauthn_passkeys_store_path());

    auto req = std::make_shared<PendingGetRequest>(self, reply);
    req->helper_path = helper;
    req->validated = std::move(*validated);
    req->challenge_b64url = challenge;

    const std::string uv = get_jsc_string_prop(value, "userVerification");
    if (uv == "required" || uv == "preferred" || uv == "discouraged") {
        req->user_verification = uv;
    }
    req->appid_extension = get_jsc_string_prop(value, "appid");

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
                            if (webauthn_is_valid_base64url(id, 2048)) {
                                if (req->allow_credentials.insert(id).second) {
                                    req->allow_credentials_ordered.push_back(std::move(id));
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    orion::log_info("WebAuthn: get request origin=%s rpId=%s allowCount=%zu hasIcloud=%d",
                    req->validated.origin.c_str(),
                    req->validated.rp_id.c_str(),
                    req->allow_credentials.size(),
                    has_icloud_store ? 1 : 0);

    if (!has_icloud_store) {
        present_fido2_hardware_key_dialog(req);
        return TRUE;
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
            std::vector<PasskeyMetadata> listed;
            if (ok && parse_passkey_list_json(stdout_text, &listed)) {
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
                orion::log_info("WebAuthn: rpId=%s listed=%zu matched=%zu (allowCount=%zu)",
                                req->validated.rp_id.c_str(),
                                listed.size(),
                                req->candidates.size(),
                                req->allow_credentials.size());
            } else if (!ok) {
                orion::log_warning("WebAuthn helper list failed (exit=%d); falling back to hardware security key", exit_status);
            }

            if (req->candidates.empty()) {
                present_fido2_hardware_key_dialog(req);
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
    if (!webauthn_find_helper_path().empty() &&
        is_regular_file(webauthn_passkeys_store_path())) {
        return true;
    }
    return !orion::webauthn::discover_fido2_devices().empty();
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
        WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
        WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
        kAllowList,
        nullptr);
    webkit_user_content_manager_add_script(mgr, script);
    webkit_user_script_unref(script);
}

} // namespace orion::gtk

#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
