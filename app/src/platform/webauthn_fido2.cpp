#include "webauthn_fido2.h"

#include <common/src/log.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/hidraw.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace orion::webauthn {

namespace {

constexpr uint8_t kCtapHidCmdMsg       = 0x83;
constexpr uint8_t kCtapHidCmdInit      = 0x86;
constexpr uint8_t kCtapHidCmdCbor      = 0x90;
constexpr uint8_t kCtapHidCmdCancel    = 0x91;
constexpr uint8_t kCtapHidCmdKeepalive = 0xBB;
constexpr uint8_t kCtapHidCmdError     = 0xBF;

constexpr uint8_t kCtap2CmdMakeCredential   = 0x01;
constexpr uint8_t kCtap2CmdGetAssertion     = 0x02;
constexpr uint8_t kCtap2CmdGetInfo          = 0x04;
constexpr uint8_t kCtap2CmdClientPin        = 0x06;
constexpr uint8_t kCtap2CmdGetNextAssertion = 0x08;

constexpr uint8_t kCtap2Ok                    = 0x00;
constexpr uint8_t kCtap2ErrCredentialExcluded = 0x19;
constexpr uint8_t kCtap2ErrUnsupportedAlg     = 0x26;
constexpr uint8_t kCtap2ErrOperationDenied    = 0x27;
constexpr uint8_t kCtap2ErrKeyStoreFull       = 0x28;
constexpr uint8_t kCtap2ErrUnsupportedOption  = 0x2B;
constexpr uint8_t kCtap2ErrInvalidOption      = 0x2C;
constexpr uint8_t kCtap2ErrKeepaliveCancel    = 0x2D;
constexpr uint8_t kCtap2ErrNoCredentials      = 0x2E;
constexpr uint8_t kCtap2ErrPinInvalid         = 0x31;
constexpr uint8_t kCtap2ErrPinBlocked         = 0x32;
constexpr uint8_t kCtap2ErrPinAuthInvalid     = 0x33;
constexpr uint8_t kCtap2ErrPinAuthBlocked     = 0x34;
constexpr uint8_t kCtap2ErrPinNotSet          = 0x35;
constexpr uint8_t kCtap2ErrPinRequired        = 0x36; // Also PUAT_REQUIRED in CTAP 2.1
constexpr uint8_t kCtap2ErrActionTimeout      = 0x3A;

// ============================================================================
// Minimal RFC 8949 CBOR value / encoder / decoder
// ============================================================================

struct CborValue;
using CborArray = std::vector<CborValue>;
using CborMap = std::vector<std::pair<CborValue, CborValue>>;

struct CborValue {
    enum class Kind { Null, Bool, Int, Bytes, Text, Array, Map };
    Kind kind = Kind::Null;
    bool bool_val = false;
    int64_t int_val = 0;
    std::vector<uint8_t> bytes_val;
    std::string text_val;
    CborArray array_val;
    CborMap map_val;

    static CborValue make_int(int64_t v) { CborValue c; c.kind = Kind::Int; c.int_val = v; return c; }
    static CborValue make_bool(bool v) { CborValue c; c.kind = Kind::Bool; c.bool_val = v; return c; }
    static CborValue make_bytes(std::vector<uint8_t> v) { CborValue c; c.kind = Kind::Bytes; c.bytes_val = std::move(v); return c; }
    static CborValue make_text(std::string v) { CborValue c; c.kind = Kind::Text; c.text_val = std::move(v); return c; }
    static CborValue make_array(CborArray v = {}) { CborValue c; c.kind = Kind::Array; c.array_val = std::move(v); return c; }
    static CborValue make_map(CborMap v = {}) { CborValue c; c.kind = Kind::Map; c.map_val = std::move(v); return c; }

    const CborValue* map_get_int(int64_t key) const
    {
        if (kind != Kind::Map) return nullptr;
        for (const auto& [k, v] : map_val) {
            if (k.kind == Kind::Int && k.int_val == key) return &v;
        }
        return nullptr;
    }

