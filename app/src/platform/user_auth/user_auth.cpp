#include "user_auth.h"

#include <common/src/log.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <glib.h>
#include <linux/hidraw.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <poll.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace orion::auth {

namespace {

// ============================================================================
// Helpers: current Linux user, base64, secure scrub, config storage
// ============================================================================

std::string get_current_username()
{
    long bufsize = sysconf(_SC_GETPW_R_SIZE_MAX);
    if (bufsize <= 0 || bufsize > 65536) {
        bufsize = 16384;
    }
    std::vector<char> buf(static_cast<size_t>(bufsize));
    struct passwd pwd {};
    struct passwd* result = nullptr;
    if (getpwuid_r(getuid(), &pwd, buf.data(), buf.size(), &result) == 0 && result && result->pw_name) {
        return std::string(result->pw_name);
    }
    const char* env_user = g_get_user_name();
    return env_user ? std::string(env_user) : std::string();
}

void scrub_string(std::string& s)
{
    if (!s.empty()) {
        explicit_bzero(s.data(), s.size());
        s.clear();
    }
}

std::string base64_encode(const std::vector<uint8_t>& bytes)
{
    if (bytes.empty()) {
        return {};
    }
    gchar* encoded = g_base64_encode(bytes.data(), bytes.size());
    std::string out = encoded ? std::string(encoded) : std::string();
    g_free(encoded);
    return out;
}

std::optional<std::vector<uint8_t>> base64_decode(const std::string& b64)
{
    if (b64.empty()) {
        return std::nullopt;
    }
    gsize out_len = 0;
    guchar* decoded = g_base64_decode(b64.c_str(), &out_len);
    if (!decoded || out_len == 0) {
        g_free(decoded);
        return std::nullopt;
    }
    std::vector<uint8_t> out(decoded, decoded + out_len);
    g_free(decoded);
    return out;
}

std::array<uint8_t, 32> get_app_param()
{
    static constexpr const char kAppId[] = "orion-linux:user-auth:v1";
    std::array<uint8_t, 32> digest {};
    SHA256(reinterpret_cast<const unsigned char*>(kAppId), sizeof(kAppId) - 1, digest.data());
    return digest;
}

// ============================================================================
// PAM Linux account password verification
// ============================================================================

struct PamConvPayload {
    const std::string* password = nullptr;
};

int pam_conversation_cb(int num_msg,
                        const struct pam_message** msg,
                        struct pam_response** resp,
                        void* appdata_ptr)
{
    if (num_msg <= 0 || !msg || !resp || !appdata_ptr) {
        return PAM_CONV_ERR;
    }

    auto* payload = static_cast<PamConvPayload*>(appdata_ptr);
    auto* responses = static_cast<struct pam_response*>(
        calloc(static_cast<size_t>(num_msg), sizeof(struct pam_response)));
    if (!responses) {
        return PAM_BUF_ERR;
    }

    for (int i = 0; i < num_msg; ++i) {
        responses[i].resp_retcode = 0;
        responses[i].resp = nullptr;
        if (!msg[i]) {
            continue;
        }
        switch (msg[i]->msg_style) {
            case PAM_PROMPT_ECHO_OFF:
            case PAM_PROMPT_ECHO_ON:
                if (payload->password) {
                    responses[i].resp = strdup(payload->password->c_str());
                    if (!responses[i].resp) {
                        for (int j = 0; j < i; ++j) {
                            if (responses[j].resp) {
                                explicit_bzero(responses[j].resp, strlen(responses[j].resp));
                                free(responses[j].resp);
                            }
                        }
                        free(responses);
                        return PAM_BUF_ERR;
                    }
                }
                break;
            case PAM_ERROR_MSG:
            case PAM_TEXT_INFO:
            default:
                break;
        }
    }

    *resp = responses;
    return PAM_SUCCESS;
}

// ============================================================================
// Paired FIDO/U2F hardware key storage (~/.config/orion-auth/fido-keys.json)
// ============================================================================

struct PairedFidoKey {
    std::string name;
    std::vector<uint8_t> key_handle;
    std::vector<uint8_t> pubkey; // 65-byte uncompressed NIST P-256 (0x04 || X || Y)
    uint32_t sign_count = 0;
};

std::filesystem::path fido_keys_store_path()
{
    const char* xdg_config = g_get_user_config_dir();
    std::filesystem::path dir = xdg_config && *xdg_config
        ? std::filesystem::path(xdg_config) / "orion-auth"
        : std::filesystem::path(g_get_home_dir()) / ".config" / "orion-auth";
    return dir / "fido-keys.json";
}

std::string json_escape(std::string_view s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) >= 0x20) {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

std::optional<std::string> extract_json_string_field(std::string_view obj, std::string_view key)
{
    std::string pattern = "\"" + std::string(key) + "\"";
    size_t pos = obj.find(pattern);
    if (pos == std::string_view::npos) {
        return std::nullopt;
    }
    pos = obj.find(':', pos + pattern.size());
    if (pos == std::string_view::npos) {
        return std::nullopt;
    }
    ++pos;
    while (pos < obj.size() && (obj[pos] == ' ' || obj[pos] == '\t' || obj[pos] == '\n' || obj[pos] == '\r')) {
        ++pos;
    }
    if (pos >= obj.size() || obj[pos] != '"') {
        return std::nullopt;
    }
    ++pos;
    std::string value;
    while (pos < obj.size()) {
        char c = obj[pos++];
        if (c == '\\' && pos < obj.size()) {
            char next = obj[pos++];
            switch (next) {
                case '"':  value.push_back('"'); break;
                case '\\': value.push_back('\\'); break;
                case 'n':  value.push_back('\n'); break;
                case 'r':  value.push_back('\r'); break;
                case 't':  value.push_back('\t'); break;
                default:   value.push_back(next); break;
            }
        } else if (c == '"') {
            return value;
        } else {
            value.push_back(c);
        }
    }
    return std::nullopt;
}

std::optional<uint32_t> extract_json_u32_field(std::string_view obj, std::string_view key)
{
    std::string pattern = "\"" + std::string(key) + "\"";
    size_t pos = obj.find(pattern);
    if (pos == std::string_view::npos) {
        return std::nullopt;
    }
    pos = obj.find(':', pos + pattern.size());
    if (pos == std::string_view::npos) {
        return std::nullopt;
    }
    ++pos;
    while (pos < obj.size() && (obj[pos] == ' ' || obj[pos] == '\t')) {
        ++pos;
    }
    if (pos >= obj.size() || obj[pos] < '0' || obj[pos] > '9') {
        return std::nullopt;
    }
    uint64_t val = 0;
    while (pos < obj.size() && obj[pos] >= '0' && obj[pos] <= '9') {
        val = val * 10 + static_cast<uint64_t>(obj[pos] - '0');
        if (val > UINT32_MAX) {
            return std::nullopt;
        }
        ++pos;
    }
    return static_cast<uint32_t>(val);
}

std::mutex& fido_store_mutex()
{
    static std::mutex m;
    return m;
}

std::vector<PairedFidoKey> load_paired_fido_keys()
{
    std::lock_guard<std::mutex> lock(fido_store_mutex());
    std::vector<PairedFidoKey> keys;

    const auto path = fido_keys_store_path();
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        return keys;
    }
    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    std::string_view sv(content);

    size_t pos = 0;
    while (pos < sv.size()) {
        size_t obj_start = sv.find('{', pos);
        if (obj_start == std::string_view::npos) {
            break;
        }
        size_t obj_end = sv.find('}', obj_start);
        if (obj_end == std::string_view::npos) {
            break;
        }
        std::string_view obj = sv.substr(obj_start, obj_end - obj_start + 1);
        pos = obj_end + 1;

        auto kh_b64 = extract_json_string_field(obj, "key_handle_b64");
        auto pk_b64 = extract_json_string_field(obj, "pubkey_b64");
        if (!kh_b64 || !pk_b64) {
            continue;
        }
        auto kh = base64_decode(*kh_b64);
        auto pk = base64_decode(*pk_b64);
        if (!kh || !pk || pk->size() != 65 || (*pk)[0] != 0x04) {
            continue;
        }

        PairedFidoKey key;
        key.name = extract_json_string_field(obj, "name").value_or("Security Key");
        key.key_handle = std::move(*kh);
        key.pubkey = std::move(*pk);
        key.sign_count = extract_json_u32_field(obj, "sign_count").value_or(0);
        keys.push_back(std::move(key));
    }

    return keys;
}

