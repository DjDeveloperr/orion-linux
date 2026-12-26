#pragma once

#include "app.h"

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

#include <optional>
#include <string>

#include "orion_webkit_webview.h"

namespace orion::gtk {

struct WebAuthnValidatedOrigin {
    std::string origin;
    std::string host;
    std::string rp_id;
};

// Pure helpers exposed for unit testing as well as runtime use.
std::optional<WebAuthnValidatedOrigin> webauthn_validate_origin_and_rp_id(
    const std::string& page_uri,
    const std::string& requested_rp_id);

bool webauthn_is_valid_base64url(const std::string& value, size_t max_len = 65536);
std::string webauthn_base64url_encode(const std::string& raw);
std::string webauthn_build_client_data_json(
    const std::string& challenge_b64url,
    const std::string& origin);

std::string webauthn_find_helper_path();
std::string webauthn_passkeys_store_path();
bool webauthn_is_available();

void register_webauthn_handler(OrionWebkitWebview* webview);

} // namespace orion::gtk

#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
