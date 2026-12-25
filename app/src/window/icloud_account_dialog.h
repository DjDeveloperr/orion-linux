#pragma once

#include <adwaita.h>
#include <gtk/gtk.h>

#include <functional>

#include "platform/icp/icp_client.h"

namespace orion::gtk {

// Formats a concise human-readable iCloud Keychain status summary for Settings UI.
std::string format_icloud_status_summary(const orion::icp::Status& status);

// Presents a native AdwDialog for signing in to iCloud Keychain (Apple ID, 2FA,
// optional device passcode escrow unlock) or managing/signing out of an active session.
// `on_status_changed` is invoked on the GTK main thread whenever account state changes.
void icloud_account_dialog_present(
    GtkWidget* parent,
    const orion::icp::Status& initial_status,
    std::function<void(const orion::icp::Status&)> on_status_changed
);

} // namespace orion::gtk