bool save_paired_fido_keys(const std::vector<PairedFidoKey>& keys)
{
    std::lock_guard<std::mutex> lock(fido_store_mutex());

    const auto path = fido_keys_store_path();
    const auto dir = path.parent_path();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        orion::log_warning("user_auth: failed to create %s: %s", dir.c_str(), ec.message().c_str());
        return false;
    }
    chmod(dir.c_str(), 0700);

    std::string tmp_path = path.string() + ".tmp";
    int fd = open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        orion::log_warning("user_auth: failed to open %s: %s", tmp_path.c_str(), strerror(errno));
        return false;
    }
    fchmod(fd, 0600);

    std::string json = "[\n";
    for (size_t i = 0; i < keys.size(); ++i) {
        const auto& k = keys[i];
        json += "  {\n";
        json += "    \"name\": \"" + json_escape(k.name) + "\",\n";
        json += "    \"key_handle_b64\": \"" + base64_encode(k.key_handle) + "\",\n";
        json += "    \"pubkey_b64\": \"" + base64_encode(k.pubkey) + "\",\n";
        json += "    \"sign_count\": " + std::to_string(k.sign_count) + "\n";
        json += (i + 1 < keys.size()) ? "  },\n" : "  }\n";
    }
    json += "]\n";

    const char* ptr = json.data();
    size_t remaining = json.size();
    bool write_ok = true;
    while (remaining > 0) {
        ssize_t n = write(fd, ptr, remaining);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            write_ok = false;
            break;
        }
        ptr += n;
        remaining -= static_cast<size_t>(n);
    }
    fsync(fd);
    close(fd);

    if (!write_ok) {
        unlink(tmp_path.c_str());
        return false;
    }

    if (rename(tmp_path.c_str(), path.c_str()) != 0) {
        unlink(tmp_path.c_str());
        return false;
    }
    chmod(path.c_str(), 0600);
    return true;
}

// ============================================================================
// OpenSSL 3 ECDSA P-256 verification for U2F signatures
// ============================================================================

bool validate_p256_pubkey(const std::vector<uint8_t>& pubkey)
{
    if (pubkey.size() != 65 || pubkey[0] != 0x04) {
        return false;
    }
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    if (!bld) {
        return false;
    }
    bool ok = false;
    if (OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) == 1 &&
        OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, pubkey.data(), pubkey.size()) == 1) {
        OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
        if (params) {
            EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
            EVP_PKEY* pkey = nullptr;
            if (pctx &&
                EVP_PKEY_fromdata_init(pctx) > 0 &&
                EVP_PKEY_fromdata(pctx, &pkey, EVP_PKEY_PUBLIC_KEY, params) > 0 &&
                pkey) {
                ok = true;
            }
            EVP_PKEY_free(pkey);
            EVP_PKEY_CTX_free(pctx);
            OSSL_PARAM_free(params);
        }
    }
    OSSL_PARAM_BLD_free(bld);
    return ok;
}

bool verify_u2f_signature(const std::vector<uint8_t>& pubkey,
                          const std::array<uint8_t, 32>& app_param,
                          uint8_t user_presence,
                          uint32_t counter,
                          const std::array<uint8_t, 32>& challenge,
                          const uint8_t* der_sig,
                          size_t der_sig_len)
{
    if (pubkey.size() != 65 || pubkey[0] != 0x04 || !der_sig || der_sig_len == 0) {
        return false;
    }

    // Build signed payload: app_param(32) || up(1) || counter_be(4) || challenge(32)
    std::array<uint8_t, 69> signed_data {};
    memcpy(signed_data.data(), app_param.data(), 32);
    signed_data[32] = user_presence;
    signed_data[33] = static_cast<uint8_t>((counter >> 24) & 0xFF);
    signed_data[34] = static_cast<uint8_t>((counter >> 16) & 0xFF);
    signed_data[35] = static_cast<uint8_t>((counter >> 8) & 0xFF);
    signed_data[36] = static_cast<uint8_t>(counter & 0xFF);
    memcpy(signed_data.data() + 37, challenge.data(), 32);

    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    if (!bld) {
        return false;
    }

    bool verified = false;
    if (OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) == 1 &&
        OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, pubkey.data(), pubkey.size()) == 1) {
        OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
        if (params) {
            EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
            EVP_PKEY* pkey = nullptr;
            if (pctx &&
                EVP_PKEY_fromdata_init(pctx) > 0 &&
                EVP_PKEY_fromdata(pctx, &pkey, EVP_PKEY_PUBLIC_KEY, params) > 0 &&
                pkey) {
                EVP_MD_CTX* mdctx = EVP_MD_CTX_new();
                if (mdctx &&
                    EVP_DigestVerifyInit(mdctx, nullptr, EVP_sha256(), nullptr, pkey) == 1 &&
                    EVP_DigestVerify(mdctx, der_sig, der_sig_len, signed_data.data(), signed_data.size()) == 1) {
                    verified = true;
                }
                EVP_MD_CTX_free(mdctx);
            }
            EVP_PKEY_free(pkey);
            EVP_PKEY_CTX_free(pctx);
            OSSL_PARAM_free(params);
        }
    }
    OSSL_PARAM_BLD_free(bld);
    return verified;
}

// ============================================================================
// Direct CTAPHID + U2F over Linux /dev/hidraw*
// ============================================================================

constexpr uint8_t kCtapCmdMsg       = 0x83; // CTAPHID_MSG (U2F APDU)
constexpr uint8_t kCtapCmdInit      = 0x86; // CTAPHID_INIT
constexpr uint8_t kCtapCmdCancel    = 0x91; // CTAPHID_CANCEL
constexpr uint8_t kCtapCmdKeepalive = 0xBB; // CTAPHID_KEEPALIVE
constexpr uint8_t kCtapCmdError     = 0xBF; // CTAPHID_ERROR

bool is_fido_hid_descriptor(const uint8_t* desc, size_t len)
{
    // Parse HID items properly to look for Usage Page == 0xF1D0 (FIDO Alliance).
    size_t i = 0;
    while (i < len) {
        uint8_t prefix = desc[i];
        if (prefix == 0xFE) {
            // Long item: 0xFE, data_size, tag, data...
            if (i + 2 >= len) {
                break;
            }
            i += 3 + static_cast<size_t>(desc[i + 1]);
            continue;
        }
        uint8_t size_code = prefix & 0x03;
        size_t data_size = (size_code == 3) ? 4 : size_code;
        uint8_t type = (prefix >> 2) & 0x03;
        uint8_t tag = (prefix >> 4) & 0x0F;

        if (i + 1 + data_size > len) {
            break;
        }
        // Global item (type == 1), Usage Page (tag == 0)
        if (type == 1 && tag == 0 && data_size == 2) {
            uint16_t usage_page = static_cast<uint16_t>(desc[i + 1]) |
                                  (static_cast<uint16_t>(desc[i + 2]) << 8);
            if (usage_page == 0xF1D0) {
                return true;
            }
        }
        i += 1 + data_size;
    }
    return false;
}

std::vector<HardwareKeyDeviceInfo> discover_fido_hidraw_devices()
{
    std::vector<HardwareKeyDeviceInfo> devices;
    DIR* dir = opendir("/dev");
    if (!dir) {
        return devices;
    }

    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (strncmp(ent->d_name, "hidraw", 6) != 0) {
            continue;
        }
        std::string path = std::string("/dev/") + ent->d_name;
        int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }

        int desc_size = 0;
        if (ioctl(fd, HIDIOCGRDESCSIZE, &desc_size) >= 0 &&
            desc_size > 0 &&
            desc_size <= HID_MAX_DESCRIPTOR_SIZE) {
            struct hidraw_report_descriptor rpt {};
            rpt.size = static_cast<uint32_t>(desc_size);
            if (ioctl(fd, HIDIOCGRDESC, &rpt) >= 0 &&
                is_fido_hid_descriptor(rpt.value, rpt.size)) {
                char name_buf[256] {};
                std::string product = "Security Key";
                if (ioctl(fd, HIDIOCGRAWNAME(sizeof(name_buf) - 1), name_buf) > 0) {
                    name_buf[sizeof(name_buf) - 1] = '\0';
                    product = name_buf;
                }
                devices.push_back(HardwareKeyDeviceInfo{
                    .hidraw_path = path,
                    .product_name = product,
                });
            }
        }
        close(fd);
    }
    closedir(dir);

    std::sort(devices.begin(), devices.end(), [](const auto& a, const auto& b) {
        return a.hidraw_path < b.hidraw_path;
    });
    return devices;
}

class CtapHidChannel {
public:
    CtapHidChannel() = default;
    ~CtapHidChannel() { close_device(); }

    CtapHidChannel(const CtapHidChannel&) = delete;
    CtapHidChannel& operator=(const CtapHidChannel&) = delete;