    const CborValue* map_get_text(const std::string& key) const
    {
        if (kind != Kind::Map) return nullptr;
        for (const auto& [k, v] : map_val) {
            if (k.kind == Kind::Text && k.text_val == key) return &v;
        }
        return nullptr;
    }
};

void cbor_encode_head(std::vector<uint8_t>& out, uint8_t major, uint64_t val)
{
    uint8_t mt = static_cast<uint8_t>(major << 5);
    if (val < 24) {
        out.push_back(static_cast<uint8_t>(mt | val));
    } else if (val <= 0xFF) {
        out.push_back(static_cast<uint8_t>(mt | 24));
        out.push_back(static_cast<uint8_t>(val));
    } else if (val <= 0xFFFF) {
        out.push_back(static_cast<uint8_t>(mt | 25));
        out.push_back(static_cast<uint8_t>((val >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(val & 0xFF));
    } else if (val <= 0xFFFFFFFFULL) {
        out.push_back(static_cast<uint8_t>(mt | 26));
        out.push_back(static_cast<uint8_t>((val >> 24) & 0xFF));
        out.push_back(static_cast<uint8_t>((val >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((val >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(val & 0xFF));
    } else {
        out.push_back(static_cast<uint8_t>(mt | 27));
        for (int shift = 56; shift >= 0; shift -= 8) {
            out.push_back(static_cast<uint8_t>((val >> shift) & 0xFF));
        }
    }
}

void cbor_encode(std::vector<uint8_t>& out, const CborValue& v)
{
    switch (v.kind) {
        case CborValue::Kind::Null:
            out.push_back(0xF6);
            break;
        case CborValue::Kind::Bool:
            out.push_back(v.bool_val ? 0xF5 : 0xF4);
            break;
        case CborValue::Kind::Int:
            if (v.int_val >= 0) {
                cbor_encode_head(out, 0, static_cast<uint64_t>(v.int_val));
            } else {
                cbor_encode_head(out, 1, static_cast<uint64_t>(-1 - v.int_val));
            }
            break;
        case CborValue::Kind::Bytes:
            cbor_encode_head(out, 2, v.bytes_val.size());
            out.insert(out.end(), v.bytes_val.begin(), v.bytes_val.end());
            break;
        case CborValue::Kind::Text:
            cbor_encode_head(out, 3, v.text_val.size());
            out.insert(out.end(), v.text_val.begin(), v.text_val.end());
            break;
        case CborValue::Kind::Array:
            cbor_encode_head(out, 4, v.array_val.size());
            for (const auto& elem : v.array_val) {
                cbor_encode(out, elem);
            }
            break;
        case CborValue::Kind::Map: {
            // CTAP2 canonical ordering: sort by encoded key byte length, then lexicographically
            struct EncPair {
                std::vector<uint8_t> key_bytes;
                const CborValue* val;
            };
            std::vector<EncPair> pairs;
            pairs.reserve(v.map_val.size());
            for (const auto& [k, val] : v.map_val) {
                std::vector<uint8_t> kb;
                cbor_encode(kb, k);
                pairs.push_back({std::move(kb), &val});
            }
            std::sort(pairs.begin(), pairs.end(), [](const EncPair& a, const EncPair& b) {
                if (a.key_bytes.size() != b.key_bytes.size()) {
                    return a.key_bytes.size() < b.key_bytes.size();
                }
                return a.key_bytes < b.key_bytes;
            });
            cbor_encode_head(out, 5, pairs.size());
            for (const auto& p : pairs) {
                out.insert(out.end(), p.key_bytes.begin(), p.key_bytes.end());
                cbor_encode(out, *p.val);
            }
            break;
        }
    }
}

bool cbor_read_uint(const uint8_t* data, size_t len, size_t& pos, uint8_t ai, uint64_t& val)
{
    if (ai < 24) {
        val = ai;
        return true;
    }
    if (ai == 24) {
        if (pos + 1 > len) return false;
        val = data[pos++];
        return true;
    }
    if (ai == 25) {
        if (pos + 2 > len) return false;
        val = (static_cast<uint64_t>(data[pos]) << 8) | data[pos + 1];
        pos += 2;
        return true;
    }
    if (ai == 26) {
        if (pos + 4 > len) return false;
        val = (static_cast<uint64_t>(data[pos]) << 24) |
              (static_cast<uint64_t>(data[pos + 1]) << 16) |
              (static_cast<uint64_t>(data[pos + 2]) << 8) |
              static_cast<uint64_t>(data[pos + 3]);
        pos += 4;
        return true;
    }
    if (ai == 27) {
        if (pos + 8 > len) return false;
        val = 0;
        for (int i = 0; i < 8; ++i) {
            val = (val << 8) | data[pos++];
        }
        return true;
    }
    return false;
}

bool cbor_decode_item(const uint8_t* data, size_t len, size_t& pos, CborValue& out, int depth = 0)
{
    if (pos >= len || depth > 24) return false;
    uint8_t initial = data[pos++];
    uint8_t major = initial >> 5;
    uint8_t ai = initial & 0x1F;

    if (major == 0) {
        uint64_t v = 0;
        if (!cbor_read_uint(data, len, pos, ai, v)) return false;
        out = CborValue::make_int(static_cast<int64_t>(v));
        return true;
    }
    if (major == 1) {
        uint64_t v = 0;
        if (!cbor_read_uint(data, len, pos, ai, v)) return false;
        out = CborValue::make_int(-1 - static_cast<int64_t>(v));
        return true;
    }
    if (major == 2) {
        uint64_t n = 0;
        if (!cbor_read_uint(data, len, pos, ai, n) || n > len - pos) return false;
        out = CborValue::make_bytes(std::vector<uint8_t>(data + pos, data + pos + n));
        pos += static_cast<size_t>(n);
        return true;
    }
    if (major == 3) {
        uint64_t n = 0;
        if (!cbor_read_uint(data, len, pos, ai, n) || n > len - pos) return false;
        out = CborValue::make_text(std::string(reinterpret_cast<const char*>(data + pos), static_cast<size_t>(n)));
        pos += static_cast<size_t>(n);
        return true;
    }
    if (major == 4) {
        uint64_t count = 0;
        if (!cbor_read_uint(data, len, pos, ai, count) || count > 4096) return false;
        CborArray arr;
        arr.reserve(static_cast<size_t>(count));
        for (uint64_t i = 0; i < count; ++i) {
            CborValue elem;
            if (!cbor_decode_item(data, len, pos, elem, depth + 1)) return false;
            arr.push_back(std::move(elem));
        }
        out = CborValue::make_array(std::move(arr));
        return true;
    }
    if (major == 5) {
        uint64_t count = 0;
        if (!cbor_read_uint(data, len, pos, ai, count) || count > 4096) return false;
        CborMap mp;
        mp.reserve(static_cast<size_t>(count));
        for (uint64_t i = 0; i < count; ++i) {
            CborValue k, v;
            if (!cbor_decode_item(data, len, pos, k, depth + 1)) return false;
            if (!cbor_decode_item(data, len, pos, v, depth + 1)) return false;
            mp.emplace_back(std::move(k), std::move(v));
        }
        out = CborValue::make_map(std::move(mp));
        return true;
    }
    if (major == 6) {
        uint64_t tag = 0;
        if (!cbor_read_uint(data, len, pos, ai, tag)) return false;
        return cbor_decode_item(data, len, pos, out, depth + 1);
    }
    if (major == 7) {
        if (ai == 20) { out = CborValue::make_bool(false); return true; }
        if (ai == 21) { out = CborValue::make_bool(true); return true; }
        if (ai == 22 || ai == 23) { out = CborValue{}; return true; }
        if (ai == 24) { if (pos + 1 > len) return false; pos += 1; out = CborValue{}; return true; }
        if (ai == 25) { if (pos + 2 > len) return false; pos += 2; out = CborValue{}; return true; }
        if (ai == 26) { if (pos + 4 > len) return false; pos += 4; out = CborValue{}; return true; }
        if (ai == 27) { if (pos + 8 > len) return false; pos += 8; out = CborValue{}; return true; }
        out = CborValue{};
        return true;
    }
    return false;
}

std::optional<CborValue> cbor_decode(const uint8_t* data, size_t len)
{
    size_t pos = 0;
    CborValue val;
    if (!cbor_decode_item(data, len, pos, val)) {
        return std::nullopt;
    }
    return val;
}

// ============================================================================
// HID Usage Page 0xF1D0 detection & CTAPHID channel
// ============================================================================

bool is_fido_hid_descriptor(const uint8_t* desc, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint8_t prefix = desc[i];
        if (prefix == 0xFE) {
            if (i + 2 >= len) break;
            i += 3 + static_cast<size_t>(desc[i + 1]);
            continue;
        }
        uint8_t size_code = prefix & 0x03;
        size_t data_size = (size_code == 3) ? 4 : size_code;
        uint8_t type = (prefix >> 2) & 0x03;
        uint8_t tag = (prefix >> 4) & 0x0F;
        if (i + 1 + data_size > len) break;
        if (type == 1 && tag == 0 && data_size == 2) {
            uint16_t usage_page = static_cast<uint16_t>(desc[i + 1]) |
                                  (static_cast<uint16_t>(desc[i + 2]) << 8);
            if (usage_page == 0xF1D0) return true;
        }
        i += 1 + data_size;
    }
    return false;
}

class Fido2HidChannel {
public:
    ~Fido2HidChannel() { close_dev(); }

    bool open_and_init(const std::string& path, const std::atomic<bool>& cancelled)
    {
        close_dev();
        fd_ = open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd_ < 0) return false;

        std::array<uint8_t, 8> nonce {};
        if (RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) != 1) {
            close_dev();
            return false;
        }

        std::array<uint8_t, 4> bcast = {0xFF, 0xFF, 0xFF, 0xFF};
        std::vector<uint8_t> init_payload(nonce.begin(), nonce.end());
        if (!send_command(bcast, kCtapHidCmdInit, init_payload)) {
            close_dev();
            return false;
        }

        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
        while (!cancelled.load(std::memory_order_relaxed)) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) break;
            int rem = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            std::array<uint8_t, 64> pkt {};
            if (!read_packet(pkt, std::min(rem, 120), cancelled)) continue;
            if (memcmp(pkt.data(), bcast.data(), 4) != 0 || pkt[4] != kCtapHidCmdInit) continue;
            uint16_t len = (static_cast<uint16_t>(pkt[5]) << 8) | pkt[6];
            if (len < 17) continue;
            if (memcmp(pkt.data() + 7, nonce.data(), 8) != 0) continue;
            memcpy(cid_.data(), pkt.data() + 15, 4);
            caps_ = pkt[23];
            initialized_ = true;
            return true;
        }
        close_dev();
        return false;
    }

    bool supports_cbor() const { return (caps_ & 0x04) != 0; }

    void send_cancel()
    {
        if (fd_ >= 0 && initialized_) {
            send_command(cid_, kCtapHidCmdCancel, {});
        }
    }

    void close_dev()
    {
        if (fd_ >= 0) {
            close(fd_);
            fd_ = -1;
        }
        initialized_ = false;
        caps_ = 0;
    }

    bool transceive_cbor(uint8_t ctap_cmd,
                         const std::vector<uint8_t>& cbor_body,
                         uint8_t& ctap_status,
                         std::vector<uint8_t>& resp_cbor,
                         const std::atomic<bool>& cancelled,
                         int timeout_ms = 60000,
                         const std::function<void(uint8_t)>& on_keepalive = nullptr)
    {
        ctap_status = 0xFF;
        resp_cbor.clear();
        if (fd_ < 0 || !initialized_) return false;

        std::vector<uint8_t> payload;
        payload.reserve(1 + cbor_body.size());
        payload.push_back(ctap_cmd);
        payload.insert(payload.end(), cbor_body.begin(), cbor_body.end());

        if (!send_command(cid_, kCtapHidCmdCbor, payload)) {
            return false;
        }

        std::vector<uint8_t> raw;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        bool got_init = false;
        size_t expected_len = 0;
        uint8_t expected_seq = 0;

        while (!cancelled.load(std::memory_order_relaxed)) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                send_cancel();
                return false;
            }
            int rem = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            std::array<uint8_t, 64> pkt {};
            if (!read_packet(pkt, std::min(rem, 120), cancelled)) {
                continue;
            }
            if (memcmp(pkt.data(), cid_.data(), 4) != 0) continue;

            if (!got_init) {
                uint8_t cmd = pkt[4];
                if (cmd == kCtapHidCmdKeepalive) {
                    if (on_keepalive) {
                        on_keepalive(pkt[7]);
                    }
                    continue;
                }
                if (cmd == kCtapHidCmdError) {
                    return false;
                }
                if (cmd != kCtapHidCmdCbor) continue;
                expected_len = (static_cast<size_t>(pkt[5]) << 8) | pkt[6];
                if (expected_len == 0 || expected_len > 7609) return false;
                got_init = true;
                raw.reserve(expected_len);
                size_t chunk = std::min<size_t>(57, expected_len);
                raw.insert(raw.end(), pkt.data() + 7, pkt.data() + 7 + chunk);
                expected_seq = 0;
            } else {
                uint8_t seq = pkt[4];
                if (seq & 0x80) {
                    if (seq == kCtapHidCmdKeepalive) {
                        if (on_keepalive) on_keepalive(pkt[7]);
                        continue;
                    }
                    return false;
                }
                if (seq != expected_seq) return false;
                ++expected_seq;
                size_t chunk = std::min<size_t>(59, expected_len - raw.size());
                raw.insert(raw.end(), pkt.data() + 5, pkt.data() + 5 + chunk);
            }

            if (got_init && raw.size() >= expected_len) {
                ctap_status = raw[0];
                resp_cbor.assign(raw.begin() + 1, raw.end());
                return true;
            }
        }

        if (cancelled.load(std::memory_order_relaxed)) {
            send_cancel();
        }
        return false;
    }

