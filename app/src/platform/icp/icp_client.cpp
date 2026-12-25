#include "platform/icp/icp_client.h"

#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace orion::icp {

namespace {

constexpr int kFastConnectTimeoutMs = 250;
constexpr int kFastIoTimeoutMs = 2000;
constexpr int kAuthIoTimeoutMs = 65000;
constexpr int kNetworkIoTimeoutMs = 45000;
constexpr size_t kMaxResponseBytes = 16 * 1024 * 1024;

// ---------------------------------------------------------------------------
// Minimal zero-exception JSON writer & parser
// ---------------------------------------------------------------------------

void
append_json_string(std::string& out, const std::string& s)
{
    out.push_back('"');
    for (unsigned char ch : s) {
        switch (ch) {
        case '"':
            out.append("\\\"");
            break;
        case '\\':
            out.append("\\\\");
            break;
        case '\b':
            out.append("\\b");
            break;
        case '\f':
            out.append("\\f");
            break;
        case '\n':
            out.append("\\n");
            break;
        case '\r':
            out.append("\\r");
            break;
        case '\t':
            out.append("\\t");
            break;
        default:
            if (ch < 0x20) {
                static constexpr char kHex[] = "0123456789abcdef";
                out.append("\\u00");
                out.push_back(kHex[(ch >> 4) & 0x0F]);
                out.push_back(kHex[ch & 0x0F]);
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
}

struct JsonValue {
    enum class Type { Null, Bool, Int, Double, String, Array, Object };
    Type type = Type::Null;
    bool bool_val = false;
    int64_t int_val = 0;
    double double_val = 0.0;
    std::string str_val;
    std::vector<JsonValue> array_val;
    std::map<std::string, JsonValue> object_val;

    const JsonValue* get(const std::string& key) const
    {
        if (type != Type::Object) {
            return nullptr;
        }
        auto it = object_val.find(key);
        return it == object_val.end() ? nullptr : &it->second;
    }

    bool as_bool(bool fallback = false) const
    {
        return type == Type::Bool ? bool_val : fallback;
    }

    int64_t as_int64(int64_t fallback = 0) const
    {
        if (type == Type::Int) {
            return int_val;
        }
        if (type == Type::Double) {
            return static_cast<int64_t>(double_val);
        }
        return fallback;
    }

    int32_t as_int32(int32_t fallback = 0) const
    {
        return static_cast<int32_t>(as_int64(fallback));
    }

    std::string as_string(const std::string& fallback = {}) const
    {
        return type == Type::String ? str_val : fallback;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& input)
        : m_input(input)
    {
    }

    bool parse(JsonValue* out)
    {
        skip_ws();
        if (!parse_value(out, 0)) {
            return false;
        }
        skip_ws();
        return m_pos == m_input.size();
    }

private:
    static constexpr int kMaxDepth = 64;

    void skip_ws()
    {
        while (m_pos < m_input.size()) {
            const char c = m_input[m_pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++m_pos;
            } else {
                break;
            }
        }
    }

    bool parse_value(JsonValue* out, int depth)
    {
        if (depth > kMaxDepth || m_pos >= m_input.size()) {
            return false;
        }
        skip_ws();
        if (m_pos >= m_input.size()) {
            return false;
        }
        const char c = m_input[m_pos];
        if (c == '{') {
            return parse_object(out, depth + 1);
        }
        if (c == '[') {
            return parse_array(out, depth + 1);
        }
        if (c == '"') {
            out->type = JsonValue::Type::String;
            return parse_string(&out->str_val);
        }
        if (c == 't' && m_input.compare(m_pos, 4, "true") == 0) {
            m_pos += 4;
            out->type = JsonValue::Type::Bool;
            out->bool_val = true;
            return true;
        }
        if (c == 'f' && m_input.compare(m_pos, 5, "false") == 0) {
            m_pos += 5;
            out->type = JsonValue::Type::Bool;
            out->bool_val = false;
            return true;
        }
        if (c == 'n' && m_input.compare(m_pos, 4, "null") == 0) {
            m_pos += 4;
            out->type = JsonValue::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out);
        }
        return false;
    }

    bool parse_object(JsonValue* out, int depth)
    {
        out->type = JsonValue::Type::Object;
        out->object_val.clear();
        ++m_pos; // '{'
        skip_ws();
        if (m_pos < m_input.size() && m_input[m_pos] == '}') {
            ++m_pos;
            return true;
        }
        while (m_pos < m_input.size()) {
            skip_ws();
            if (m_pos >= m_input.size() || m_input[m_pos] != '"') {
                return false;
            }
            std::string key;
            if (!parse_string(&key)) {
                return false;
            }
            skip_ws();
            if (m_pos >= m_input.size() || m_input[m_pos] != ':') {
                return false;
            }
            ++m_pos;
            JsonValue val;
            if (!parse_value(&val, depth)) {
                return false;
            }
            out->object_val[std::move(key)] = std::move(val);
            skip_ws();
            if (m_pos < m_input.size() && m_input[m_pos] == ',') {
                ++m_pos;
                continue;
            }
            if (m_pos < m_input.size() && m_input[m_pos] == '}') {
                ++m_pos;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parse_array(JsonValue* out, int depth)
    {
        out->type = JsonValue::Type::Array;
        out->array_val.clear();
        ++m_pos; // '['
        skip_ws();
        if (m_pos < m_input.size() && m_input[m_pos] == ']') {
            ++m_pos;
            return true;
        }
        while (m_pos < m_input.size()) {
            JsonValue elem;
            if (!parse_value(&elem, depth)) {
                return false;
            }
            out->array_val.push_back(std::move(elem));
            skip_ws();
            if (m_pos < m_input.size() && m_input[m_pos] == ',') {
                ++m_pos;
                continue;
            }
            if (m_pos < m_input.size() && m_input[m_pos] == ']') {
                ++m_pos;
                return true;
            }
            return false;
        }
        return false;
    }

    static bool parse_hex4(const std::string& s, size_t pos, uint32_t* out)
    {
        if (pos + 4 > s.size()) {
            return false;
        }
        uint32_t v = 0;
        for (size_t i = 0; i < 4; ++i) {
            const char c = s[pos + i];
            v <<= 4;
            if (c >= '0' && c <= '9') {
                v |= static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v |= static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                v |= static_cast<uint32_t>(c - 'A' + 10);
            } else {
                return false;
            }
        }
        *out = v;
        return true;
    }

    static void append_utf8(std::string* out, uint32_t cp)
    {
        if (cp <= 0x7F) {
            out->push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out->push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out->push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out->push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
            out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool parse_string(std::string* out)
    {
        if (m_pos >= m_input.size() || m_input[m_pos] != '"') {
            return false;
        }
        ++m_pos;
        out->clear();
        while (m_pos < m_input.size()) {
            const char c = m_input[m_pos++];
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                return false;
            }
            if (c != '\\') {
                out->push_back(c);
                continue;
            }
            if (m_pos >= m_input.size()) {
                return false;
            }
            const char esc = m_input[m_pos++];
            switch (esc) {
            case '"':
            case '\\':
            case '/':
                out->push_back(esc);
                break;
            case 'b':
                out->push_back('\b');
                break;
            case 'f':
                out->push_back('\f');
                break;
            case 'n':
                out->push_back('\n');
                break;
            case 'r':
                out->push_back('\r');
                break;
            case 't':
                out->push_back('\t');
                break;
            case 'u': {
                uint32_t cp = 0;
                if (!parse_hex4(m_input, m_pos, &cp)) {
                    return false;
                }
                m_pos += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    // High surrogate: consume paired low surrogate if present.
                    if (m_pos + 6 <= m_input.size() &&
                        m_input[m_pos] == '\\' && m_input[m_pos + 1] == 'u') {
                        uint32_t low = 0;
                        if (parse_hex4(m_input, m_pos + 2, &low) && low >= 0xDC00 && low <= 0xDFFF) {
                            m_pos += 6;
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        }
                    }
                }
                append_utf8(out, cp);
                break;
            }
            default:
                return false;
            }
        }
        return false;
    }

    bool parse_number(JsonValue* out)
    {
        const size_t start = m_pos;
        bool is_float = false;
        if (m_pos < m_input.size() && m_input[m_pos] == '-') {
            ++m_pos;
        }
        if (m_pos >= m_input.size() || !std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
            return false;
        }
        while (m_pos < m_input.size() && std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
            ++m_pos;
        }
        if (m_pos < m_input.size() && m_input[m_pos] == '.') {
            is_float = true;
            ++m_pos;
            if (m_pos >= m_input.size() || !std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
                return false;
            }
            while (m_pos < m_input.size() && std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
                ++m_pos;
            }
        }
        if (m_pos < m_input.size() && (m_input[m_pos] == 'e' || m_input[m_pos] == 'E')) {
            is_float = true;
            ++m_pos;
            if (m_pos < m_input.size() && (m_input[m_pos] == '+' || m_input[m_pos] == '-')) {
                ++m_pos;
            }
            if (m_pos >= m_input.size() || !std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
                return false;
            }
            while (m_pos < m_input.size() && std::isdigit(static_cast<unsigned char>(m_input[m_pos]))) {
                ++m_pos;
            }
        }

        const std::string slice = m_input.substr(start, m_pos - start);
        char* endptr = nullptr;
        errno = 0;
        if (is_float) {
            const double v = std::strtod(slice.c_str(), &endptr);
            if (errno != 0 || endptr != slice.c_str() + slice.size()) {
                return false;
            }
            out->type = JsonValue::Type::Double;
            out->double_val = v;
        } else {
            const long long v = std::strtoll(slice.c_str(), &endptr, 10);
            if (errno != 0 || endptr != slice.c_str() + slice.size()) {
                return false;
            }
            out->type = JsonValue::Type::Int;
            out->int_val = static_cast<int64_t>(v);
        }
        return true;
    }

    const std::string& m_input;
    size_t m_pos = 0;
};

// ---------------------------------------------------------------------------
// Non-blocking POSIX AF_UNIX socket transport
// ---------------------------------------------------------------------------

struct ScopedFd {
    int fd = -1;
    explicit ScopedFd(int f = -1) : fd(f) {}
    ~ScopedFd()
    {
        if (fd >= 0) {
            ::close(fd);
        }
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
};

int
remaining_ms(std::chrono::steady_clock::time_point deadline)
{
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
        return 0;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    return ms > 0 ? static_cast<int>(ms) : 1;
}

int
connect_unix_socket(const std::string& path, int timeout_ms)
{
    if (path.empty()) {
        return -1;
    }

    struct sockaddr_un addr{};
    if (path.size() >= sizeof(addr.sun_path)) {
        return -1;
    }
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);

    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }

    if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0) {
        return fd;
    }

    if (errno != EINPROGRESS && errno != EAGAIN) {
        ::close(fd);
        return -1;
    }

    struct pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    int rc = 0;
    do {
        rc = ::poll(&pfd, 1, timeout_ms);
    } while (rc < 0 && errno == EINTR);

    if (rc <= 0) {
        ::close(fd);
        return -1;
    }

    int so_error = 0;
    socklen_t len = sizeof(so_error);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &len) != 0 || so_error != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool
send_all(int fd, const std::string& data, std::chrono::steady_clock::time_point deadline)
{
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::send(
            fd,
            data.data() + sent,
            data.size() - sent,
            MSG_NOSIGNAL
        );
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            const int wait_ms = remaining_ms(deadline);
            if (wait_ms <= 0) {
                return false;
            }
            struct pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            int rc = 0;
            do {
                rc = ::poll(&pfd, 1, wait_ms);
            } while (rc < 0 && errno == EINTR);
            if (rc <= 0) {
                return false;
            }
            continue;
        }
        return false;
    }
    return true;
}

bool
recv_line(int fd, std::string* out_line, std::chrono::steady_clock::time_point deadline)
{
    out_line->clear();
    char buf[4096];
    while (out_line->size() < kMaxResponseBytes) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            const size_t prev_size = out_line->size();
            out_line->append(buf, static_cast<size_t>(n));
            const size_t nl = out_line->find('\n', prev_size);
            if (nl != std::string::npos) {
                out_line->resize(nl);
                return true;
            }
            continue;
        }
        if (n == 0) {
            return !out_line->empty();
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            const int wait_ms = remaining_ms(deadline);
            if (wait_ms <= 0) {
                return false;
            }
            struct pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLIN;
            int rc = 0;
            do {
                rc = ::poll(&pfd, 1, wait_ms);
            } while (rc < 0 && errno == EINTR);
            if (rc <= 0) {
                return false;
            }
            continue;
        }
        return false;
    }
    return false;
}