    bool open_and_init(const std::string& hidraw_path,
                       const std::atomic<bool>& cancelled,
                       std::string* error_out = nullptr)
    {
        close_device();
        fd_ = open(hidraw_path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd_ < 0) {
            if (error_out) {
                *error_out = std::string("Cannot open ") + hidraw_path + ": " + strerror(errno);
            }
            return false;
        }

        std::array<uint8_t, 8> nonce {};
        if (RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) != 1) {
            if (error_out) {
                *error_out = "OpenSSL RAND_bytes failed";
            }
            close_device();
            return false;
        }

        std::array<uint8_t, 4> broadcast = {0xFF, 0xFF, 0xFF, 0xFF};
        std::vector<uint8_t> init_payload(nonce.begin(), nonce.end());
        if (!send_command(broadcast, kCtapCmdInit, init_payload)) {
            if (error_out) {
                *error_out = "CTAPHID_INIT write failed";
            }
            close_device();
            return false;
        }

        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        while (!cancelled.load(std::memory_order_relaxed)) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                break;
            }
            auto rem_ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            std::array<uint8_t, 64> pkt {};
            if (!read_packet(pkt, std::min(rem_ms, 150), cancelled)) {
                continue;
            }
            if (memcmp(pkt.data(), broadcast.data(), 4) != 0 || pkt[4] != kCtapCmdInit) {
                continue;
            }
            uint16_t len = (static_cast<uint16_t>(pkt[5]) << 8) | static_cast<uint16_t>(pkt[6]);
            if (len < 17) {
                continue;
            }
            if (memcmp(pkt.data() + 7, nonce.data(), 8) != 0) {
                continue;
            }
            memcpy(cid_.data(), pkt.data() + 15, 4);
            initialized_ = true;
            return true;
        }

        if (error_out) {
            *error_out = "CTAPHID_INIT timed out";
        }
        close_device();
        return false;
    }

    void send_cancel()
    {
        if (fd_ >= 0 && initialized_) {
            send_command(cid_, kCtapCmdCancel, {});
        }
    }

    void close_device()
    {
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
        initialized_ = false;
    }

    // Sends a raw U2F extended APDU over CTAPHID_MSG and splits out payload + 2-byte SW.
    bool transceive_u2f_apdu(const std::vector<uint8_t>& apdu,
                             std::vector<uint8_t>& resp_data,
                             uint16_t& sw,
                             const std::atomic<bool>& cancelled,
                             int timeout_ms = 2000)
    {
        resp_data.clear();
        sw = 0;
        if (fd_ < 0 || !initialized_) {
            return false;
        }

        if (!send_command(cid_, kCtapCmdMsg, apdu)) {
            return false;
        }

        std::vector<uint8_t> raw_resp;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        bool got_init = false;
        size_t expected_len = 0;
        uint8_t expected_seq = 0;

        while (!cancelled.load(std::memory_order_relaxed)) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return false;
            }
            auto rem_ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());

            std::array<uint8_t, 64> pkt {};
            if (!read_packet(pkt, std::min(rem_ms, 120), cancelled)) {
                continue;
            }
            if (memcmp(pkt.data(), cid_.data(), 4) != 0) {
                continue;
            }

            if (!got_init) {
                uint8_t cmd = pkt[4];
                if (cmd == kCtapCmdKeepalive) {
                    // Device is processing or awaiting user touch; extend deadline slightly.
                    deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
                    continue;
                }
                if (cmd == kCtapCmdError) {
                    return false;
                }
                if (cmd != kCtapCmdMsg) {
                    continue;
                }
                expected_len = (static_cast<size_t>(pkt[5]) << 8) | static_cast<size_t>(pkt[6]);
                if (expected_len > 7609) {
                    return false;
                }
                got_init = true;
                raw_resp.reserve(expected_len);
                size_t chunk = std::min<size_t>(57, expected_len);
                raw_resp.insert(raw_resp.end(), pkt.data() + 7, pkt.data() + 7 + chunk);
                expected_seq = 0;
            } else {
                uint8_t seq = pkt[4];
                if (seq & 0x80) {
                    if (seq == kCtapCmdKeepalive) {
                        continue;
                    }
                    return false;
                }
                if (seq != expected_seq) {
                    return false;
                }
                ++expected_seq;
                size_t remaining = expected_len - raw_resp.size();
                size_t chunk = std::min<size_t>(59, remaining);
                raw_resp.insert(raw_resp.end(), pkt.data() + 5, pkt.data() + 5 + chunk);
            }

            if (got_init && raw_resp.size() >= expected_len) {
                if (raw_resp.size() < 2) {
                    return false;
                }
                sw = (static_cast<uint16_t>(raw_resp[raw_resp.size() - 2]) << 8) |
                     static_cast<uint16_t>(raw_resp[raw_resp.size() - 1]);
                resp_data.assign(raw_resp.begin(), raw_resp.end() - 2);
                return true;
            }
        }
        return false;
    }

private:
    bool write_packet(const std::array<uint8_t, 64>& pkt)
    {
        std::array<uint8_t, 65> wire {};
        wire[0] = 0x00; // HID Report ID 0
        memcpy(wire.data() + 1, pkt.data(), 64);

        ssize_t n = write(fd_, wire.data(), wire.size());
        return n == static_cast<ssize_t>(wire.size());
    }

    bool send_command(const std::array<uint8_t, 4>& cid,
                      uint8_t cmd,
                      const std::vector<uint8_t>& payload)
    {
        if (payload.size() > 7609) {
            return false;
        }
        std::array<uint8_t, 64> pkt {};
        memcpy(pkt.data(), cid.data(), 4);
        pkt[4] = cmd;
        pkt[5] = static_cast<uint8_t>((payload.size() >> 8) & 0xFF);
        pkt[6] = static_cast<uint8_t>(payload.size() & 0xFF);

        size_t offset = std::min<size_t>(57, payload.size());
        if (offset > 0) {
            memcpy(pkt.data() + 7, payload.data(), offset);
        }
        if (!write_packet(pkt)) {
            return false;
        }

        uint8_t seq = 0;
        while (offset < payload.size()) {
            pkt.fill(0);
            memcpy(pkt.data(), cid.data(), 4);
            pkt[4] = seq++;
            size_t chunk = std::min<size_t>(59, payload.size() - offset);
            memcpy(pkt.data() + 5, payload.data() + offset, chunk);
            if (!write_packet(pkt)) {
                return false;
            }
            offset += chunk;
        }
        return true;
    }

    bool read_packet(std::array<uint8_t, 64>& pkt,
                     int timeout_ms,
                     const std::atomic<bool>& cancelled)
    {
        if (cancelled.load(std::memory_order_relaxed)) {
            return false;
        }
        struct pollfd pfd {};
        pfd.fd = fd_;
        pfd.events = POLLIN;
        int rc = poll(&pfd, 1, timeout_ms);
        if (rc <= 0 || !(pfd.revents & POLLIN)) {
            return false;
        }
        ssize_t n = read(fd_, pkt.data(), pkt.size());
        return n == static_cast<ssize_t>(pkt.size());
    }

    int fd_ = -1;
    std::array<uint8_t, 4> cid_ {};
    bool initialized_ = false;
};

std::vector<uint8_t> build_u2f_register_apdu(const std::array<uint8_t, 32>& challenge,
                                             const std::array<uint8_t, 32>& app_param)
{
    std::vector<uint8_t> apdu;
    apdu.reserve(73);
    // CLA=0x00, INS=0x01 (U2F_REGISTER), P1=0x00, P2=0x00, Extended Lc = 0x00 0x00 0x40
    apdu.push_back(0x00);
    apdu.push_back(0x01);
    apdu.push_back(0x00);
    apdu.push_back(0x00);
    apdu.push_back(0x00);
    apdu.push_back(0x00);
    apdu.push_back(0x40);
    apdu.insert(apdu.end(), challenge.begin(), challenge.end());
    apdu.insert(apdu.end(), app_param.begin(), app_param.end());
    // Extended Le = 0x00 0x00 (max)
    apdu.push_back(0x00);
    apdu.push_back(0x00);
    return apdu;
}

