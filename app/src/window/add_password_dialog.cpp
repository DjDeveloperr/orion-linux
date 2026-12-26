#include <cerrno>
#include <cstdint>
#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <openssl/rand.h>
#include <string_view>
#include <sys/random.h>

#include <common/src/log.h>
#include <common/src/defer.h>

#include "app.h"
#include "add_password_dialog.h"
#include "cirruskit/cirrus_controls.h"
#include "window/main_window/main_window.h"
#include "util/text_util.h"

struct _AddPasswordDialog
{
    AdwDialog parent;

    GtkWidget* chrome_card;
    GtkBox* sheet_body;
    GtkBox* details_card_host;
    GtkBox* details_card_content;
    GtkBox* generate_button_host;
    GtkBox* footer_box;

    GtkEntry* url_entry;
    GtkEntry* username_entry;
    GtkEntry* password_entry;
    CirrusButton* generate_password_button;
    GtkLabel* generated_feedback_label;
    CirrusButton* save_password_button;

    guint feedback_timeout_id;
};

G_DEFINE_TYPE(AddPasswordDialog, add_password_dialog, ADW_TYPE_DIALOG)

namespace {

bool
fill_csprng_bytes(uint8_t* buf, size_t len)
{
    size_t filled = 0;
    while (filled < len) {
        ssize_t n = getrandom(buf + filled, len - filled, 0);
        if (n > 0) {
            filled += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return RAND_bytes(buf + filled, static_cast<int>(len - filled)) == 1;
        }
    }
    return true;
}

uint32_t
csprng_uniform(uint32_t bound)
{
    if (bound <= 1) return 0;
    const uint32_t limit = (UINT32_MAX - (UINT32_MAX % bound));
    uint32_t val = 0;
    do {
        if (!fill_csprng_bytes(reinterpret_cast<uint8_t*>(&val), sizeof(val))) {
            val = g_random_int();
            break;
        }
    } while (val >= limit);
    return val % bound;
}

std::string
generate_strong_password(size_t length = 20)
{
    constexpr std::string_view k_lower = "abcdefghijklmnopqrstuvwxyz";
    constexpr std::string_view k_upper = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    constexpr std::string_view k_digits = "0123456789";
    constexpr std::string_view k_symbols = "!@#$%^&*()-_=+[]{}?";
    constexpr std::string_view k_all =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!@#$%^&*()-_=+[]{}?";

    if (length < 4) length = 20;
    std::string pw;
    pw.reserve(length);

    // Guarantee at least one character from each class
    pw.push_back(k_lower[csprng_uniform(static_cast<uint32_t>(k_lower.size()))]);
    pw.push_back(k_upper[csprng_uniform(static_cast<uint32_t>(k_upper.size()))]);
    pw.push_back(k_digits[csprng_uniform(static_cast<uint32_t>(k_digits.size()))]);
    pw.push_back(k_symbols[csprng_uniform(static_cast<uint32_t>(k_symbols.size()))]);

    while (pw.size() < length) {
        pw.push_back(k_all[csprng_uniform(static_cast<uint32_t>(k_all.size()))]);
    }

    // Fisher-Yates shuffle with CSPRNG
    for (size_t i = pw.size() - 1; i > 0; --i) {
        size_t j = csprng_uniform(static_cast<uint32_t>(i + 1));
        std::swap(pw[i], pw[j]);
    }
    return pw;
}

} // namespace

static void
wrap_in_section_card(GtkBox* host, GtkWidget* child)
{
    g_object_ref(child);
    gtk_box_remove(host, child);
    GtkWidget* card = cirrus_glass_card_new(CK_CARD_SECTION, 14.0f);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(card), 14, 16, 14, 16);
    gtk_widget_set_hexpand(card, TRUE);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(card), child);
    gtk_box_append(host, card);
    g_object_unref(child);
}

static void
on_add_password_dialog_map(GtkWidget*, gpointer user_data)
{
    AddPasswordDialog* self = ADD_PASSWORD_DIALOG(user_data);
    if (self->chrome_card) {
        cirrus_glass_card_animate_entrance(CIRRUS_GLASS_CARD(self->chrome_card));
    }
}

AdwDialog*
add_password_dialog_new()
{
    return ADW_DIALOG(g_object_new(ADD_PASSWORD_DIALOG_TYPE, NULL));
}

static void
clear_feedback_timeout(AddPasswordDialog* self)
{
    if (self->feedback_timeout_id != 0) {
        g_source_remove(self->feedback_timeout_id);
        self->feedback_timeout_id = 0;
    }
}

static gboolean
on_hide_feedback_timeout(gpointer user_data)
{
    AddPasswordDialog* self = ADD_PASSWORD_DIALOG(user_data);
    self->feedback_timeout_id = 0;
    if (self->generated_feedback_label) {
        gtk_widget_set_visible(GTK_WIDGET(self->generated_feedback_label), FALSE);
    }
    return G_SOURCE_REMOVE;
}