struct RpcResult {
    bool connected = false;
    bool parsed = false;
    JsonValue root;
};

RpcResult
rpc_call(const std::string& request_json, const std::string& socket_path, int io_timeout_ms)
{
    RpcResult result;
    const std::string path = socket_path.empty() ? default_socket_path() : socket_path;
    ScopedFd sock(connect_unix_socket(path, kFastConnectTimeoutMs));
    if (sock.fd < 0) {
        return result;
    }
    result.connected = true;

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(io_timeout_ms);

    std::string payload = request_json;
    payload.push_back('\n');
    if (!send_all(sock.fd, payload, deadline)) {
        return result;
    }

    std::string response_line;
    if (!recv_line(sock.fd, &response_line, deadline)) {
        return result;
    }

    JsonParser parser(response_line);
    if (!parser.parse(&result.root) || result.root.type != JsonValue::Type::Object) {
        return result;
    }
    result.parsed = true;
    return result;
}

Status
parse_status_reply(const RpcResult& rpc)
{
    Status st;
    st.connected = rpc.connected;
    if (!rpc.parsed) {
        return st;
    }
    const auto& r = rpc.root;
    if (const auto* v = r.get("ok")) st.ok = v->as_bool();
    if (const auto* v = r.get("logged_in")) st.logged_in = v->as_bool();
    if (const auto* v = r.get("joined")) st.joined = v->as_bool();
    if (const auto* v = r.get("syncing")) st.syncing = v->as_bool();
    if (const auto* v = r.get("last_sync_ts")) st.last_sync_ts = v->as_int64();
    if (const auto* v = r.get("last_error")) st.last_error = v->as_string();
    if (st.last_error.empty()) {
        if (const auto* v = r.get("error")) st.last_error = v->as_string();
    }
    if (const auto* v = r.get("account")) st.account = v->as_string();
    if (const auto* v = r.get("password_count")) st.password_count = v->as_int32();
    if (const auto* v = r.get("totp_count")) st.totp_count = v->as_int32();
    if (const auto* v = r.get("passkey_count")) st.passkey_count = v->as_int32();
    if (const auto* v = r.get("require_auth")) st.require_auth = v->as_bool();
    if (const auto* v = r.get("auto_sync_minutes")) st.auto_sync_minutes = v->as_int32(15);
    if (const auto* v = r.get("idle_lock_minutes")) st.idle_lock_minutes = v->as_int32(30);
    if (const auto* v = r.get("login_state")) st.login_state = v->as_string();
    return st;
}

