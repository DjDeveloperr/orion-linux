#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace orion::webauthn {

struct Fido2DeviceInfo {
    std::string hidraw_path;
    std::string product_name;
    bool supports_cbor = false;
    bool supports_u2f = false;
    bool client_pin_set = false;
    bool supports_pin_proto1 = false;
    bool always_uv = false;
};

struct Fido2AssertionRequest {
    std::string rp_id;
    std::string appid_extension;                 // Optional WebAuthn extensions.appid (for legacy U2F)
    std::vector<uint8_t> client_data_json_bytes; // Raw UTF-8 clientDataJSON bytes
    std::vector<std::vector<uint8_t>> allow_credentials;
    std::string user_verification;               // "required", "preferred", "discouraged"
    std::string pin;                             // Optional FIDO2 ClientPIN (UTF-8)
};

struct Fido2AssertionItem {
    std::vector<uint8_t> credential_id;
    std::vector<uint8_t> authenticator_data;
    std::vector<uint8_t> signature;
    std::vector<uint8_t> user_handle;
    std::string user_name;
    std::string user_display_name;
    bool used_appid_extension = false;
};

enum class Fido2Status {
    Ok,
    Cancelled,
    NoDevice,
    NoCredentials,
    CredentialExcluded,
    UnsupportedAlgorithm,
    PinRequired,
    PinInvalid,
    PinBlocked,
    PinAuthBlocked,
    Error,
};

struct Fido2AssertionResult {
    Fido2Status status = Fido2Status::Error;
    std::string error_message;
    int pin_retries_left = -1;
    std::vector<Fido2AssertionItem> assertions;
};

struct Fido2MakeCredentialRequest {
    std::string rp_id;
    std::string rp_name;
    std::vector<uint8_t> user_id;
    std::string user_name;
    std::string user_display_name;
    std::vector<uint8_t> client_data_json_bytes;
    std::vector<int64_t> pub_key_cred_params;
    std::vector<std::vector<uint8_t>> exclude_credentials;
    std::string resident_key;       // "required", "preferred", "discouraged"
    std::string user_verification;  // "required", "preferred", "discouraged"
    std::string attestation;        // "none", "indirect", "direct", "enterprise"
    std::string pin;                // Optional FIDO2 ClientPIN (UTF-8)
};

struct Fido2MakeCredentialResult {
    Fido2Status status = Fido2Status::Error;
    std::string error_message;
    int pin_retries_left = -1;
    std::vector<uint8_t> credential_id;
    std::vector<uint8_t> attestation_object;
    std::vector<uint8_t> authenticator_data;
    std::vector<uint8_t> public_key_spki;
    int64_t public_key_algorithm = -7;
    std::vector<std::string> transports;
    bool resident_key_created = false;
};

// Enumerates connected FIDO/CTAP hidraw devices and probes GetInfo on each.
std::vector<Fido2DeviceInfo> discover_fido2_devices();

// Performs a CTAP2 authenticatorGetAssertion (with optional ClientPIN Protocol 1)
// and falls back to CTAP1/U2F when allow_credentials matches a legacy U2F key.
// Blocks until touch/completion or cancelled == true.
// `on_status_change` is invoked on the worker thread when waiting for physical touch.
Fido2AssertionResult perform_fido2_get_assertion(
    const std::string& hidraw_path,
    const Fido2AssertionRequest& req,
    const std::atomic<bool>& cancelled,
    const std::function<void(const std::string& status_text)>& on_status_change = nullptr);

// Performs a CTAP2 authenticatorMakeCredential (0x01) with optional ClientPIN Protocol 1
// and physical user-presence touch. Blocks until completion or cancelled == true.
Fido2MakeCredentialResult perform_fido2_make_credential(
    const std::string& hidraw_path,
    const Fido2MakeCredentialRequest& req,
    const std::atomic<bool>& cancelled,
    const std::function<void(const std::string& status_text)>& on_status_change = nullptr);

} // namespace orion::webauthn
