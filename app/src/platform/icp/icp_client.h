#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace orion::icp {

struct Credential {
    std::string url;
    std::string domain;
    std::string username;
    std::string password;
    std::string title;
    std::string verification_code;
    int64_t totp_expires = 0;
    int32_t totp_period = 0;
    bool has_totp = false;
};

struct Status {
    bool connected = false;
    bool ok = false;
    bool logged_in = false;
    bool joined = false;
    bool syncing = false;
    int64_t last_sync_ts = 0;
    std::string last_error;
    std::string account;
    int32_t password_count = 0;
    int32_t totp_count = 0;
    int32_t passkey_count = 0;
    bool require_auth = false;
    int32_t auto_sync_minutes = 15;
    int32_t idle_lock_minutes = 30;
    std::string login_state;
};

struct QueryReply {
    bool connected = false;
    bool ok = false;
    bool auth_required = false;
    std::string error;
    std::vector<Credential> credentials;
};

struct AuthCheckReply {
    bool connected = false;
    bool ok = false;
    bool authenticated = false;
    std::string method;
    std::string error;
};

struct EscrowBottle {
    int32_t index = 0;
    std::string label;
};

struct LoginReply {
    bool connected = false;
    bool ok = false;
    std::string state;   // "needs_2fa", "needs_passcode", "done", "error"
    std::string factor;  // "trusted", "sms"
    std::string message;
    std::string error;
    int32_t password_count = 0;
    std::vector<EscrowBottle> bottles;
};

// Returns $ICP_ORION_SOCKET if set, else $XDG_RUNTIME_DIR/icp-orion.sock,
// else /tmp/icp-orion-<uid>.sock.
std::string default_socket_path();

// Fast check whether the daemon socket exists and accepts a connection.
bool is_daemon_available(const std::string& socket_path = {});

Status get_status(const std::string& socket_path = {});
QueryReply query(const std::string& authority, const std::string& socket_path = {});
QueryReply list_all(const std::string& socket_path = {});
Status sync_now(const std::string& socket_path = {});
Status set_config(bool require_auth, int32_t auto_sync_minutes, const std::string& socket_path = {});
AuthCheckReply auth_check(const std::string& reason = {}, const std::string& socket_path = {});

LoginReply login_start(const std::string& apple_id, const std::string& password, const std::string& socket_path = {});
LoginReply login_2fa(const std::string& code, const std::string& socket_path = {});
LoginReply login_passcode(
    const std::string& passcode,
    int32_t bottle_index,
    bool confirm_irreversible,
    const std::string& socket_path = {}
);
Status login_cancel(const std::string& socket_path = {});
Status logout(const std::string& socket_path = {});

} // namespace orion::icp