QueryReply
parse_query_reply(const RpcResult& rpc)
{
    QueryReply out;
    out.connected = rpc.connected;
    if (!rpc.parsed) {
        return out;
    }
    const auto& r = rpc.root;
    if (const auto* v = r.get("ok")) out.ok = v->as_bool();
    if (const auto* v = r.get("auth_required")) out.auth_required = v->as_bool();
    if (const auto* v = r.get("error")) out.error = v->as_string();

    if (const auto* arr = r.get("credentials"); arr && arr->type == JsonValue::Type::Array) {
        out.credentials.reserve(arr->array_val.size());
        for (const auto& item : arr->array_val) {
            if (item.type != JsonValue::Type::Object) {
                continue;
            }
            Credential cred;
            if (const auto* v = item.get("url")) cred.url = v->as_string();
            if (const auto* v = item.get("domain")) cred.domain = v->as_string();
            if (const auto* v = item.get("username")) cred.username = v->as_string();
            if (const auto* v = item.get("password")) cred.password = v->as_string();
            if (const auto* v = item.get("title")) cred.title = v->as_string();
            if (const auto* v = item.get("verification_code")) cred.verification_code = v->as_string();
            if (const auto* v = item.get("totp_expires")) cred.totp_expires = v->as_int64();
            if (const auto* v = item.get("totp_period")) cred.totp_period = v->as_int32();
            if (const auto* v = item.get("has_totp")) cred.has_totp = v->as_bool();
            if (!cred.url.empty()) {
                out.credentials.push_back(std::move(cred));
            }
        }
    }
    return out;
}