std::vector<uint8_t> build_u2f_authenticate_apdu(uint8_t control_p1,
                                                 const std::array<uint8_t, 32>& challenge,
                                                 const std::array<uint8_t, 32>& app_param,
                                                 const std::vector<uint8_t>& key_handle)
{
    const size_t data_len = 32 + 32 + 1 + key_handle.size();
    std::vector<uint8_t> apdu;
    apdu.reserve(7 + data_len + 2);
    // CLA=0x00, INS=0x02 (U2F_AUTHENTICATE), P1=control_p1, P2=0x00, Extended Lc
    apdu.push_back(0x00);
    apdu.push_back(0x02);
    apdu.push_back(control_p1);
    apdu.push_back(0x00);
    apdu.push_back(0x00);
    apdu.push_back(static_cast<uint8_t>((data_len >> 8) & 0xFF));
    apdu.push_back(static_cast<uint8_t>(data_len & 0xFF));
    apdu.insert(apdu.end(), challenge.begin(), challenge.end());
    apdu.insert(apdu.end(), app_param.begin(), app_param.end());
    apdu.push_back(static_cast<uint8_t>(key_handle.size()));
    apdu.insert(apdu.end(), key_handle.begin(), key_handle.end());
    // Extended Le = 0x00 0x00
    apdu.push_back(0x00);
    apdu.push_back(0x00);
    return apdu;
}

void sleep_interruptible_ms(int total_ms, const std::atomic<bool>& cancelled)
{
    int elapsed = 0;
    while (elapsed < total_ms && !cancelled.load(std::memory_order_relaxed)) {
        int step = std::min(50, total_ms - elapsed);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        elapsed += step;
    }
}

// Finds which paired key (if any) belongs to the given opened CTAPHID channel via P1=0x07 check-only.
std::optional<size_t> find_matching_paired_key_index(CtapHidChannel& chan,
                                                     const std::vector<PairedFidoKey>& keys,
                                                     const std::atomic<bool>& cancelled)
{
    if (keys.empty()) {
        return std::nullopt;
    }
    const auto app_param = get_app_param();
    std::array<uint8_t, 32> dummy_challenge {};
    for (size_t i = 0; i < keys.size(); ++i) {
        if (cancelled.load(std::memory_order_relaxed)) {
            return std::nullopt;
        }
        auto apdu = build_u2f_authenticate_apdu(0x07 /* check-only */,
                                                dummy_challenge,
                                                app_param,
                                                keys[i].key_handle);
        std::vector<uint8_t> resp;
        uint16_t sw = 0;
        if (chan.transceive_u2f_apdu(apdu, resp, sw, cancelled, 1000)) {
            // U2F spec: check-only returns 0x6985 ("test of user presence required") if key handle is valid!
            if (sw == 0x6985 || sw == 0x9000) {
                return i;
            }
        }
    }
    return std::nullopt;
}

// ============================================================================
// Auth Dialog Session State (coordinates PAM + fprintd + YubiKey simultaneously)
// ============================================================================

struct AuthSession : std::enable_shared_from_this<AuthSession> {
    UserAuthRequest request;
    UserAuthCallback callback;

    std::atomic<bool> cancelled {false};
    std::atomic<bool> finished {false};
    std::atomic<bool> pam_in_flight {false};
    std::atomic<bool> pairing_mode {false};

    // Main-thread-only GTK widgets (cleared when dialog closes)
    AdwDialog* dialog = nullptr;
    GtkWidget* hw_chip_box = nullptr;
    GtkLabel* hw_chip_label = nullptr;
    GtkWidget* fp_chip_box = nullptr;
    GtkLabel* fp_chip_label = nullptr;
    GtkWidget* password_section = nullptr;
    GtkPasswordEntry* password_entry = nullptr;
    GtkCheckButton* pair_key_checkbox = nullptr;
    GtkLabel* error_label = nullptr;
    GtkButton* cancel_button = nullptr;
    GtkButton* unlock_button = nullptr;
    GtkSpinner* unlock_spinner = nullptr;
    bool dialog_closed = false;

    // Detected unpaired hardware key available for pairing after PAM password succeeds
    std::string unpaired_hidraw_path;
    std::string unpaired_product_name;

    // fprintd D-Bus state (main-thread-only)
    GDBusConnection* sys_bus = nullptr;
    std::string fprint_device_path;
    guint fprint_signal_sub_id = 0;
    bool fprint_claimed = false;
    bool fprint_verifying = false;
    int fprint_retries = 0;
};

template <typename Fn>
void run_on_main_thread(std::shared_ptr<AuthSession> session, Fn&& fn)
{
    struct Payload {
        std::shared_ptr<AuthSession> session;
        Fn fn;
    };
    auto* payload = new Payload{std::move(session), std::forward<Fn>(fn)};
    g_idle_add_full(
        G_PRIORITY_DEFAULT,
        [](gpointer user_data) -> gboolean {
            auto* p = static_cast<Payload*>(user_data);
            p->fn(*p->session);
            return G_SOURCE_REMOVE;
        },
        payload,
        [](gpointer user_data) {
            delete static_cast<Payload*>(user_data);
        });
}

void cleanup_fprintd_main(AuthSession& s)
{
    if (s.sys_bus && s.fprint_signal_sub_id != 0) {
        g_dbus_connection_signal_unsubscribe(s.sys_bus, s.fprint_signal_sub_id);
        s.fprint_signal_sub_id = 0;
    }
    if (s.sys_bus && !s.fprint_device_path.empty()) {
        if (s.fprint_verifying) {
            s.fprint_verifying = false;
            g_dbus_connection_call(
                s.sys_bus,
                "net.reactivated.Fprint",
                s.fprint_device_path.c_str(),
                "net.reactivated.Fprint.Device",
                "VerifyStop",
                nullptr,
                nullptr,
                G_DBUS_CALL_FLAGS_NONE,
                2000,
                nullptr,
                nullptr,
                nullptr);
        }
        if (s.fprint_claimed) {
            s.fprint_claimed = false;
            g_dbus_connection_call(
                s.sys_bus,
                "net.reactivated.Fprint",
                s.fprint_device_path.c_str(),
                "net.reactivated.Fprint.Device",
                "Release",
                nullptr,
                nullptr,
                G_DBUS_CALL_FLAGS_NONE,
                2000,
                nullptr,
                nullptr,
                nullptr);
        }
    }
    if (s.sys_bus) {
        g_clear_object(&s.sys_bus);
    }
}

void complete_session_main(AuthSession& s, UserAuthResult result)
{
    bool expected = false;
    if (!s.finished.compare_exchange_strong(expected, true)) {
        return;
    }
    s.cancelled.store(true, std::memory_order_relaxed);
    cleanup_fprintd_main(s);

    if (s.dialog && !s.dialog_closed) {
        s.dialog_closed = true;
        adw_dialog_close(s.dialog);
    }

    auto cb = std::move(s.callback);
    if (cb) {
        cb(std::move(result));
    }
}

void set_error_text_main(AuthSession& s, const std::string& msg)
{
    if (s.dialog_closed || !s.error_label) {
        return;
    }
    if (msg.empty()) {
        gtk_widget_set_visible(GTK_WIDGET(s.error_label), FALSE);
    } else {
        gtk_label_set_text(s.error_label, msg.c_str());
        gtk_widget_set_visible(GTK_WIDGET(s.error_label), TRUE);
    }
}

// ============================================================================
// fprintd D-Bus integration (automatic if fprintd is installed & enrolled)
// ============================================================================

void fprintd_start_verify(const std::shared_ptr<AuthSession>& session);

void on_fprintd_verify_status(GDBusConnection*,
                              const gchar*,
                              const gchar*,
                              const gchar*,
                              const gchar*,
                              GVariant* parameters,
                              gpointer user_data)
{
    auto* holder = static_cast<std::shared_ptr<AuthSession>*>(user_data);
    if (!holder || !(*holder)) {
        return;
    }
    auto session = *holder;
    if (session->cancelled.load(std::memory_order_relaxed) || session->finished.load(std::memory_order_relaxed)) {
        return;
    }

    const gchar* result_str = nullptr;
    gboolean done = FALSE;
    g_variant_get(parameters, "(&sb)", &result_str, &done);
    std::string status = result_str ? result_str : "";

    if (status == "verify-match") {
        session->fprint_verifying = false;
        complete_session_main(*session, UserAuthResult{
            .verified = true,
            .method = UserAuthMethod::Fingerprint,
            .detail = "Verified with fingerprint",
        });
        return;
    }

    if (status == "verify-retry-scan" ||
        status == "verify-swipe-too-short" ||
        status == "verify-finger-not-centered" ||
        status == "verify-remove-and-retry") {
        if (!session->dialog_closed && session->fp_chip_label) {
            gtk_label_set_text(session->fp_chip_label, "Scan unclear — touch fingerprint sensor again…");
        }
        return;
    }

    if (status == "verify-no-match") {
        session->fprint_verifying = false;
        if (done) {
            set_error_text_main(*session, "Fingerprint not recognized. Try again or enter your password.");
            if (session->fprint_retries < 3) {
                ++session->fprint_retries;
                fprintd_start_verify(session);
            } else if (!session->dialog_closed && session->fp_chip_box) {
                gtk_widget_set_visible(session->fp_chip_box, FALSE);
            }
        }
        return;
    }

    if (done) {
        session->fprint_verifying = false;
        if (!session->dialog_closed && session->fp_chip_box) {
            gtk_widget_set_visible(session->fp_chip_box, FALSE);
        }
    }
}