static void
on_generate_password_clicked(CirrusButton*, gpointer user_data)
{
    AddPasswordDialog* self = ADD_PASSWORD_DIALOG(user_data);
    std::string pw = generate_strong_password(20);

    gtk_editable_set_text(GTK_EDITABLE(self->password_entry), pw.c_str());

    if (GdkDisplay* display = gtk_widget_get_display(GTK_WIDGET(self))) {
        if (GdkClipboard* clipboard = gdk_display_get_clipboard(display)) {
            gdk_clipboard_set_text(clipboard, pw.c_str());
        }
    }

    gtk_label_set_text(self->generated_feedback_label, _("Strong password generated and copied to clipboard."));
    gtk_widget_set_visible(GTK_WIDGET(self->generated_feedback_label), TRUE);

    clear_feedback_timeout(self);
    self->feedback_timeout_id = g_timeout_add_seconds(4, on_hide_feedback_timeout, self);
}

static void
on_cancel_clicked(CirrusButton*, gpointer user_data)
{
    adw_dialog_close(ADW_DIALOG(user_data));
}

struct AlreadyExistsData {
    AddPasswordDialog* dialog;
    orion::PasswordItemId password_item_id;
    std::string new_password;
};

static void
on_already_exists_response(AdwAlertDialog*, gchar* response, gpointer user_data)
{
    AlreadyExistsData* data = static_cast<AlreadyExistsData*>(user_data);
    defer([data]{ delete data; });

    if (g_strcmp0(response, "yes") == 0) {
        orion::gtk::WeakRefWrapper dialog_weak(data->dialog);
        orion::UpdatePasswordItemQuery query{
            .id = data->password_item_id,
            .password = data->new_password,
            .update_password = true,
        };
        global_core_api->update_password_item(query, [dialog_weak](orion::Error err){
            VERIFY_LOG(err);

            auto dialog_strong = dialog_weak.lock();
            if (!dialog_strong) return;
            AddPasswordDialog* dialog = ADD_PASSWORD_DIALOG(dialog_strong.get());

            // close AddPasswordDialog only on success
            adw_dialog_close(ADW_DIALOG(dialog));
        });
    }
}

static void
on_save_password_clicked(CirrusButton*, gpointer user_data)
{
    AddPasswordDialog* dialog = ADD_PASSWORD_DIALOG(user_data);
    MainWindow* main_window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(dialog)));
    orion::ProfileId profile_id = main_window_get_current_profile_id(main_window);
    std::string url = gtk_editable_get_text(GTK_EDITABLE(dialog->url_entry));
    std::string username = gtk_editable_get_text(GTK_EDITABLE(dialog->username_entry));
    std::string password = gtk_editable_get_text(GTK_EDITABLE(dialog->password_entry));

    orion::Uri uri = orion::Uri::parse_strict(url.c_str());
    if (uri.scheme().empty()) {
        url = "https://" + url;
    }

    orion::CreatePasswordItemQuery query{
        .profile_id = profile_id,
        .url = url,
        .username = username,
        .password = password,
        .update_existing = false,
    };

    orion::gtk::WeakRefWrapper dialog_weak(dialog);

    global_core_api->create_password_item(query,
        [dialog_weak, url, username, password](orion::CreatePasswordItemReply reply){
            VERIFY_LOG(reply.err);

            auto dialog_strong = dialog_weak.lock();
            if (!dialog_strong) return;
            AddPasswordDialog* dialog = ADD_PASSWORD_DIALOG(dialog_strong.get());

            if (!reply.already_exists) {
                // close the dialog only on success
                adw_dialog_close(ADW_DIALOG(dialog));
                return;
            }

            // password item already exists and nothing was changed
            std::string text = orion::text::translatef(
                "Do you want to update the password saved in your keychain for “%1$s” on “%2$s”?",
                username.c_str(), url.c_str()
            );

            AdwDialog* alert_dialog = adw_alert_dialog_new(
                _("Username for website already exists."),
                text.c_str()
            );

            adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert_dialog), "no", _("No"));
            adw_alert_dialog_add_response(ADW_ALERT_DIALOG(alert_dialog), "yes", _("Yes"));

            adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(alert_dialog), "yes");
            adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(alert_dialog), "yes", ADW_RESPONSE_SUGGESTED);
            adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(alert_dialog), "no");

            AlreadyExistsData* data = new AlreadyExistsData{
                .dialog = dialog,
                .password_item_id = reply.id,
                .new_password = password,
            };

            g_signal_connect(alert_dialog, "response", G_CALLBACK(on_already_exists_response), data);
            adw_dialog_present(alert_dialog, GTK_WIDGET(dialog));
        });
}