LoginReply
parse_login_reply(const RpcResult& rpc)
{
    LoginReply out;
    out.connected = rpc.connected;
    if (!rpc.parsed) {
        if (!rpc.connected) {
            out.state = "error";
            out.error = "Could not connect to iCloud Keychain daemon";
        } else {
            out.state = "error";
            out.error = "Invalid response from iCloud Keychain daemon";
        }
        return out;
    }
    const auto& r = rpc.root;
    if (const auto* v = r.get("ok")) out.ok = v->as_bool();
    if (const auto* v = r.get("state")) out.state = v->as_string();
    if (const auto* v = r.get("factor")) out.factor = v->as_string();
    if (const auto* v = r.get("message")) out.message = v->as_string();
    if (const auto* v = r.get("error")) out.error = v->as_string();
    if (const auto* v = r.get("password_count")) out.password_count = v->as_int32();
    if (const auto* arr = r.get("bottles"); arr && arr->type == JsonValue::Type::Array) {
        for (const auto& item : arr->array_val) {
            if (item.type != JsonValue::Type::Object) {
                continue;
            }
            EscrowBottle b;
            if (const auto* v = item.get("index")) b.index = v->as_int32();
            if (const auto* v = item.get("label")) b.label = v->as_string();
            out.bottles.push_back(std::move(b));
        }
    }
    return out;
}

} // namespace