void fprintd_start_verify(const std::shared_ptr<AuthSession>& session)
{
    if (!session->sys_bus || session->fprint_device_path.empty() ||
        session->cancelled.load(std::memory_order_relaxed) || session->dialog_closed) {
        return;
    }

    session->fprint_verifying = true;
    auto* cb_holder = new std::shared_ptr<AuthSession>(session);
    g_dbus_connection_call(
        session->sys_bus,
        "net.reactivated.Fprint",
        session->fprint_device_path.c_str(),
        "net.reactivated.Fprint.Device",
        "VerifyStart",
        g_variant_new("(s)", "any"),
        nullptr,
        G_DBUS_CALL_FLAGS_NONE,
        3000,
        nullptr,
        [](GObject* source, GAsyncResult* res, gpointer user_data) {
            std::unique_ptr<std::shared_ptr<AuthSession>> holder(
                static_cast<std::shared_ptr<AuthSession>*>(user_data));
            auto s = *holder;
            GError* err = nullptr;
            GVariant* out = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
            if (out) {
                g_variant_unref(out);
            }
            if (err) {
                g_error_free(err);
                s->fprint_verifying = false;
                if (!s->dialog_closed && s->fp_chip_box) {
                    gtk_widget_set_visible(s->fp_chip_box, FALSE);
                }
            }
        },
        cb_holder);
}

void start_fprintd_probe(const std::shared_ptr<AuthSession>& session)
{
    auto* holder = new std::shared_ptr<AuthSession>(session);
    g_bus_get(
        G_BUS_TYPE_SYSTEM,
        nullptr,
        [](GObject*, GAsyncResult* res, gpointer user_data) {
            std::unique_ptr<std::shared_ptr<AuthSession>> holder(
                static_cast<std::shared_ptr<AuthSession>*>(user_data));
            auto s = *holder;
            GError* err = nullptr;
            GDBusConnection* bus = g_bus_get_finish(res, &err);
            if (err || !bus) {
                if (err) g_error_free(err);
                return;
            }
            if (s->cancelled.load(std::memory_order_relaxed) || s->dialog_closed) {
                g_object_unref(bus);
                return;
            }
            s->sys_bus = bus;

            auto* h2 = new std::shared_ptr<AuthSession>(s);
            g_dbus_connection_call(
                bus,
                "net.reactivated.Fprint",
                "/net/reactivated/Fprint/Manager",
                "net.reactivated.Fprint.Manager",
                "GetDefaultDevice",
                nullptr,
                G_VARIANT_TYPE("(o)"),
                G_DBUS_CALL_FLAGS_NONE,
                2000,
                nullptr,
                [](GObject* source, GAsyncResult* r2, gpointer ud2) {
                    std::unique_ptr<std::shared_ptr<AuthSession>> h2(
                        static_cast<std::shared_ptr<AuthSession>*>(ud2));
                    auto s2 = *h2;
                    GError* e2 = nullptr;
                    GVariant* out = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), r2, &e2);
                    if (e2 || !out) {
                        if (e2) g_error_free(e2);
                        return;
                    }
                    const gchar* dev_path = nullptr;
                    g_variant_get(out, "(&o)", &dev_path);
                    if (dev_path && *dev_path) {
                        s2->fprint_device_path = dev_path;
                    }
                    g_variant_unref(out);

                    if (s2->fprint_device_path.empty() ||
                        s2->cancelled.load(std::memory_order_relaxed) ||
                        s2->dialog_closed) {
                        return;
                    }

                    const std::string username = get_current_username();
                    auto* h3 = new std::shared_ptr<AuthSession>(s2);
                    g_dbus_connection_call(
                        s2->sys_bus,
                        "net.reactivated.Fprint",
                        s2->fprint_device_path.c_str(),
                        "net.reactivated.Fprint.Device",
                        "ListEnrolledFingers",
                        g_variant_new("(s)", username.c_str()),
                        G_VARIANT_TYPE("(as)"),
                        G_DBUS_CALL_FLAGS_NONE,
                        2000,
                        nullptr,
                        [](GObject* src3, GAsyncResult* r3, gpointer ud3) {
                            std::unique_ptr<std::shared_ptr<AuthSession>> h3(
                                static_cast<std::shared_ptr<AuthSession>*>(ud3));
                            auto s3 = *h3;
                            GError* e3 = nullptr;
                            GVariant* out3 = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src3), r3, &e3);
                            if (e3 || !out3) {
                                if (e3) g_error_free(e3);
                                return;
                            }
                            GVariantIter* iter = nullptr;
                            g_variant_get(out3, "(as)", &iter);
                            bool has_fingers = false;
                            if (iter) {
                                const gchar* finger = nullptr;
                                if (g_variant_iter_next(iter, "&s", &finger)) {
                                    has_fingers = true;
                                }
                                g_variant_iter_free(iter);
                            }
                            g_variant_unref(out3);

                            if (!has_fingers ||
                                s3->cancelled.load(std::memory_order_relaxed) ||
                                s3->dialog_closed) {
                                return;
                            }

                            const std::string username = get_current_username();
                            auto* h4 = new std::shared_ptr<AuthSession>(s3);
                            g_dbus_connection_call(
                                s3->sys_bus,
                                "net.reactivated.Fprint",
                                s3->fprint_device_path.c_str(),
                                "net.reactivated.Fprint.Device",
                                "Claim",
                                g_variant_new("(s)", username.c_str()),
                                nullptr,
                                G_DBUS_CALL_FLAGS_NONE,
                                2000,
                                nullptr,
                                [](GObject* src4, GAsyncResult* r4, gpointer ud4) {
                                    std::unique_ptr<std::shared_ptr<AuthSession>> h4(
                                        static_cast<std::shared_ptr<AuthSession>*>(ud4));
                                    auto s4 = *h4;
                                    GError* e4 = nullptr;
                                    GVariant* out4 = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src4), r4, &e4);
                                    if (out4) g_variant_unref(out4);
                                    if (e4 || s4->cancelled.load(std::memory_order_relaxed) || s4->dialog_closed) {
                                        if (e4) g_error_free(e4);
                                        return;
                                    }

                                    s4->fprint_claimed = true;
                                    auto* sig_holder = new std::shared_ptr<AuthSession>(s4);
                                    s4->fprint_signal_sub_id = g_dbus_connection_signal_subscribe(
                                        s4->sys_bus,
                                        "net.reactivated.Fprint",
                                        "net.reactivated.Fprint.Device",
                                        "VerifyStatus",
                                        s4->fprint_device_path.c_str(),
                                        nullptr,
                                        G_DBUS_SIGNAL_FLAGS_NONE,
                                        on_fprintd_verify_status,
                                        sig_holder,
                                        [](gpointer data) {
                                            delete static_cast<std::shared_ptr<AuthSession>*>(data);
                                        });

                                    if (s4->fp_chip_box && s4->fp_chip_label) {
                                        gtk_label_set_text(s4->fp_chip_label, "Touch fingerprint sensor to verify…");
                                        gtk_widget_set_visible(s4->fp_chip_box, TRUE);
                                    }
                                    fprintd_start_verify(s4);
                                },
                                h4);
                        },
                        h3);
                },
                h2);
        },
        holder);
}

// ============================================================================
// Hardware Security Key (YubiKey / FIDO U2F) background worker
// ============================================================================

