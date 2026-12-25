#include "app_password_storage.h"

#include "platform/libsecret/libsecret.h"

#include <common/src/defer.h>
#include <common/src/log.h>

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <glib.h>
#include <jsc/jsc.h>
#include "util/jsc_util.h"
#endif

#include <cstdlib>
#include <mutex>
#include <set>
#include <string>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace orion {

namespace {

constexpr int64_t kIcpPasswordIdBase = 1'000'000'000LL;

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

std::string
icp_vault_path()
{
    const std::string cfg = xdg_config_home();
    return cfg.empty() ? "" : (cfg + "/icp/vault.enc");
}

bool
is_regular_file(const std::string& path)
{
    struct stat st{};
    return !path.empty() && stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
std::string
find_icp_helper_path()
{
    const char* helper_env = std::getenv("ORION_ICP_HELPER");
    if (helper_env && helper_env[0] != '\0' && is_regular_file(helper_env)) {
        return std::string(helper_env);
    }

    const std::string cfg = xdg_config_home();
    if (!cfg.empty()) {
        const std::string candidate = cfg + "/icp/orion-export";
        if (is_regular_file(candidate)) {
            return candidate;
        }
    }

    const std::string data = xdg_data_home();
    if (!data.empty()) {
        const std::string candidate = data + "/icp/orion-export";
        if (is_regular_file(candidate)) {
            return candidate;
        }
    }

    gchar* in_path = g_find_program_in_path("orion-icp-export");
    if (in_path) {
        std::string found(in_path);
        g_free(in_path);
        return found;
    }
    return "";
}

std::vector<PasswordItemDto>
load_icp_password_items_cached()
{
    static std::mutex s_mutex;
    static bool s_loaded = false;
    static time_t s_mtime = 0;
    static off_t s_size = 0;
    static std::vector<PasswordItemDto> s_cached;

    std::lock_guard<std::mutex> lock(s_mutex);

    const std::string vault = icp_vault_path();
    if (vault.empty()) {
        return {};
    }

    struct stat st{};
    if (stat(vault.c_str(), &st) != 0) {
        s_loaded = false;
        s_cached.clear();
        return {};
    }

    if (s_loaded && st.st_mtime == s_mtime && st.st_size == s_size) {
        return s_cached;
    }

    const std::string helper = find_icp_helper_path();
    if (helper.empty()) {
        return s_cached;
    }

    const char* py_env = std::getenv("ORION_ICP_PYTHON");
    std::vector<gchar*> argv;
    if (py_env && py_env[0] != '\0' && is_regular_file(py_env)) {
        argv.push_back(const_cast<gchar*>(py_env));
    }
    argv.push_back(const_cast<gchar*>(helper.c_str()));
    argv.push_back(nullptr);

    gchar* stdout_buf = nullptr;
    gchar* stderr_buf = nullptr;
    gint exit_status = 0;
    GError* gerr = nullptr;
    defer([&] {
        g_free(stdout_buf);
        g_free(stderr_buf);
        if (gerr) {
            g_clear_error(&gerr);
        }
    });

    const gboolean ok = g_spawn_sync(
        nullptr,
        argv.data(),
        nullptr,
        G_SPAWN_DEFAULT,
        nullptr,
        nullptr,
        &stdout_buf,
        &stderr_buf,
        &exit_status,
        &gerr
    );

    if (!ok || exit_status != 0 || !stdout_buf || stdout_buf[0] == '\0') {
        log_warning("iCloud Keychain bridge failed (status=%d): %s",
            exit_status, gerr ? gerr->message : "empty output");
        return s_cached;
    }

    JSCContext* ctx = jsc_context_new();
    defer([ctx] { g_object_unref(ctx); });

    JSCValue* json_str = jsc_value_new_string(ctx, stdout_buf);
    JSCValue* fn = jsc_context_evaluate(ctx, "JSON.parse", -1);
    JSCValue* array = jsc_value_function_call(fn, JSC_TYPE_VALUE, json_str, G_TYPE_NONE);
    if (!array || !jsc_value_is_array(array)) {
        log_warning("iCloud Keychain bridge returned invalid JSON");
        return s_cached;
    }

    JSCValue* len_val = jsc_value_object_get_property(array, "length");
    const gint32 length = len_val ? jsc_value_to_int32(len_val) : 0;

    std::vector<PasswordItemDto> parsed;
    parsed.reserve(length > 0 ? static_cast<size_t>(length) : 0);

    for (gint32 i = 0; i < length; ++i) {
        JSCValue* obj = jsc_value_object_get_property_at_index(array, i);
        if (!obj || !jsc_value_is_object(obj)) {
            continue;
        }

        PasswordItemDto item{
            .id = PasswordItemId(kIcpPasswordIdBase + static_cast<int64_t>(i) + 1),
            .profile_id = ProfileId(1),
            .url = orion::jsc::value_to_string(jsc_value_object_get_property(obj, "url")),
            .username = orion::jsc::value_to_string(jsc_value_object_get_property(obj, "username")),
            .password = orion::jsc::value_to_string(jsc_value_object_get_property(obj, "password")),
            .verification_key = orion::jsc::value_to_string(jsc_value_object_get_property(obj, "verification_key")),
            .verification_code = "",
        };
        if (!item.url.empty()) {
            parsed.push_back(std::move(item));
        }
    }

    log_info("Loaded %zu iCloud Keychain credentials from %s", parsed.size(), vault.c_str());
    s_cached = std::move(parsed);
    s_mtime = st.st_mtime;
    s_size = st.st_size;
    s_loaded = true;
    return s_cached;
}
#endif

class LibsecretPasswordStorage final : public PasswordStorage {
public:
    Error
    upsert_password_items(const char* app_id, const std::vector<PasswordItemDto>& items) override
    {
        std::vector<PasswordItemDto> local_items;
        local_items.reserve(items.size());
        for (const auto& item : items) {
            if (item.id.value < kIcpPasswordIdBase) {
                local_items.push_back(item);
            }
        }
        return libsecret::upsert_password_items(app_id, local_items);
    }

    Error
    get_password_items(const char* app_id, std::vector<PasswordItemDto>* out_items) override
    {
        VERIFY(libsecret::get_password_items(app_id, out_items));

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        if (out_items) {
            std::set<std::pair<std::string, std::string>> seen;
            for (const auto& existing : *out_items) {
                seen.emplace(existing.url, existing.username);
            }
            const auto icp_items = load_icp_password_items_cached();
            out_items->reserve(out_items->size() + icp_items.size());
            for (const auto& item : icp_items) {
                if (seen.find({item.url, item.username}) == seen.end()) {
                    out_items->push_back(item);
                }
            }
        }
#endif
        SUCCEED();
    }
};

LibsecretPasswordStorage g_libsecret_password_storage;

} // namespace

PasswordStorage*
app_password_storage()
{
    return &g_libsecret_password_storage;
}

} // namespace orion