std::string
default_socket_path()
{
    const char* override_env = std::getenv("ICP_ORION_SOCKET");
    if (override_env && override_env[0] != '\0') {
        return std::string(override_env);
    }

    const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
    if (runtime_dir && runtime_dir[0] != '\0') {
        struct stat st{};
        if (::stat(runtime_dir, &st) == 0 && S_ISDIR(st.st_mode)) {
            return std::string(runtime_dir) + "/icp-orion.sock";
        }
    }

    return std::string("/tmp/icp-orion-") + std::to_string(static_cast<unsigned long>(::getuid())) + ".sock";
}

bool
is_daemon_available(const std::string& socket_path)
{
    const std::string path = socket_path.empty() ? default_socket_path() : socket_path;
    ScopedFd sock(connect_unix_socket(path, kFastConnectTimeoutMs));
    return sock.fd >= 0;
}

Status
get_status(const std::string& socket_path)
{
    return parse_status_reply(rpc_call(R"({"op":"status"})", socket_path, kFastIoTimeoutMs));
}

QueryReply
query(const std::string& authority, const std::string& socket_path)
{
    std::string req = R"({"op":"query","authority":)";
    append_json_string(req, authority);
    req.push_back('}');
    return parse_query_reply(rpc_call(req, socket_path, kAuthIoTimeoutMs));
}

QueryReply
list_all(const std::string& socket_path)
{
    return parse_query_reply(rpc_call(R"({"op":"list_all"})", socket_path, kAuthIoTimeoutMs));
}

Status
sync_now(const std::string& socket_path)
{
    return parse_status_reply(rpc_call(R"({"op":"sync_now"})", socket_path, kNetworkIoTimeoutMs));
}

Status
set_config(bool require_auth, int32_t auto_sync_minutes, const std::string& socket_path)
{
    std::string req = R"({"op":"set_config","require_auth":)";
    req.append(require_auth ? "true" : "false");
    req.append(R"(,"auto_sync_minutes":)");
    req.append(std::to_string(auto_sync_minutes));
    req.push_back('}');
    return parse_status_reply(rpc_call(req, socket_path, kFastIoTimeoutMs));
}

AuthCheckReply
auth_check(const std::string& reason, const std::string& socket_path)
{
    std::string req = R"({"op":"auth_check","reason":)";
    append_json_string(req, reason);
    req.push_back('}');
    const RpcResult rpc = rpc_call(req, socket_path, kAuthIoTimeoutMs);
    AuthCheckReply out;
    out.connected = rpc.connected;
    if (!rpc.parsed) {
        return out;
    }
    const auto& r = rpc.root;
    if (const auto* v = r.get("ok")) out.ok = v->as_bool();
    if (const auto* v = r.get("authenticated")) out.authenticated = v->as_bool();
    if (const auto* v = r.get("method")) out.method = v->as_string();
    if (const auto* v = r.get("error")) out.error = v->as_string();
    return out;
}

LoginReply
login_start(const std::string& apple_id, const std::string& password, const std::string& socket_path)
{
    std::string req = R"({"op":"login_start","apple_id":)";
    append_json_string(req, apple_id);
    req.append(R"(,"password":)");
    append_json_string(req, password);
    req.push_back('}');
    return parse_login_reply(rpc_call(req, socket_path, kNetworkIoTimeoutMs));
}

LoginReply
login_2fa(const std::string& code, const std::string& socket_path)
{
    std::string req = R"({"op":"login_2fa","code":)";
    append_json_string(req, code);
    req.push_back('}');
    return parse_login_reply(rpc_call(req, socket_path, kNetworkIoTimeoutMs));
}

LoginReply
login_passcode(
    const std::string& passcode,
    int32_t bottle_index,
    bool confirm_irreversible,
    const std::string& socket_path)
{
    std::string req = R"({"op":"login_passcode","passcode":)";
    append_json_string(req, passcode);
    req.append(R"(,"bottle_index":)");
    req.append(std::to_string(bottle_index));
    req.append(R"(,"confirm_irreversible":)");
    req.append(confirm_irreversible ? "true" : "false");
    req.push_back('}');
    return parse_login_reply(rpc_call(req, socket_path, kNetworkIoTimeoutMs));
}

Status
login_cancel(const std::string& socket_path)
{
    return parse_status_reply(rpc_call(R"({"op":"login_cancel"})", socket_path, kFastIoTimeoutMs));
}

Status
logout(const std::string& socket_path)
{
    return parse_status_reply(rpc_call(R"({"op":"logout"})", socket_path, kFastIoTimeoutMs));
}

} // namespace orion::icp