    bool transceive_u2f(const std::vector<uint8_t>& apdu,
                        std::vector<uint8_t>& resp_data,
                        uint16_t& sw,
                        const std::atomic<bool>& cancelled,
                        int timeout_ms = 2000)
    {
        resp_data.clear();
        sw = 0;
        if (fd_ < 0 || !initialized_) return false;
        if (!send_command(cid_, kCtapHidCmdMsg, apdu)) return false;

        std::vector<uint8_t> raw;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        bool got_init = false;
        size_t expected_len = 0;
        uint8_t expected_seq = 0;

        while (!cancelled.load(std::memory_order_relaxed)) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            int rem = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            std::array<uint8_t, 64> pkt {};
            if (!read_packet(pkt, std::min(rem, 120), cancelled)) continue;
            if (memcmp(pkt.data(), cid_.data(), 4) != 0) continue;

            if (!got_init) {
                uint8_t cmd = pkt[4];
                if (cmd == kCtapHidCmdKeepalive) {
                    deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
                    continue;
                }
                if (cmd == kCtapHidCmdError) return false;
                if (cmd != kCtapHidCmdMsg) continue;
                expected_len = (static_cast<size_t>(pkt[5]) << 8) | pkt[6];
                if (expected_len > 7609) return false;
                got_init = true;
                raw.reserve(expected_len);
                size_t chunk = std::min<size_t>(57, expected_len);
                raw.insert(raw.end(), pkt.data() + 7, pkt.data() + 7 + chunk);
                expected_seq = 0;
            } else {
                uint8_t seq = pkt[4];
                if (seq & 0x80) {
                    if (seq == kCtapHidCmdKeepalive) continue;
                    return false;
                }
                if (seq != expected_seq) return false;
                ++expected_seq;
                size_t chunk = std::min<size_t>(59, expected_len - raw.size());
                raw.insert(raw.end(), pkt.data() + 5, pkt.data() + 5 + chunk);
            }

            if (got_init && raw.size() >= expected_len) {
                if (raw.size() < 2) return false;
                sw = (static_cast<uint16_t>(raw[raw.size() - 2]) << 8) | raw[raw.size() - 1];
                resp_data.assign(raw.begin(), raw.end() - 2);
                return true;
            }
        }
        return false;
    }

private:
    bool write_packet(const std::array<uint8_t, 64>& pkt)
    {
        std::array<uint8_t, 65> wire {};
        wire[0] = 0x00;
        memcpy(wire.data() + 1, pkt.data(), 64);
        return write(fd_, wire.data(), wire.size()) == static_cast<ssize_t>(wire.size());
    }

    bool send_command(const std::array<uint8_t, 4>& cid, uint8_t cmd, const std::vector<uint8_t>& payload)
    {
        if (payload.size() > 7609) return false;
        std::array<uint8_t, 64> pkt {};
        memcpy(pkt.data(), cid.data(), 4);
        pkt[4] = cmd;
        pkt[5] = static_cast<uint8_t>((payload.size() >> 8) & 0xFF);
        pkt[6] = static_cast<uint8_t>(payload.size() & 0xFF);
        size_t offset = std::min<size_t>(57, payload.size());
        if (offset > 0) memcpy(pkt.data() + 7, payload.data(), offset);
        if (!write_packet(pkt)) return false;

        uint8_t seq = 0;
        while (offset < payload.size()) {
            pkt.fill(0);
            memcpy(pkt.data(), cid.data(), 4);
            pkt[4] = seq++;
            size_t chunk = std::min<size_t>(59, payload.size() - offset);
            memcpy(pkt.data() + 5, payload.data() + offset, chunk);
            if (!write_packet(pkt)) return false;
            offset += chunk;
        }
        return true;
    }

    bool read_packet(std::array<uint8_t, 64>& pkt, int timeout_ms, const std::atomic<bool>& cancelled)
    {
        if (cancelled.load(std::memory_order_relaxed)) return false;
        struct pollfd pfd {};
        pfd.fd = fd_;
        pfd.events = POLLIN;
        int rc = poll(&pfd, 1, timeout_ms);
        if (rc <= 0 || !(pfd.revents & POLLIN)) return false;
        return read(fd_, pkt.data(), pkt.size()) == static_cast<ssize_t>(pkt.size());
    }

    int fd_ = -1;
    std::array<uint8_t, 4> cid_ {};
    uint8_t caps_ = 0;
    bool initialized_ = false;
};

// ============================================================================
// CTAP2 ClientPIN Protocol 1 helpers (OpenSSL 3 ECDH P-256 + AES-256-CBC + HMAC)
// ============================================================================