void start_hardware_key_auth_worker(const std::shared_ptr<AuthSession>& session)
{
    std::thread([session]() {
        const auto app_param = get_app_param();
        std::string last_announced_unpaired_path;
        std::string last_announced_unpaired_name;

        while (!session->cancelled.load(std::memory_order_relaxed) &&
               !session->pairing_mode.load(std::memory_order_relaxed)) {
            auto devices = discover_fido_hidraw_devices();
            if (devices.empty()) {
                sleep_interruptible_ms(750, session->cancelled);
                continue;
            }

            auto paired_keys = load_paired_fido_keys();
            bool handled_paired_device = false;
            std::optional<HardwareKeyDeviceInfo> first_unpaired;

            for (const auto& dev : devices) {
                if (session->cancelled.load(std::memory_order_relaxed) ||
                    session->pairing_mode.load(std::memory_order_relaxed)) {
                    return;
                }

                CtapHidChannel chan;
                if (!chan.open_and_init(dev.hidraw_path, session->cancelled)) {
                    continue;
                }

                auto match_idx = find_matching_paired_key_index(chan, paired_keys, session->cancelled);
                if (!match_idx.has_value()) {
                    if (!first_unpaired.has_value()) {
                        first_unpaired = dev;
                    }
                    continue;
                }

                handled_paired_device = true;
                const PairedFidoKey target_key = paired_keys[*match_idx];
                const std::string dev_name = dev.product_name;

                run_on_main_thread(session, [dev_name](AuthSession& s) {
                    if (s.dialog_closed) return;
                    if (s.hw_chip_box && s.hw_chip_label) {
                        std::string text = "Touch " + dev_name + " to verify…";
                        gtk_label_set_text(s.hw_chip_label, text.c_str());
                        gtk_widget_remove_css_class(s.hw_chip_box, "orion-auth-chip-pair");
                        gtk_widget_add_css_class(s.hw_chip_box, "orion-auth-chip-active");
                        gtk_widget_set_visible(s.hw_chip_box, TRUE);
                    }
                    if (s.pair_key_checkbox) {
                        gtk_widget_set_visible(GTK_WIDGET(s.pair_key_checkbox), FALSE);
                    }
                });

                // Fresh cryptographic challenge per verification session
                std::array<uint8_t, 32> challenge {};
                if (RAND_bytes(challenge.data(), static_cast<int>(challenge.size())) != 1) {
                    return;
                }

                auto auth_apdu = build_u2f_authenticate_apdu(0x03 /* enforce user presence */,
                                                             challenge,
                                                             app_param,
                                                             target_key.key_handle);

                while (!session->cancelled.load(std::memory_order_relaxed) &&
                       !session->pairing_mode.load(std::memory_order_relaxed)) {
                    std::vector<uint8_t> resp;
                    uint16_t sw = 0;
                    if (!chan.transceive_u2f_apdu(auth_apdu, resp, sw, session->cancelled, 1500)) {
                        // Device unplugged or I/O error — re-scan
                        break;
                    }

                    if (sw == 0x6985) {
                        // Waiting for physical touch; YubiKey LED is blinking!
                        sleep_interruptible_ms(200, session->cancelled);
                        continue;
                    }

                    if (sw == 0x9000 && resp.size() > 5) {
                        uint8_t up = resp[0];
                        uint32_t counter = (static_cast<uint32_t>(resp[1]) << 24) |
                                           (static_cast<uint32_t>(resp[2]) << 16) |
                                           (static_cast<uint32_t>(resp[3]) << 8) |
                                           static_cast<uint32_t>(resp[4]);
                        const uint8_t* sig_ptr = resp.data() + 5;
                        const size_t sig_len = resp.size() - 5;

                        bool counter_ok = (target_key.sign_count == 0)
                            ? (counter >= target_key.sign_count)
                            : (counter > target_key.sign_count);

                        if ((up & 0x01) != 0 &&
                            counter_ok &&
                            verify_u2f_signature(target_key.pubkey,
                                                 app_param,
                                                 up,
                                                 counter,
                                                 challenge,
                                                 sig_ptr,
                                                 sig_len)) {
                            // Persist updated sign counter
                            auto refreshed = load_paired_fido_keys();
                            for (auto& k : refreshed) {
                                if (k.key_handle == target_key.key_handle) {
                                    k.sign_count = counter;
                                    break;
                                }
                            }
                            save_paired_fido_keys(refreshed);

                            run_on_main_thread(session, [dev_name](AuthSession& s) {
                                complete_session_main(s, UserAuthResult{
                                    .verified = true,
                                    .method = UserAuthMethod::HardwareKey,
                                    .detail = "Verified with " + dev_name,
                                });
                            });
                            return;
                        }

                        run_on_main_thread(session, [](AuthSession& s) {
                            set_error_text_main(s, "Hardware key signature verification failed.");
                        });
                        break;
                    }

                    // Unexpected SW — wait briefly before retrying
                    sleep_interruptible_ms(500, session->cancelled);
                }

                chan.send_cancel();
                break;
            }

            if (!handled_paired_device && first_unpaired.has_value()) {
                const auto unpaired = *first_unpaired;
                if (unpaired.hidraw_path != last_announced_unpaired_path ||
                    unpaired.product_name != last_announced_unpaired_name) {
                    last_announced_unpaired_path = unpaired.hidraw_path;
                    last_announced_unpaired_name = unpaired.product_name;
                    run_on_main_thread(session, [unpaired](AuthSession& s) {
                        if (s.dialog_closed || s.pairing_mode.load(std::memory_order_relaxed)) {
                            return;
                        }
                        s.unpaired_hidraw_path = unpaired.hidraw_path;
                        s.unpaired_product_name = unpaired.product_name;
                        if (s.pair_key_checkbox) {
                            std::string lbl = "Pair " + unpaired.product_name + " for 1-tap unlock";
                            gtk_check_button_set_label(s.pair_key_checkbox, lbl.c_str());
                            gtk_widget_set_visible(GTK_WIDGET(s.pair_key_checkbox), TRUE);
                        }
                    });
                }
                sleep_interruptible_ms(1000, session->cancelled);
            } else if (!handled_paired_device) {
                if (!last_announced_unpaired_path.empty()) {
                    last_announced_unpaired_path.clear();
                    last_announced_unpaired_name.clear();
                    run_on_main_thread(session, [](AuthSession& s) {
                        if (s.dialog_closed || s.pairing_mode.load(std::memory_order_relaxed)) {
                            return;
                        }
                        s.unpaired_hidraw_path.clear();
                        s.unpaired_product_name.clear();
                        if (s.pair_key_checkbox) {
                            gtk_widget_set_visible(GTK_WIDGET(s.pair_key_checkbox), FALSE);
                        }
                    });
                }
                sleep_interruptible_ms(750, session->cancelled);
            }
        }
    }).detach();
}

void start_hardware_key_pairing_worker(const std::shared_ptr<AuthSession>& session,
                                       std::string hidraw_path,
                                       std::string product_name)
{
    session->pairing_mode.store(true, std::memory_order_relaxed);

    run_on_main_thread(session, [product_name](AuthSession& s) {
        if (s.dialog_closed) return;
        set_error_text_main(s, "");
        if (s.password_section) {
            gtk_widget_set_visible(s.password_section, FALSE);
        }
        if (s.fp_chip_box) {
            gtk_widget_set_visible(s.fp_chip_box, FALSE);
        }
        if (s.hw_chip_box && s.hw_chip_label) {
            std::string text = "Password verified! Touch " + product_name + " now to pair…";
            gtk_label_set_text(s.hw_chip_label, text.c_str());
            gtk_widget_remove_css_class(s.hw_chip_box, "orion-auth-chip-active");
            gtk_widget_add_css_class(s.hw_chip_box, "orion-auth-chip-pair");
            gtk_widget_set_visible(s.hw_chip_box, TRUE);
        }
        if (s.unlock_button) {
            gtk_widget_set_visible(GTK_WIDGET(s.unlock_button), FALSE);
        }
        if (s.cancel_button) {
            gtk_button_set_label(s.cancel_button, "Skip Pairing");
        }
    });

    std::thread([session, hidraw_path = std::move(hidraw_path), product_name = std::move(product_name)]() {
        CtapHidChannel chan;
        if (!chan.open_and_init(hidraw_path, session->cancelled)) {
            run_on_main_thread(session, [](AuthSession& s) {
                complete_session_main(s, UserAuthResult{
                    .verified = true,
                    .method = UserAuthMethod::Password,
                    .detail = "Verified with Linux password",
                });
            });
            return;
        }

        const auto app_param = get_app_param();
        std::array<uint8_t, 32> challenge {};
        if (RAND_bytes(challenge.data(), static_cast<int>(challenge.size())) != 1) {
            chan.send_cancel();
            run_on_main_thread(session, [](AuthSession& s) {
                complete_session_main(s, UserAuthResult{
                    .verified = true,
                    .method = UserAuthMethod::Password,
                    .detail = "Verified with Linux password",
                });
            });
            return;
        }

        auto reg_apdu = build_u2f_register_apdu(challenge, app_param);
        while (!session->cancelled.load(std::memory_order_relaxed)) {
            std::vector<uint8_t> resp;
            uint16_t sw = 0;
            if (!chan.transceive_u2f_apdu(reg_apdu, resp, sw, session->cancelled, 1500)) {
                break;
            }
            if (sw == 0x6985) {
                sleep_interruptible_ms(200, session->cancelled);
                continue;
            }
            if (sw == 0x9000 && resp.size() > 67 && resp[0] == 0x05 && resp[1] == 0x04) {
                const uint8_t kh_len = resp[66];
                if (kh_len > 0 && static_cast<size_t>(67 + kh_len) <= resp.size()) {
                    PairedFidoKey new_key;
                    new_key.name = product_name;
                    new_key.pubkey.assign(resp.begin() + 1, resp.begin() + 66);
                    new_key.key_handle.assign(resp.begin() + 67, resp.begin() + 67 + kh_len);
                    new_key.sign_count = 0;

                    if (validate_p256_pubkey(new_key.pubkey)) {
                        auto keys = load_paired_fido_keys();
                        keys.push_back(std::move(new_key));
                        save_paired_fido_keys(keys);
                        orion::log_info("user_auth: paired hardware security key '%s'", product_name.c_str());

                        run_on_main_thread(session, [product_name](AuthSession& s) {
                            complete_session_main(s, UserAuthResult{
                                .verified = true,
                                .method = UserAuthMethod::Password,
                                .detail = "Verified with password and paired " + product_name,
                            });
                        });
                        return;
                    }
                }
            }
            sleep_interruptible_ms(300, session->cancelled);
        }

        chan.send_cancel();
    }).detach();
}