// enables Save Password button only if all fields are non-empty
static void
on_entry_changed(GtkEditable*, gpointer user_data)
{
    AddPasswordDialog* self = ADD_PASSWORD_DIALOG(user_data);

    const char* url_text = gtk_editable_get_text(GTK_EDITABLE(self->url_entry));
    const char* username_text = gtk_editable_get_text(GTK_EDITABLE(self->username_entry));
    const char* password_text = gtk_editable_get_text(GTK_EDITABLE(self->password_entry));

    bool enable_save = (url_text && url_text[0] != '\0') &&
                       (username_text && username_text[0] != '\0') &&
                       (password_text && password_text[0] != '\0');

    gtk_widget_set_sensitive(GTK_WIDGET(self->save_password_button), enable_save);
}

static void
add_password_dialog_dispose(GObject* object)
{
    AddPasswordDialog* self = ADD_PASSWORD_DIALOG(object);
    clear_feedback_timeout(self);
    G_OBJECT_CLASS(add_password_dialog_parent_class)->dispose(object);
}

static void
add_password_dialog_init(AddPasswordDialog* self)
{
    self->feedback_timeout_id = 0;
    gtk_widget_init_template(GTK_WIDGET(self));
    adw_dialog_set_follows_content_size(ADW_DIALOG(self), TRUE);
    adw_dialog_set_can_close(ADW_DIALOG(self), TRUE);

    wrap_in_section_card(self->details_card_host, GTK_WIDGET(self->details_card_content));

    // Generate Strong Password CirrusButton beside password_entry
    GtkWidget* generate_btn = cirrus_button_new(_("Generate Strong Password"), CK_BUTTON_SECONDARY);
    gtk_widget_set_tooltip_text(generate_btn, _("Generate a 20-character random password and copy to clipboard"));
    g_signal_connect(generate_btn, "clicked", G_CALLBACK(on_generate_password_clicked), self);
    self->generate_password_button = CIRRUS_BUTTON(generate_btn);
    gtk_box_append(self->generate_button_host, generate_btn);

    // Bottom Cancel + Save Password CirrusButtons
    GtkWidget* cancel_btn = cirrus_button_new(_("Cancel"), CK_BUTTON_SECONDARY);
    gtk_widget_set_size_request(cancel_btn, 88, -1);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_cancel_clicked), self);
    gtk_box_append(self->footer_box, cancel_btn);

    GtkWidget* save_btn = cirrus_button_new(_("Save Password"), CK_BUTTON_PRIMARY);
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_save_password_clicked), self);
    self->save_password_button = CIRRUS_BUTTON(save_btn);
    gtk_box_append(self->footer_box, save_btn);

    // Reparent template sheet_body into pure-GPU Tahoe sheet chrome
    GtkWidget* body = GTK_WIDGET(self->sheet_body);
    g_object_ref(body);
    adw_dialog_set_child(ADW_DIALOG(self), nullptr);
    self->chrome_card = cirrus_sheet_chrome_new(_("Add Password"), body, 520, ADW_DIALOG(self));
    g_object_unref(body);
    adw_dialog_set_child(ADW_DIALOG(self), self->chrome_card);

    g_signal_connect(self, "map", G_CALLBACK(on_add_password_dialog_map), self);
    g_signal_connect(self->url_entry, "changed", G_CALLBACK(on_entry_changed), self);
    g_signal_connect(self->username_entry, "changed", G_CALLBACK(on_entry_changed), self);
    g_signal_connect(self->password_entry, "changed", G_CALLBACK(on_entry_changed), self);

    gtk_widget_set_sensitive(GTK_WIDGET(self->save_password_button), FALSE);
}

static void
add_password_dialog_class_init(AddPasswordDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = add_password_dialog_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/add_password_dialog.ui");

    gtk_widget_class_bind_template_child(widget_class, AddPasswordDialog, sheet_body);
    gtk_widget_class_bind_template_child(widget_class, AddPasswordDialog, details_card_host);
    gtk_widget_class_bind_template_child(widget_class, AddPasswordDialog, details_card_content);
    gtk_widget_class_bind_template_child(widget_class, AddPasswordDialog, generate_button_host);
    gtk_widget_class_bind_template_child(widget_class, AddPasswordDialog, footer_box);

    gtk_widget_class_bind_template_child(widget_class, AddPasswordDialog, url_entry);
    gtk_widget_class_bind_template_child(widget_class, AddPasswordDialog, username_entry);
    gtk_widget_class_bind_template_child(widget_class, AddPasswordDialog, password_entry);
    gtk_widget_class_bind_template_child(widget_class, AddPasswordDialog, generated_feedback_label);
}