bool aes256_cbc_nopad(bool encrypt,
                      const std::array<uint8_t, 32>& key,
                      const uint8_t* in,
                      size_t in_len,
                      std::vector<uint8_t>& out)
{
    if (in_len == 0 || (in_len % 16) != 0) return false;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    std::array<uint8_t, 16> iv {}; // CTAP2 PIN Protocol 1 uses all-zero 16-byte IV
    out.resize(in_len);
    int len1 = 0, len2 = 0;
    bool ok =
        EVP_CipherInit_ex(ctx, EVP_aes_256_cbc(), nullptr, key.data(), iv.data(), encrypt ? 1 : 0) == 1 &&
        EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
        EVP_CipherUpdate(ctx, out.data(), &len1, in, static_cast<int>(in_len)) == 1 &&
        EVP_CipherFinal_ex(ctx, out.data() + len1, &len2) == 1 &&
        static_cast<size_t>(len1 + len2) == in_len;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

int query_pin_retries(Fido2HidChannel& chan, const std::atomic<bool>& cancelled)
{
    CborValue req = CborValue::make_map({
        {CborValue::make_int(1), CborValue::make_int(1)}, // pinUvAuthProtocol = 1
        {CborValue::make_int(2), CborValue::make_int(1)}, // subCommand = getRetries
    });
    std::vector<uint8_t> body;
    cbor_encode(body, req);
    uint8_t st = 0xFF;
    std::vector<uint8_t> resp;
    if (!chan.transceive_cbor(kCtap2CmdClientPin, body, st, resp, cancelled, 3000) || st != kCtap2Ok) {
        return -1;
    }
    auto dec = cbor_decode(resp.data(), resp.size());
    if (!dec) return -1;
    if (const auto* r = dec->map_get_int(3); r && r->kind == CborValue::Kind::Int) {
        return static_cast<int>(r->int_val);
    }
    return -1;
}

struct PinTokenResult {
    Fido2Status status = Fido2Status::Error;
    std::vector<uint8_t> pin_token;
    int retries_left = -1;
    std::string error_message;
};

PinTokenResult acquire_pin_token_proto1(Fido2HidChannel& chan,
                                        const std::string& pin,
                                        const std::atomic<bool>& cancelled)
{
    PinTokenResult res;

    // 1. getKeyAgreement (subCommand = 2)
    CborValue ka_req = CborValue::make_map({
        {CborValue::make_int(1), CborValue::make_int(1)},
        {CborValue::make_int(2), CborValue::make_int(2)},
    });
    std::vector<uint8_t> ka_body;
    cbor_encode(ka_body, ka_req);
    uint8_t st = 0xFF;
    std::vector<uint8_t> ka_resp;
    if (!chan.transceive_cbor(kCtap2CmdClientPin, ka_body, st, ka_resp, cancelled, 5000) || st != kCtap2Ok) {
        res.error_message = "Security key key-agreement failed.";
        return res;
    }

    auto ka_dec = cbor_decode(ka_resp.data(), ka_resp.size());
    const CborValue* cose_key = ka_dec ? ka_dec->map_get_int(1) : nullptr;
    const CborValue* x_val = cose_key ? cose_key->map_get_int(-2) : nullptr;
    const CborValue* y_val = cose_key ? cose_key->map_get_int(-3) : nullptr;
    if (!x_val || !y_val || x_val->kind != CborValue::Kind::Bytes || y_val->kind != CborValue::Kind::Bytes ||
        x_val->bytes_val.size() != 32 || y_val->bytes_val.size() != 32) {
        res.error_message = "Invalid security key ECDH public key.";
        return res;
    }

    // Build peer uncompressed P-256 public key
    std::array<uint8_t, 65> peer_pub {};
    peer_pub[0] = 0x04;
    memcpy(peer_pub.data() + 1, x_val->bytes_val.data(), 32);
    memcpy(peer_pub.data() + 33, y_val->bytes_val.data(), 32);

    // Import peer key
    OSSL_PARAM_BLD* bld = OSSL_PARAM_BLD_new();
    EVP_PKEY* peer_pkey = nullptr;
    if (bld &&
        OSSL_PARAM_BLD_push_utf8_string(bld, OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0) == 1 &&
        OSSL_PARAM_BLD_push_octet_string(bld, OSSL_PKEY_PARAM_PUB_KEY, peer_pub.data(), peer_pub.size()) == 1) {
        OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(bld);
        if (params) {
            EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
            if (pctx && EVP_PKEY_fromdata_init(pctx) > 0) {
                EVP_PKEY_fromdata(pctx, &peer_pkey, EVP_PKEY_PUBLIC_KEY, params);
            }
            EVP_PKEY_CTX_free(pctx);
            OSSL_PARAM_free(params);
        }
    }
    OSSL_PARAM_BLD_free(bld);
    if (!peer_pkey) {
        res.error_message = "Failed to import security key public key.";
        return res;
    }

    // Generate ephemeral platform P-256 keypair
    EVP_PKEY* eph_pkey = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "prime256v1");
    if (!eph_pkey) {
        EVP_PKEY_free(peer_pkey);
        res.error_message = "Failed to generate ephemeral key.";
        return res;
    }

    std::array<uint8_t, 65> eph_pub {};
    size_t eph_pub_len = eph_pub.size();
    bool got_pub = EVP_PKEY_get_octet_string_param(
        eph_pkey, OSSL_PKEY_PARAM_PUB_KEY, eph_pub.data(), eph_pub.size(), &eph_pub_len) == 1 &&
        eph_pub_len == 65 && eph_pub[0] == 0x04;

    // Derive raw ECDH shared secret Z
    std::vector<uint8_t> raw_z;
    bool got_z = false;
    if (got_pub) {
        EVP_PKEY_CTX* dctx = EVP_PKEY_CTX_new(eph_pkey, nullptr);
        size_t zlen = 0;
        if (dctx &&
            EVP_PKEY_derive_init(dctx) > 0 &&
            EVP_PKEY_derive_set_peer(dctx, peer_pkey) > 0 &&
            EVP_PKEY_derive(dctx, nullptr, &zlen) > 0 &&
            zlen > 0) {
            raw_z.resize(zlen);
            if (EVP_PKEY_derive(dctx, raw_z.data(), &zlen) > 0) {
                raw_z.resize(zlen);
                got_z = true;
            }
        }
        EVP_PKEY_CTX_free(dctx);
    }

    EVP_PKEY_free(eph_pkey);
    EVP_PKEY_free(peer_pkey);

    if (!got_pub || !got_z) {
        res.error_message = "ECDH key agreement failed.";
        return res;
    }

    // Protocol 1 sharedSecret = SHA-256(Z)
    std::array<uint8_t, 32> shared_secret {};
    SHA256(raw_z.data(), raw_z.size(), shared_secret.data());
    explicit_bzero(raw_z.data(), raw_z.size());

    // pinHashEnc = AES-256-CBC(sharedSecret, IV=0, SHA-256(pin)[0..15])
    std::array<uint8_t, 32> pin_sha {};
    SHA256(reinterpret_cast<const unsigned char*>(pin.data()), pin.size(), pin_sha.data());
    std::vector<uint8_t> pin_hash_enc;
    bool enc_ok = aes256_cbc_nopad(true, shared_secret, pin_sha.data(), 16, pin_hash_enc);
    explicit_bzero(pin_sha.data(), pin_sha.size());
    if (!enc_ok) {
        explicit_bzero(shared_secret.data(), shared_secret.size());
        res.error_message = "Failed to encrypt PIN.";
        return res;
    }

    // 2. getPinToken (subCommand = 5)
    CborValue platform_cose = CborValue::make_map({
        {CborValue::make_int(1), CborValue::make_int(2)},
        {CborValue::make_int(3), CborValue::make_int(-25)},
        {CborValue::make_int(-1), CborValue::make_int(1)},
        {CborValue::make_int(-2), CborValue::make_bytes(std::vector<uint8_t>(eph_pub.begin() + 1, eph_pub.begin() + 33))},
        {CborValue::make_int(-3), CborValue::make_bytes(std::vector<uint8_t>(eph_pub.begin() + 33, eph_pub.begin() + 65))},
    });
    CborValue pt_req = CborValue::make_map({
        {CborValue::make_int(1), CborValue::make_int(1)},
        {CborValue::make_int(2), CborValue::make_int(5)}, // getPinToken
        {CborValue::make_int(3), std::move(platform_cose)},
        {CborValue::make_int(6), CborValue::make_bytes(pin_hash_enc)},
    });
    std::vector<uint8_t> pt_body;
    cbor_encode(pt_body, pt_req);

    uint8_t pt_st = 0xFF;
    std::vector<uint8_t> pt_resp;
    if (!chan.transceive_cbor(kCtap2CmdClientPin, pt_body, pt_st, pt_resp, cancelled, 5000)) {
        explicit_bzero(shared_secret.data(), shared_secret.size());
        res.status = cancelled.load(std::memory_order_relaxed) ? Fido2Status::Cancelled : Fido2Status::Error;
        res.error_message = "Security key communication failed.";
        return res;
    }

    if (pt_st == kCtap2ErrPinInvalid) {
        explicit_bzero(shared_secret.data(), shared_secret.size());
        res.status = Fido2Status::PinInvalid;
        res.retries_left = query_pin_retries(chan, cancelled);
        res.error_message = res.retries_left >= 0
            ? ("Incorrect security key PIN (" + std::to_string(res.retries_left) + " attempts remaining).")
            : "Incorrect security key PIN.";
        return res;
    }
    if (pt_st == kCtap2ErrPinBlocked) {
        explicit_bzero(shared_secret.data(), shared_secret.size());
        res.status = Fido2Status::PinBlocked;
        res.error_message = "Security key PIN is blocked. Reset the key to unlock.";
        return res;
    }
    if (pt_st == kCtap2ErrPinAuthBlocked) {
        explicit_bzero(shared_secret.data(), shared_secret.size());
        res.status = Fido2Status::PinAuthBlocked;
        res.error_message = "Too many PIN attempts. Unplug and reinsert your security key.";
        return res;
    }
    if (pt_st != kCtap2Ok) {
        explicit_bzero(shared_secret.data(), shared_secret.size());
        res.error_message = "Security key rejected PIN (CTAP error 0x" +
            ([](uint8_t b) {
                char buf[4];
                snprintf(buf, sizeof(buf), "%02X", b);
                return std::string(buf);
            })(pt_st) + ").";
        return res;
    }

    auto pt_dec = cbor_decode(pt_resp.data(), pt_resp.size());
    const CborValue* enc_tok = pt_dec ? pt_dec->map_get_int(2) : nullptr;
    if (!enc_tok || enc_tok->kind != CborValue::Kind::Bytes || enc_tok->bytes_val.empty() ||
        (enc_tok->bytes_val.size() % 16) != 0) {
        explicit_bzero(shared_secret.data(), shared_secret.size());
        res.error_message = "Invalid encrypted PIN token from security key.";
        return res;
    }

    std::vector<uint8_t> pin_token;
    bool dec_ok = aes256_cbc_nopad(false, shared_secret, enc_tok->bytes_val.data(), enc_tok->bytes_val.size(), pin_token);
    explicit_bzero(shared_secret.data(), shared_secret.size());
    if (!dec_ok) {
        res.error_message = "Failed to decrypt security key PIN token.";
        return res;
    }

    res.status = Fido2Status::Ok;
    res.pin_token = std::move(pin_token);
    return res;
}