// ============================================================================
// Password submit handler
// ============================================================================

void submit_password(const std::shared_ptr<AuthSession>& session)
{
    if (session->dialog_closed ||
        session->finished.load(std::memory_order_relaxed) ||
        session->pam_in_flight.load(std::memory_order_relaxed) ||
        session->pairing_mode.load(std::memory_order_relaxed)) {
        return;
    }

    const char* raw_pw = gtk_editable_get_text(GTK_EDITABLE(session->password_entry));
    if (!raw_pw || !*raw_pw) {
        set_error_text_main(*session, "Please enter your Linux account password.");
        gtk_widget_grab_focus(GTK_WIDGET(session->password_entry));
        return;
    }

    std::string password(raw_pw);
    const bool want_pair = session->pair_key_checkbox &&
                           gtk_widget_get_visible(GTK_WIDGET(session->pair_key_checkbox)) &&
                           gtk_check_button_get_active(session->pair_key_checkbox) &&
                           !session->unpaired_hidraw_path.empty();
    const std::string pair_path = session->unpaired_hidraw_path;
    const std::string pair_name = session->unpaired_product_name;

    session->pam_in_flight.store(true, std::memory_order_relaxed);
    set_error_text_main(*session, "");
    gtk_widget_set_sensitive(GTK_WIDGET(session->password_entry), FALSE);
    gtk_widget_set_sensitive(GTK_WIDGET(session->unlock_button), FALSE);
    if (session->unlock_spinner) {
        gtk_widget_set_visible(GTK_WIDGET(session->unlock_spinner), TRUE);
        gtk_spinner_start(session->unlock_spinner);
    }

    std::thread([session, pw = std::move(password), want_pair, pair_path, pair_name]() mutable {
        std::string err;
        bool ok = verify_linux_password(pw, &err);
        scrub_string(pw);
        if (ok) {
            orion::log_info("user_auth: Linux password verified (want_pair=%d)", want_pair ? 1 : 0);
        } else {
            orion::log_warning("user_auth: Linux password verification failed: %s", err.c_str());
        }

        run_on_main_thread(session, [ok, err = std::move(err), want_pair, pair_path, pair_name](AuthSession& s) {
            s.pam_in_flight.store(false, std::memory_order_relaxed);
            if (s.finished.load(std::memory_order_relaxed) || s.dialog_closed) {
                return;
            }
            if (s.unlock_spinner) {
                gtk_spinner_stop(s.unlock_spinner);
                gtk_widget_set_visible(GTK_WIDGET(s.unlock_spinner), FALSE);
            }

            if (ok) {
                if (want_pair) {
                    start_hardware_key_pairing_worker(s.shared_from_this(), pair_path, pair_name);
                } else {
                    complete_session_main(s, UserAuthResult{
                        .verified = true,
                        .method = UserAuthMethod::Password,
                        .detail = "Verified with Linux password",
                    });
                }
                return;
            }

            gtk_widget_set_sensitive(GTK_WIDGET(s.password_entry), TRUE);
            gtk_widget_set_sensitive(GTK_WIDGET(s.unlock_button), TRUE);
            gtk_editable_set_text(GTK_EDITABLE(s.password_entry), "");
            set_error_text_main(s, err.empty() ? "Incorrect password. Please try again." : err);
            gtk_widget_grab_focus(GTK_WIDGET(s.password_entry));
        });
    }).detach();
}

} // namespace

// ============================================================================
// Public API
// ============================================================================

bool verify_linux_password(const std::string& password, std::string* error_out)
{
    if (password.empty()) {
        if (error_out) {
            *error_out = "Password cannot be empty.";
        }
        return false;
    }

    const std::string username = get_current_username();
    if (username.empty()) {
        if (error_out) {
            *error_out = "Unable to determine current Linux user.";
        }
        return false;
    }

    PamConvPayload payload { .password = &password };
    struct pam_conv conv {
        .conv = pam_conversation_cb,
        .appdata_ptr = &payload,
    };

    static constexpr const char* kServices[] = {"system-auth", "login"};
    int last_rc = PAM_AUTH_ERR;
    std::string last_err;

    for (const char* service : kServices) {
        pam_handle_t* pamh = nullptr;
        int rc = pam_start(service, username.c_str(), &conv, &pamh);
        if (rc != PAM_SUCCESS || !pamh) {
            last_rc = rc;
            continue;
        }

        rc = pam_authenticate(pamh, PAM_SILENT);
        if (rc == PAM_SUCCESS) {
            int acct_rc = pam_acct_mgmt(pamh, PAM_SILENT);
            if (acct_rc == PAM_SUCCESS || acct_rc == PAM_NEW_AUTHTOK_REQD) {
                pam_end(pamh, rc);
                return true;
            }
            rc = acct_rc;
        }

        last_rc = rc;
        const char* msg = pam_strerror(pamh, rc);
        last_err = msg ? msg : "Authentication failed";
        pam_end(pamh, rc);

        if (rc != PAM_SERVICE_ERR) {
            break;
        }
    }

    if (error_out) {
        if (last_rc == PAM_AUTH_ERR) {
            *error_out = "Incorrect password. Please try again.";
        } else {
            *error_out = last_err.empty() ? "Authentication failed." : last_err;
        }
    }
    return false;
}

bool probe_attached_hardware_key(HardwareKeyDeviceInfo* info_out, std::string* error_out)
{
    auto devices = discover_fido_hidraw_devices();
    if (devices.empty()) {
        if (error_out) {
            *error_out = "No FIDO/U2F hidraw device detected";
        }
        return false;
    }

    std::atomic<bool> never_cancel {false};
    for (const auto& dev : devices) {
        CtapHidChannel chan;
        std::string err;
        if (chan.open_and_init(dev.hidraw_path, never_cancel, &err)) {
            if (info_out) {
                *info_out = dev;
            }
            return true;
        }
        if (error_out) {
            *error_out = err;
        }
    }
    return false;
}

