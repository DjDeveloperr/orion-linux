#pragma once

#include <gtk/gtk.h>
#include <adwaita.h>

#include <functional>
#include <string>

namespace orion::auth {

enum class UserAuthMethod {
    None,
    Password,
    Fingerprint,
    HardwareKey,
};

struct UserAuthRequest {
    GtkWidget* parent = nullptr;
    std::string title;
    std::string subtitle;
    std::string action_label; // e.g. "Autofill", "Sign In", "Copy Password"
};

struct UserAuthResult {
    bool verified = false;
    UserAuthMethod method = UserAuthMethod::None;
    std::string detail;
};

using UserAuthCallback = std::function<void(UserAuthResult)>;

// Presents a native Adwaita verification dialog supporting:
//  - Linux account password (PAM)
//  - Fingerprint sensor (fprintd over system D-Bus, when enrolled)
//  - FIDO/U2F hardware security key tap (YubiKey via CTAPHID + ECDSA P-256)
// Always invokes |callback| exactly once on the GLib main thread.
void authenticate_user_async(UserAuthRequest request, UserAuthCallback callback);

// Low-level verification primitives (exposed for diagnostics/testing).
bool verify_linux_password(const std::string& password, std::string* error_out = nullptr);

struct HardwareKeyDeviceInfo {
    std::string hidraw_path;
    std::string product_name;
};

// Probes attached FIDO/U2F hidraw devices (usage page 0xF1D0) and verifies CTAPHID_INIT.
bool probe_attached_hardware_key(HardwareKeyDeviceInfo* info_out = nullptr, std::string* error_out = nullptr);

} // namespace orion::auth