bool parse_ctap2_assertion_response(const CborValue& dec,
                                    const Fido2AssertionRequest& req,
                                    Fido2AssertionItem& out)
{
    const CborValue* auth_data = dec.map_get_int(2);
    const CborValue* sig = dec.map_get_int(3);
    if (!auth_data || auth_data->kind != CborValue::Kind::Bytes || auth_data->bytes_val.empty() ||
        !sig || sig->kind != CborValue::Kind::Bytes || sig->bytes_val.empty()) {
        return false;
    }
    out.authenticator_data = auth_data->bytes_val;
    out.signature = sig->bytes_val;

    if (const CborValue* cred = dec.map_get_int(1); cred && cred->kind == CborValue::Kind::Map) {
        if (const CborValue* cid = cred->map_get_text("id"); cid && cid->kind == CborValue::Kind::Bytes) {
            out.credential_id = cid->bytes_val;
        }
    }
    if (out.credential_id.empty() && req.allow_credentials.size() == 1) {
        out.credential_id = req.allow_credentials[0];
    }
    if (out.credential_id.empty()) {
        return false;
    }

    if (const CborValue* user = dec.map_get_int(4); user && user->kind == CborValue::Kind::Map) {
        if (const CborValue* uid = user->map_get_text("id"); uid && uid->kind == CborValue::Kind::Bytes) {
            out.user_handle = uid->bytes_val;
        }
        if (const CborValue* uname = user->map_get_text("name"); uname && uname->kind == CborValue::Kind::Text) {
            out.user_name = uname->text_val;
        }
        if (const CborValue* dname = user->map_get_text("displayName"); dname && dname->kind == CborValue::Kind::Text) {
            out.user_display_name = dname->text_val;
        }
    }
    return true;
}

// ============================================================================
// CTAP1 / U2F fallback for legacy security keys registered via U2F
// ============================================================================

std::vector<uint8_t> build_u2f_auth_apdu(uint8_t p1,
                                         const std::array<uint8_t, 32>& challenge_param,
                                         const std::array<uint8_t, 32>& app_param,
                                         const std::vector<uint8_t>& key_handle)
{
    size_t data_len = 32 + 32 + 1 + key_handle.size();
    std::vector<uint8_t> apdu;
    apdu.reserve(7 + data_len + 2);
    apdu.push_back(0x00);
    apdu.push_back(0x02);
    apdu.push_back(p1);
    apdu.push_back(0x00);
    apdu.push_back(0x00);
    apdu.push_back(static_cast<uint8_t>((data_len >> 8) & 0xFF));
    apdu.push_back(static_cast<uint8_t>(data_len & 0xFF));
    apdu.insert(apdu.end(), challenge_param.begin(), challenge_param.end());
    apdu.insert(apdu.end(), app_param.begin(), app_param.end());
    apdu.push_back(static_cast<uint8_t>(key_handle.size()));
    apdu.insert(apdu.end(), key_handle.begin(), key_handle.end());
    apdu.push_back(0x00);
    apdu.push_back(0x00);
    return apdu;
}

std::optional<Fido2AssertionItem> try_u2f_fallback(
    Fido2HidChannel& chan,
    const Fido2AssertionRequest& req,
    const std::array<uint8_t, 32>& client_data_hash,
    const std::atomic<bool>& cancelled,
    const std::function<void(const std::string&)>& on_status_change)
{
    if (req.allow_credentials.empty()) {
        return std::nullopt;
    }

    struct AppCandidate {
        std::array<uint8_t, 32> hash {};
        bool is_appid = false;
    };
    std::vector<AppCandidate> apps;
    {
        AppCandidate rp {};
        SHA256(reinterpret_cast<const unsigned char*>(req.rp_id.data()), req.rp_id.size(), rp.hash.data());
        apps.push_back(rp);
    }
    if (!req.appid_extension.empty()) {
        AppCandidate appid {};
        SHA256(reinterpret_cast<const unsigned char*>(req.appid_extension.data()),
               req.appid_extension.size(),
               appid.hash.data());
        appid.is_appid = true;
        apps.push_back(appid);
    }

    // Find matching U2F handle via check-only (P1=0x07)
    for (const auto& app : apps) {
        for (const auto& cred_id : req.allow_credentials) {
            if (cancelled.load(std::memory_order_relaxed)) return std::nullopt;
            if (cred_id.empty() || cred_id.size() > 255) continue;

            auto check_apdu = build_u2f_auth_apdu(0x07, client_data_hash, app.hash, cred_id);
            std::vector<uint8_t> resp;
            uint16_t sw = 0;
            if (!chan.transceive_u2f(check_apdu, resp, sw, cancelled, 1200)) continue;
            if (sw != 0x6985 && sw != 0x9000) continue;

            if (on_status_change) {
                on_status_change("Touch your security key to verify…");
            }

            auto auth_apdu = build_u2f_auth_apdu(0x03, client_data_hash, app.hash, cred_id);
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(45);
            while (!cancelled.load(std::memory_order_relaxed) && std::chrono::steady_clock::now() < deadline) {
                resp.clear();
                sw = 0;
                if (!chan.transceive_u2f(auth_apdu, resp, sw, cancelled, 1500)) break;
                if (sw == 0x6985) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(180));
                    continue;
                }
                if (sw == 0x9000 && resp.size() > 5) {
                    Fido2AssertionItem item;
                    item.credential_id = cred_id;
                    item.authenticator_data.reserve(37);
                    item.authenticator_data.insert(item.authenticator_data.end(), app.hash.begin(), app.hash.end());
                    item.authenticator_data.push_back(resp[0]); // flags (UP)
                    item.authenticator_data.insert(item.authenticator_data.end(), resp.begin() + 1, resp.begin() + 5);
                    item.signature.assign(resp.begin() + 5, resp.end());
                    item.used_appid_extension = app.is_appid;
                    return item;
                }
                break;
            }
        }
    }
    return std::nullopt;
}

} // namespace