void authenticate_user_async(UserAuthRequest request, UserAuthCallback callback)
{
    auto session = std::make_shared<AuthSession>();
    session->request = std::move(request);
    session->callback = std::move(callback);

    AdwDialog* dialog = adw_dialog_new();
    adw_dialog_set_title(dialog, session->request.title.empty() ? "Verify Identity" : session->request.title.c_str());
    adw_dialog_set_content_width(dialog, 396);
    adw_dialog_set_can_close(dialog, TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(dialog), "orion-auth-dialog");
    session->dialog = dialog;

    GtkWidget* root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_set_margin_top(root_box, 22);
    gtk_widget_set_margin_bottom(root_box, 20);
    gtk_widget_set_margin_start(root_box, 22);
    gtk_widget_set_margin_end(root_box, 22);

    // Header: lock icon + title + site/account subtitle
    GtkWidget* header_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_halign(header_box, GTK_ALIGN_CENTER);

    GtkWidget* lock_icon = gtk_image_new_from_icon_name("channel-secure-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(lock_icon), 32);
    gtk_widget_add_css_class(lock_icon, "orion-auth-icon");
    gtk_box_append(GTK_BOX(header_box), lock_icon);

    GtkWidget* title_label = gtk_label_new(
        session->request.title.empty() ? "Authentication Required" : session->request.title.c_str());
    gtk_label_set_wrap(GTK_LABEL(title_label), TRUE);
    gtk_label_set_justify(GTK_LABEL(title_label), GTK_JUSTIFY_CENTER);
    gtk_widget_add_css_class(title_label, "orion-auth-title");
    gtk_box_append(GTK_BOX(header_box), title_label);

    if (!session->request.subtitle.empty()) {
        GtkWidget* sub_label = gtk_label_new(session->request.subtitle.c_str());
        gtk_label_set_wrap(GTK_LABEL(sub_label), TRUE);
        gtk_label_set_ellipsize(GTK_LABEL(sub_label), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_max_width_chars(GTK_LABEL(sub_label), 42);
        gtk_label_set_justify(GTK_LABEL(sub_label), GTK_JUSTIFY_CENTER);
        gtk_widget_add_css_class(sub_label, "orion-auth-subtitle");
        gtk_box_append(GTK_BOX(header_box), sub_label);
    }
    gtk_box_append(GTK_BOX(root_box), header_box);

    // Hardware key live chip (shown automatically if paired YubiKey is attached or during pairing)
    GtkWidget* hw_chip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(hw_chip, "orion-auth-chip");
    gtk_widget_add_css_class(hw_chip, "orion-auth-chip-active");
    gtk_widget_set_visible(hw_chip, FALSE);
    GtkWidget* hw_icon = gtk_image_new_from_icon_name("security-high-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(hw_icon), 18);
    GtkWidget* hw_lbl = gtk_label_new("Touch your security key to verify…");
    gtk_label_set_xalign(GTK_LABEL(hw_lbl), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(hw_lbl), TRUE);
    gtk_widget_set_hexpand(hw_lbl, TRUE);
    GtkWidget* hw_spin = gtk_spinner_new();
    gtk_spinner_start(GTK_SPINNER(hw_spin));
    gtk_box_append(GTK_BOX(hw_chip), hw_icon);
    gtk_box_append(GTK_BOX(hw_chip), hw_lbl);
    gtk_box_append(GTK_BOX(hw_chip), hw_spin);
    gtk_box_append(GTK_BOX(root_box), hw_chip);
    session->hw_chip_box = hw_chip;
    session->hw_chip_label = GTK_LABEL(hw_lbl);

    // Fingerprint live chip (shown automatically if fprintd has enrolled fingers)
    GtkWidget* fp_chip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(fp_chip, "orion-auth-chip");
    gtk_widget_add_css_class(fp_chip, "orion-auth-chip-active");
    gtk_widget_set_visible(fp_chip, FALSE);
    GtkWidget* fp_icon = gtk_image_new_from_icon_name("auth-fingerprint-symbolic");
    gtk_image_set_pixel_size(GTK_IMAGE(fp_icon), 18);
    GtkWidget* fp_lbl = gtk_label_new("Touch fingerprint sensor to verify…");
    gtk_label_set_xalign(GTK_LABEL(fp_lbl), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(fp_lbl), TRUE);
    gtk_widget_set_hexpand(fp_lbl, TRUE);
    GtkWidget* fp_spin = gtk_spinner_new();
    gtk_spinner_start(GTK_SPINNER(fp_spin));
    gtk_box_append(GTK_BOX(fp_chip), fp_icon);
    gtk_box_append(GTK_BOX(fp_chip), fp_lbl);
    gtk_box_append(GTK_BOX(fp_chip), fp_spin);
    gtk_box_append(GTK_BOX(root_box), fp_chip);
    session->fp_chip_box = fp_chip;
    session->fp_chip_label = GTK_LABEL(fp_lbl);

    // Password input section
    GtkWidget* pw_section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget* pw_entry = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(pw_entry), TRUE);
    g_object_set(pw_entry, "placeholder-text", "Enter Linux account password", nullptr);
    gtk_widget_add_css_class(pw_entry, "orion-auth-entry");
    gtk_box_append(GTK_BOX(pw_section), pw_entry);

    GtkWidget* pair_cb = gtk_check_button_new_with_label("Pair attached security key for 1-tap unlock");
    gtk_widget_add_css_class(pair_cb, "orion-auth-check");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(pair_cb), TRUE);
    gtk_widget_set_visible(pair_cb, FALSE);
    gtk_box_append(GTK_BOX(pw_section), pair_cb);

    gtk_box_append(GTK_BOX(root_box), pw_section);
    session->password_section = pw_section;
    session->password_entry = GTK_PASSWORD_ENTRY(pw_entry);
    session->pair_key_checkbox = GTK_CHECK_BUTTON(pair_cb);

    // Error feedback label
    GtkWidget* err_lbl = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(err_lbl), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(err_lbl), TRUE);
    gtk_widget_add_css_class(err_lbl, "orion-auth-error");
    gtk_widget_set_visible(err_lbl, FALSE);
    gtk_box_append(GTK_BOX(root_box), err_lbl);
    session->error_label = GTK_LABEL(err_lbl);

    // Action buttons
    GtkWidget* btn_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_halign(btn_box, GTK_ALIGN_END);
    gtk_widget_set_margin_top(btn_box, 4);

    GtkWidget* cancel_btn = gtk_button_new_with_label("Cancel");
    gtk_box_append(GTK_BOX(btn_box), cancel_btn);
    session->cancel_button = GTK_BUTTON(cancel_btn);

    GtkWidget* unlock_content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* unlock_spin = gtk_spinner_new();
    gtk_widget_set_visible(unlock_spin, FALSE);
    const std::string action_text = session->request.action_label.empty()
        ? "Unlock"
        : session->request.action_label;
    GtkWidget* unlock_lbl = gtk_label_new(action_text.c_str());
    gtk_box_append(GTK_BOX(unlock_content), unlock_spin);
    gtk_box_append(GTK_BOX(unlock_content), unlock_lbl);

    GtkWidget* unlock_btn = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(unlock_btn), unlock_content);
    gtk_widget_add_css_class(unlock_btn, "suggested-action");
    gtk_box_append(GTK_BOX(btn_box), unlock_btn);
    session->unlock_button = GTK_BUTTON(unlock_btn);
    session->unlock_spinner = GTK_SPINNER(unlock_spin);

    gtk_box_append(GTK_BOX(root_box), btn_box);
    adw_dialog_set_child(dialog, root_box);
    adw_dialog_set_focus(dialog, pw_entry);

    // Wire signals using heap-allocated shared_ptr holders freed cleanly on disconnect
    auto connect_session_signal = [&](gpointer instance, const char* signal, GCallback cb) {
        auto* holder = new std::shared_ptr<AuthSession>(session);
        g_signal_connect_data(
            instance,
            signal,
            cb,
            holder,
            [](gpointer data, GClosure*) {
                delete static_cast<std::shared_ptr<AuthSession>*>(data);
            },
            G_CONNECT_DEFAULT);
    };

    connect_session_signal(
        pw_entry,
        "activate",
        G_CALLBACK(+[](GtkPasswordEntry*, gpointer user_data) {
            auto& s = *static_cast<std::shared_ptr<AuthSession>*>(user_data);
            submit_password(s);
        }));

    connect_session_signal(
        unlock_btn,
        "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer user_data) {
            auto& s = *static_cast<std::shared_ptr<AuthSession>*>(user_data);
            submit_password(s);
        }));

    connect_session_signal(
        cancel_btn,
        "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer user_data) {
            auto& s = *static_cast<std::shared_ptr<AuthSession>*>(user_data);
            if (s->pairing_mode.load(std::memory_order_relaxed)) {
                // PAM already succeeded; "Skip Pairing" completes authentication cleanly!
                complete_session_main(*s, UserAuthResult{
                    .verified = true,
                    .method = UserAuthMethod::Password,
                    .detail = "Verified with Linux password",
                });
            } else {
                complete_session_main(*s, UserAuthResult{
                    .verified = false,
                    .method = UserAuthMethod::None,
                    .detail = "Cancelled by user",
                });
            }
        }));

    connect_session_signal(
        dialog,
        "closed",
        G_CALLBACK(+[](AdwDialog*, gpointer user_data) {
            auto& s = *static_cast<std::shared_ptr<AuthSession>*>(user_data);
            s->dialog_closed = true;
            s->dialog = nullptr;
            if (s->pairing_mode.load(std::memory_order_relaxed)) {
                complete_session_main(*s, UserAuthResult{
                    .verified = true,
                    .method = UserAuthMethod::Password,
                    .detail = "Verified with Linux password",
                });
            } else {
                complete_session_main(*s, UserAuthResult{
                    .verified = false,
                    .method = UserAuthMethod::None,
                    .detail = "Cancelled by user",
                });
            }
        }));

    // Start hardware security key & fingerprint probes concurrently
    start_hardware_key_auth_worker(session);
    start_fprintd_probe(session);

    adw_dialog_present(dialog, session->request.parent);
}

} // namespace orion::auth