std::vector<Fido2DeviceInfo> discover_fido2_devices()
{
    std::vector<Fido2DeviceInfo> out;
    DIR* dir = opendir("/dev");
    if (!dir) return out;

    std::vector<std::pair<std::string, std::string>> raw_devs;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (strncmp(ent->d_name, "hidraw", 6) != 0) continue;
        std::string path = std::string("/dev/") + ent->d_name;
        int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;

        int desc_size = 0;
        if (ioctl(fd, HIDIOCGRDESCSIZE, &desc_size) >= 0 &&
            desc_size > 0 && desc_size <= HID_MAX_DESCRIPTOR_SIZE) {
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
                raw_devs.emplace_back(path, product);
            }
        }
        close(fd);
    }
    closedir(dir);

    std::sort(raw_devs.begin(), raw_devs.end());

    std::atomic<bool> never_cancel {false};
    for (const auto& [path, product] : raw_devs) {
        Fido2DeviceInfo info;
        info.hidraw_path = path;
        info.product_name = product;

        Fido2HidChannel chan;
        if (!chan.open_and_init(path, never_cancel)) {
            continue;
        }
        info.supports_cbor = chan.supports_cbor();
        info.supports_u2f = true;

        if (info.supports_cbor) {
            uint8_t st = 0xFF;
            std::vector<uint8_t> resp;
            if (chan.transceive_cbor(kCtap2CmdGetInfo, {}, st, resp, never_cancel, 1500) && st == kCtap2Ok) {
                if (auto dec = cbor_decode(resp.data(), resp.size())) {
                    if (const auto* opts = dec->map_get_int(4); opts && opts->kind == CborValue::Kind::Map) {
                        if (const auto* cp = opts->map_get_text("clientPin"); cp && cp->kind == CborValue::Kind::Bool) {
                            info.client_pin_set = cp->bool_val;
                        }
                        if (const auto* auv = opts->map_get_text("alwaysUv"); auv && auv->kind == CborValue::Kind::Bool) {
                            info.always_uv = auv->bool_val;
                        }
                    }
                    if (const auto* protos = dec->map_get_int(6); protos && protos->kind == CborValue::Kind::Array) {
                        for (const auto& p : protos->array_val) {
                            if (p.kind == CborValue::Kind::Int && p.int_val == 1) {
                                info.supports_pin_proto1 = true;
                            }
                        }
                    } else {
                        info.supports_pin_proto1 = true; // CTAP 2.0 default
                    }
                }
            }
        }
        out.push_back(std::move(info));
    }
    return out;
}

Fido2AssertionResult perform_fido2_get_assertion(
    const std::string& hidraw_path,
    const Fido2AssertionRequest& req,
    const std::atomic<bool>& cancelled,
    const std::function<void(const std::string& status_text)>& on_status_change)
{
    Fido2AssertionResult result;

    if (req.rp_id.empty() || req.client_data_json_bytes.empty()) {
        result.error_message = "Invalid WebAuthn assertion request.";
        return result;
    }

    Fido2HidChannel chan;
    if (!chan.open_and_init(hidraw_path, cancelled)) {
        result.status = cancelled.load(std::memory_order_relaxed) ? Fido2Status::Cancelled : Fido2Status::NoDevice;
        result.error_message = "Could not open security key.";
        return result;
    }

    std::array<uint8_t, 32> client_data_hash {};
    SHA256(req.client_data_json_bytes.data(), req.client_data_json_bytes.size(), client_data_hash.data());

    if (!chan.supports_cbor()) {
        if (auto u2f_item = try_u2f_fallback(chan, req, client_data_hash, cancelled, on_status_change)) {
            result.status = Fido2Status::Ok;
            result.assertions.push_back(std::move(*u2f_item));
            return result;
        }
        result.status = cancelled.load(std::memory_order_relaxed) ? Fido2Status::Cancelled : Fido2Status::NoCredentials;
        result.error_message = "No matching U2F credentials found on security key.";
        return result;
    }

    // Optional ClientPIN Protocol 1 authentication
    std::vector<uint8_t> pin_uv_auth_param;
    if (!req.pin.empty()) {
        auto pt = acquire_pin_token_proto1(chan, req.pin, cancelled);
        if (pt.status != Fido2Status::Ok) {
            result.status = pt.status;
            result.pin_retries_left = pt.retries_left;
            result.error_message = pt.error_message;
            return result;
        }
        unsigned int mac_len = 0;
        std::array<uint8_t, 32> mac {};
        HMAC(EVP_sha256(),
             pt.pin_token.data(), static_cast<int>(pt.pin_token.size()),
             client_data_hash.data(), client_data_hash.size(),
             mac.data(), &mac_len);
        explicit_bzero(pt.pin_token.data(), pt.pin_token.size());
        pin_uv_auth_param.assign(mac.begin(), mac.begin() + 16);
    }

    // Build CTAP2 authenticatorGetAssertion map
    CborMap ga_map;
    ga_map.emplace_back(CborValue::make_int(1), CborValue::make_text(req.rp_id));
    ga_map.emplace_back(
        CborValue::make_int(2),
        CborValue::make_bytes(std::vector<uint8_t>(client_data_hash.begin(), client_data_hash.end())));

    if (!req.allow_credentials.empty()) {
        CborArray allow_arr;
        allow_arr.reserve(req.allow_credentials.size());
        for (const auto& cid : req.allow_credentials) {
            allow_arr.push_back(CborValue::make_map({
                {CborValue::make_text("id"), CborValue::make_bytes(cid)},
                {CborValue::make_text("type"), CborValue::make_text("public-key")},
            }));
        }
        ga_map.emplace_back(CborValue::make_int(3), CborValue::make_array(std::move(allow_arr)));
    }

    ga_map.emplace_back(
        CborValue::make_int(5),
        CborValue::make_map({
            {CborValue::make_text("up"), CborValue::make_bool(true)},
        }));

    if (!pin_uv_auth_param.empty()) {
        ga_map.emplace_back(CborValue::make_int(6), CborValue::make_bytes(pin_uv_auth_param));
        ga_map.emplace_back(CborValue::make_int(7), CborValue::make_int(1));
    }

    std::vector<uint8_t> ga_body;
    cbor_encode(ga_body, CborValue::make_map(std::move(ga_map)));

    bool notified_touch = false;
    uint8_t st = 0xFF;
    std::vector<uint8_t> resp;
    bool ok = chan.transceive_cbor(
        kCtap2CmdGetAssertion,
        ga_body,
        st,
        resp,
        cancelled,
        60000,
        [&](uint8_t ka_status) {
            if (ka_status == 0x02 && !notified_touch && on_status_change) {
                notified_touch = true;
                on_status_change("Touch your security key to sign in…");
            }
        });

    if (!ok) {
        result.status = cancelled.load(std::memory_order_relaxed) ? Fido2Status::Cancelled : Fido2Status::Error;
        result.error_message = cancelled.load(std::memory_order_relaxed)
            ? "Cancelled by user."
            : "Security key timed out or disconnected.";
        return result;
    }

    if (st == kCtap2ErrPinRequired || st == kCtap2ErrPinAuthInvalid) {
        result.status = Fido2Status::PinRequired;
        result.error_message = "Enter your security key PIN to continue.";
        return result;
    }
    if (st == kCtap2ErrPinInvalid) {
        result.status = Fido2Status::PinInvalid;
        result.pin_retries_left = query_pin_retries(chan, cancelled);
        result.error_message = "Incorrect security key PIN.";
        return result;
    }
    if (st == kCtap2ErrPinBlocked) {
        result.status = Fido2Status::PinBlocked;
        result.error_message = "Security key PIN is blocked.";
        return result;
    }
    if (st == kCtap2ErrPinAuthBlocked) {
        result.status = Fido2Status::PinAuthBlocked;
        result.error_message = "Too many PIN attempts. Reinsert your security key.";
        return result;
    }
    if (st == kCtap2ErrKeepaliveCancel || st == kCtap2ErrOperationDenied || st == kCtap2ErrActionTimeout) {
        result.status = Fido2Status::Cancelled;
        result.error_message = "Security key verification cancelled or timed out.";
        return result;
    }
    if (st == kCtap2ErrNoCredentials) {
        // Fallback to CTAP1/U2F when allowCredentials contains a legacy U2F credential
        if (!req.allow_credentials.empty()) {
            if (auto u2f_item = try_u2f_fallback(chan, req, client_data_hash, cancelled, on_status_change)) {
                result.status = Fido2Status::Ok;
                result.assertions.push_back(std::move(*u2f_item));
                return result;
            }
        }
        result.status = Fido2Status::NoCredentials;
        result.error_message = "No matching passkey found on this security key for " + req.rp_id + ".";
        return result;
    }
    if (st != kCtap2Ok) {
        orion::log_warning("webauthn_fido2: GetAssertion failed with CTAP2 status 0x%02X", st);
        result.status = Fido2Status::Error;
        char buf[64];
        snprintf(buf, sizeof(buf), "Security key returned error 0x%02X.", st);
        result.error_message = buf;
        return result;
    }

    auto dec = cbor_decode(resp.data(), resp.size());
    if (!dec) {
        result.error_message = "Invalid CBOR response from security key.";
        return result;
    }

    Fido2AssertionItem first_item;
    if (!parse_ctap2_assertion_response(*dec, req, first_item)) {
        result.error_message = "Incomplete assertion payload from security key.";
        return result;
    }
    result.assertions.push_back(std::move(first_item));

    // Fetch any additional discoverable credentials if numberOfCredentials > 1
    int64_t total_creds = 1;
    if (const auto* n = dec->map_get_int(5); n && n->kind == CborValue::Kind::Int && n->int_val > 1) {
        total_creds = std::min<int64_t>(n->int_val, 16);
    }
    for (int64_t i = 1; i < total_creds && !cancelled.load(std::memory_order_relaxed); ++i) {
        uint8_t nst = 0xFF;
        std::vector<uint8_t> nresp;
        if (!chan.transceive_cbor(kCtap2CmdGetNextAssertion, {}, nst, nresp, cancelled, 5000) || nst != kCtap2Ok) {
            break;
        }
        if (auto ndec = cbor_decode(nresp.data(), nresp.size())) {
            Fido2AssertionItem next_item;
            if (parse_ctap2_assertion_response(*ndec, req, next_item)) {
                result.assertions.push_back(std::move(next_item));
            }
        }
    }

    result.status = Fido2Status::Ok;
    return result;
}

namespace {

bool
parse_attested_credential_data(
    const std::vector<uint8_t>& auth_data,
    std::vector<uint8_t>& out_cred_id,
    std::vector<uint8_t>& out_spki,
    int64_t& out_alg)
{
    // Minimum authData: rpIdHash(32) + flags(1) + signCount(4) = 37 bytes
    if (auth_data.size() < 37) {
        return false;
    }
    const uint8_t flags = auth_data[32];
    if ((flags & 0x40) == 0) {
        // AT (Attested credential data included) flag must be set in MakeCredential
        return false;
    }
    // aaguid(16) + credIdLen(2) = 18 bytes after header => 55 bytes minimum
    if (auth_data.size() < 55) {
        return false;
    }
    const uint16_t cred_id_len =
        static_cast<uint16_t>((static_cast<uint16_t>(auth_data[53]) << 8) | auth_data[54]);
    const size_t cred_id_end = 55 + static_cast<size_t>(cred_id_len);
    if (cred_id_len == 0 || cred_id_end > auth_data.size()) {
        return false;
    }

    out_cred_id.assign(auth_data.begin() + 55, auth_data.begin() + static_cast<ptrdiff_t>(cred_id_end));

    // Decode COSE_Key starting at cred_id_end
    size_t pos = cred_id_end;
    CborValue cose_key;
    if (!cbor_decode_item(auth_data.data(), auth_data.size(), pos, cose_key, 0) ||
        cose_key.kind != CborValue::Kind::Map)
    {
        return true; // credentialId extracted; SPKI is optional
    }

    if (const auto* alg_val = cose_key.map_get_int(3); alg_val && alg_val->kind == CborValue::Kind::Int) {
        out_alg = alg_val->int_val;
    }

    const auto* kty = cose_key.map_get_int(1);
    const auto* crv = cose_key.map_get_int(-1);
    if (!kty || kty->kind != CborValue::Kind::Int || !crv || crv->kind != CborValue::Kind::Int) {
        return true;
    }

    if (kty->int_val == 2 && crv->int_val == 1) {
        // EC2 P-256 (ES256): fixed 26-byte DER SPKI prefix + 0x04 || x(32) || y(32)
        const auto* x = cose_key.map_get_int(-2);
        const auto* y = cose_key.map_get_int(-3);
        if (x && x->kind == CborValue::Kind::Bytes && x->bytes_val.size() == 32 &&
            y && y->kind == CborValue::Kind::Bytes && y->bytes_val.size() == 32)
        {
            static constexpr uint8_t kP256SpkiPrefix[] = {
                0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86,
                0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06, 0x08, 0x2A,
                0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07, 0x03,
                0x42, 0x00, 0x04
            };
            out_spki.clear();
            out_spki.reserve(sizeof(kP256SpkiPrefix) + 64);
            out_spki.insert(out_spki.end(), std::begin(kP256SpkiPrefix), std::end(kP256SpkiPrefix));
            out_spki.insert(out_spki.end(), x->bytes_val.begin(), x->bytes_val.end());
            out_spki.insert(out_spki.end(), y->bytes_val.begin(), y->bytes_val.end());
        }
    } else if (kty->int_val == 1 && crv->int_val == 6) {
        // OKP Ed25519 (EdDSA): fixed 12-byte DER SPKI prefix + x(32)
        const auto* x = cose_key.map_get_int(-2);
        if (x && x->kind == CborValue::Kind::Bytes && x->bytes_val.size() == 32) {
            static constexpr uint8_t kEd25519SpkiPrefix[] = {
                0x30, 0x2A, 0x30, 0x05, 0x06, 0x03, 0x2B, 0x65,
                0x70, 0x03, 0x21, 0x00
            };
            out_spki.clear();
            out_spki.reserve(sizeof(kEd25519SpkiPrefix) + 32);
            out_spki.insert(out_spki.end(), std::begin(kEd25519SpkiPrefix), std::end(kEd25519SpkiPrefix));
            out_spki.insert(out_spki.end(), x->bytes_val.begin(), x->bytes_val.end());
        }
    }

    return true;
}

} // namespace

Fido2MakeCredentialResult perform_fido2_make_credential(
    const std::string& hidraw_path,
    const Fido2MakeCredentialRequest& req,
    const std::atomic<bool>& cancelled,
    const std::function<void(const std::string& status_text)>& on_status_change)
{
    Fido2MakeCredentialResult result;

    if (req.rp_id.empty() || req.user_id.empty() || req.client_data_json_bytes.empty()) {
        result.error_message = "Invalid WebAuthn credential creation request.";
        return result;
    }

    Fido2HidChannel chan;
    if (!chan.open_and_init(hidraw_path, cancelled)) {
        result.status = cancelled.load(std::memory_order_relaxed) ? Fido2Status::Cancelled : Fido2Status::NoDevice;
        result.error_message = "Could not open security key.";
        return result;
    }

    if (!chan.supports_cbor()) {
        result.status = Fido2Status::Error;
        result.error_message = "This security key does not support FIDO2/CTAP2 registration.";
        return result;
    }

    std::array<uint8_t, 32> client_data_hash {};
    SHA256(req.client_data_json_bytes.data(), req.client_data_json_bytes.size(), client_data_hash.data());

    // Optional ClientPIN Protocol 1 authentication
    std::vector<uint8_t> pin_uv_auth_param;
    if (!req.pin.empty()) {
        auto pt = acquire_pin_token_proto1(chan, req.pin, cancelled);
        if (pt.status != Fido2Status::Ok) {
            result.status = pt.status;
            result.pin_retries_left = pt.retries_left;
            result.error_message = pt.error_message;
            return result;
        }
        unsigned int mac_len = 0;
        std::array<uint8_t, 32> mac {};
        HMAC(EVP_sha256(),
             pt.pin_token.data(), static_cast<int>(pt.pin_token.size()),
             client_data_hash.data(), client_data_hash.size(),
             mac.data(), &mac_len);
        explicit_bzero(pt.pin_token.data(), pt.pin_token.size());
        pin_uv_auth_param.assign(mac.begin(), mac.begin() + 16);
    }

    auto build_mc_body = [&](bool use_rk) -> std::vector<uint8_t> {
        CborMap mc_map;
        // 1: clientDataHash
        mc_map.emplace_back(
            CborValue::make_int(1),
            CborValue::make_bytes(std::vector<uint8_t>(client_data_hash.begin(), client_data_hash.end())));

        // 2: rp { id, name }
        CborMap rp_map;
        rp_map.emplace_back(CborValue::make_text("id"), CborValue::make_text(req.rp_id));
        rp_map.emplace_back(
            CborValue::make_text("name"),
            CborValue::make_text(req.rp_name.empty() ? req.rp_id : req.rp_name));
        mc_map.emplace_back(CborValue::make_int(2), CborValue::make_map(std::move(rp_map)));

        // 3: user { id, name, displayName } (canonical length-first key order)
        CborMap user_map;
        user_map.emplace_back(CborValue::make_text("id"), CborValue::make_bytes(req.user_id));
        user_map.emplace_back(
            CborValue::make_text("name"),
            CborValue::make_text(req.user_name.empty() ? req.rp_id : req.user_name));
        if (!req.user_display_name.empty()) {
            user_map.emplace_back(CborValue::make_text("displayName"), CborValue::make_text(req.user_display_name));
        }
        mc_map.emplace_back(CborValue::make_int(3), CborValue::make_map(std::move(user_map)));

        // 4: pubKeyCredParams
        std::vector<int64_t> algs = req.pub_key_cred_params;
        if (algs.empty()) {
            algs = {-7, -8, -257};
        }
        CborArray params_arr;
        params_arr.reserve(algs.size());
        for (int64_t alg : algs) {
            params_arr.push_back(CborValue::make_map({
                {CborValue::make_text("alg"), CborValue::make_int(alg)},
                {CborValue::make_text("type"), CborValue::make_text("public-key")},
            }));
        }
        mc_map.emplace_back(CborValue::make_int(4), CborValue::make_array(std::move(params_arr)));

        // 5: excludeList (optional)
        if (!req.exclude_credentials.empty()) {
            CborArray excl_arr;
            excl_arr.reserve(req.exclude_credentials.size());
            for (const auto& cid : req.exclude_credentials) {
                excl_arr.push_back(CborValue::make_map({
                    {CborValue::make_text("id"), CborValue::make_bytes(cid)},
                    {CborValue::make_text("type"), CborValue::make_text("public-key")},
                }));
            }
            mc_map.emplace_back(CborValue::make_int(5), CborValue::make_array(std::move(excl_arr)));
        }

        // 7: options (do NOT send "up" in MakeCredential per CTAP2 spec)
        if (use_rk) {
            mc_map.emplace_back(
                CborValue::make_int(7),
                CborValue::make_map({
                    {CborValue::make_text("rk"), CborValue::make_bool(true)},
                }));
        }

        // 8 & 9: pinUvAuthParam & pinUvAuthProtocol
        if (!pin_uv_auth_param.empty()) {
            mc_map.emplace_back(CborValue::make_int(8), CborValue::make_bytes(pin_uv_auth_param));
            mc_map.emplace_back(CborValue::make_int(9), CborValue::make_int(1));
        }

        std::vector<uint8_t> body;
        cbor_encode(body, CborValue::make_map(std::move(mc_map)));
        return body;
    };

    bool want_rk = (req.resident_key == "required" || req.resident_key == "preferred");
    bool allow_rk_fallback = (req.resident_key == "preferred");
    bool used_rk = want_rk;

    uint8_t st = 0xFF;
    std::vector<uint8_t> resp;
    auto send_mc = [&](bool rk_flag) -> bool {
        used_rk = rk_flag;
        auto mc_body = build_mc_body(rk_flag);
        bool notified_touch = false;
        resp.clear();
        st = 0xFF;
        return chan.transceive_cbor(
            kCtap2CmdMakeCredential,
            mc_body,
            st,
            resp,
            cancelled,
            60000,
            [&](uint8_t ka_status) {
                if (ka_status == 0x02 && !notified_touch && on_status_change) {
                    notified_touch = true;
                    on_status_change("Touch your security key to register…");
                }
            });
    };

    bool ok = send_mc(want_rk);
    if (ok && want_rk && allow_rk_fallback &&
        (st == kCtap2ErrUnsupportedOption || st == kCtap2ErrKeyStoreFull || st == kCtap2ErrInvalidOption))
    {
        orion::log_info("webauthn_fido2: rk=true returned 0x%02X for preferred residentKey; retrying non-resident", st);
        ok = send_mc(false);
    }

    if (!ok) {
        result.status = cancelled.load(std::memory_order_relaxed) ? Fido2Status::Cancelled : Fido2Status::Error;
        result.error_message = cancelled.load(std::memory_order_relaxed)
            ? "Cancelled by user."
            : "Security key timed out or disconnected.";
        return result;
    }

    if (st == kCtap2ErrPinRequired || st == kCtap2ErrPinAuthInvalid) {
        result.status = Fido2Status::PinRequired;
        result.error_message = "Enter your security key PIN to continue.";
        return result;
    }
    if (st == kCtap2ErrPinInvalid) {
        result.status = Fido2Status::PinInvalid;
        result.pin_retries_left = query_pin_retries(chan, cancelled);
        result.error_message = "Incorrect security key PIN.";
        return result;
    }
    if (st == kCtap2ErrPinBlocked) {
        result.status = Fido2Status::PinBlocked;
        result.error_message = "Security key PIN is blocked.";
        return result;
    }
    if (st == kCtap2ErrPinAuthBlocked) {
        result.status = Fido2Status::PinAuthBlocked;
        result.error_message = "Too many PIN attempts. Reinsert your security key.";
        return result;
    }
    if (st == kCtap2ErrCredentialExcluded) {
        result.status = Fido2Status::CredentialExcluded;
        result.error_message = "This security key is already registered with " + req.rp_id + ".";
        return result;
    }
    if (st == kCtap2ErrUnsupportedAlg) {
        result.status = Fido2Status::UnsupportedAlgorithm;
        result.error_message = "Security key does not support any of the requested credential algorithms.";
        return result;
    }
    if (st == kCtap2ErrKeepaliveCancel || st == kCtap2ErrOperationDenied || st == kCtap2ErrActionTimeout) {
        result.status = Fido2Status::Cancelled;
        result.error_message = "Security key registration cancelled or timed out.";
        return result;
    }
    if (st != kCtap2Ok) {
        orion::log_warning("webauthn_fido2: MakeCredential failed with CTAP2 status 0x%02X", st);
        result.status = Fido2Status::Error;
        char buf[64];
        snprintf(buf, sizeof(buf), "Security key returned error 0x%02X.", st);
        result.error_message = buf;
        return result;
    }

    auto dec = cbor_decode(resp.data(), resp.size());
    if (!dec || dec->kind != CborValue::Kind::Map) {
        result.error_message = "Invalid CBOR response from security key.";
        return result;
    }

    const auto* fmt_val = dec->map_get_int(1);
    const auto* auth_data_val = dec->map_get_int(2);
    const auto* att_stmt_val = dec->map_get_int(3);
    if (!fmt_val || fmt_val->kind != CborValue::Kind::Text ||
        !auth_data_val || auth_data_val->kind != CborValue::Kind::Bytes)
    {
        result.error_message = "Incomplete MakeCredential response from security key.";
        return result;
    }

    std::vector<uint8_t> auth_data = auth_data_val->bytes_val;
    std::string fmt = fmt_val->text_val;
    CborValue att_stmt = (att_stmt_val && att_stmt_val->kind == CborValue::Kind::Map)
        ? *att_stmt_val
        : CborValue::make_map({});

    // Respect attestation conveyance preference: strip attestation statement when "none"
    if (req.attestation.empty() || req.attestation == "none") {
        fmt = "none";
        att_stmt = CborValue::make_map({});
        // Zero out AAGUID (bytes 37..53) when stripping to "none" attestation per WebAuthn §6.3.3
        if (auth_data.size() >= 53 && (auth_data[32] & 0x40) != 0) {
            std::memset(auth_data.data() + 37, 0, 16);
        }
    }

    if (!parse_attested_credential_data(
            auth_data,
            result.credential_id,
            result.public_key_spki,
            result.public_key_algorithm) ||
        result.credential_id.empty())
    {
        result.error_message = "Failed to parse attested credential data from security key.";
        return result;
    }

    // Build WebAuthn attestationObject CBOR map: { "fmt", "attStmt", "authData" }
    CborMap att_obj;
    att_obj.emplace_back(CborValue::make_text("fmt"), CborValue::make_text(fmt));
    att_obj.emplace_back(CborValue::make_text("attStmt"), std::move(att_stmt));
    att_obj.emplace_back(CborValue::make_text("authData"), CborValue::make_bytes(auth_data));

    result.attestation_object.clear();
    cbor_encode(result.attestation_object, CborValue::make_map(std::move(att_obj)));
    result.authenticator_data = std::move(auth_data);
    result.transports = {"usb"};
    result.resident_key_created = used_rk;
    result.status = Fido2Status::Ok;
    return result;
}

} // namespace orion::webauthn
