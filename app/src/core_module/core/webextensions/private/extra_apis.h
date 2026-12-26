#pragma once

#include <common/src/log.h>
#include <common/src/uri.h>
#include <core/core_api.h>
#include <core/webextensions/extension.h>
#include <core/webextensions/package_inspector.h>
#include <core/webextensions/runtime.h>
#include <rfl/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace WebExtensions {

namespace extra_detail {

inline std::string
uri_host(const orion::Uri& uri)
{
    std::string auth = uri.authority();
    if(const auto at = auth.rfind('@'); at != std::string::npos) {
        auth.erase(0, at + 1);
    }
    if(!auth.empty() && auth.front() == '[') {
        if(const auto close = auth.find(']'); close != std::string::npos) {
            return auth.substr(1, close - 1);
        }
        return auth;
    }
    if(const auto colon = auth.rfind(':'); colon != std::string::npos) {
        auth.erase(colon);
    }
    return auth;
}

inline const rfl::Generic*
find_prop(const rfl::Generic::Object& obj, const std::string& key)
{
    auto it = std::find_if(obj.begin(), obj.end(), [&](const auto& kv) {
        return kv.first == key;
    });
    return it == obj.end() ? nullptr : &it->second;
}

inline std::optional<std::string>
get_string_prop(const rfl::Generic::Object& obj, const std::string& key)
{
    const auto* v = find_prop(obj, key);
    if(!v) return std::nullopt;
    if(const auto* s = std::get_if<std::string>(&v->get())) return *s;
    return std::nullopt;
}

inline std::optional<bool>
get_bool_prop(const rfl::Generic::Object& obj, const std::string& key)
{
    const auto* v = find_prop(obj, key);
    if(!v) return std::nullopt;
    if(const auto* b = std::get_if<bool>(&v->get())) return *b;
    return std::nullopt;
}

inline std::optional<int>
get_int_prop(const rfl::Generic::Object& obj, const std::string& key)
{
    const auto* v = find_prop(obj, key);
    if(!v) return std::nullopt;
    if(const auto* i = std::get_if<int64_t>(&v->get())) return static_cast<int>(*i);
    if(const auto* d = std::get_if<double>(&v->get())) return static_cast<int>(*d);
    return std::nullopt;
}

inline std::optional<double>
get_double_prop(const rfl::Generic::Object& obj, const std::string& key)
{
    const auto* v = find_prop(obj, key);
    if(!v) return std::nullopt;
    if(const auto* d = std::get_if<double>(&v->get())) return *d;
    if(const auto* i = std::get_if<int64_t>(&v->get())) return static_cast<double>(*i);
    return std::nullopt;
}

inline std::vector<std::string>
get_string_array_prop(const rfl::Generic::Object& obj, const std::string& key)
{
    std::vector<std::string> out;
    const auto* v = find_prop(obj, key);
    if(!v) return out;
    const auto* arr = std::get_if<rfl::Generic::Array>(&v->get());
    if(!arr) return out;
    for(const auto& item : *arr) {
        if(const auto* s = std::get_if<std::string>(&item.get())) {
            out.push_back(*s);
        }
    }
    return out;
}

inline std::vector<int>
get_int_array_prop(const rfl::Generic::Object& obj, const std::string& key)
{
    std::vector<int> out;
    const auto* v = find_prop(obj, key);
    if(!v) return out;
    const auto* arr = std::get_if<rfl::Generic::Array>(&v->get());
    if(!arr) return out;
    for(const auto& item : *arr) {
        if(const auto* i = std::get_if<int64_t>(&item.get())) {
            out.push_back(static_cast<int>(*i));
        } else if(const auto* d = std::get_if<double>(&item.get())) {
            out.push_back(static_cast<int>(*d));
        }
    }
    return out;
}

inline std::string
to_lower_ascii(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

inline bool
is_pure_ascii(const std::string& s)
{
    for(unsigned char c : s) {
        if(c > 0x7FU) return false;
    }
    return true;
}

inline bool
cookie_domain_matches(const std::string& cookie_domain, bool host_only, const std::string& host)
{
    if(host.empty()) return true;
    const std::string h = to_lower_ascii(host);
    std::string d = to_lower_ascii(cookie_domain);
    while(!d.empty() && d.front() == '.') {
        d.erase(d.begin());
    }
    if(host_only) {
        return h == d;
    }
    if(h == d) return true;
    if(h.size() > d.size() && h.compare(h.size() - d.size(), d.size(), d) == 0) {
        return h[h.size() - d.size() - 1] == '.';
    }
    return false;
}

inline bool
cookie_path_matches(const std::string& cookie_path, const std::string& req_path)
{
    if(cookie_path.empty() || cookie_path == "/") return true;
    const std::string path = req_path.empty() ? "/" : req_path;
    if(path == cookie_path) return true;
    if(path.size() > cookie_path.size()
        && path.compare(0, cookie_path.size(), cookie_path) == 0) {
        return cookie_path.back() == '/' || path[cookie_path.size()] == '/';
    }
    return false;
}

inline rfl::Generic
cookie_to_generic(const WebExtensionCookie& c)
{
    rfl::Generic::Object obj;
    obj["name"] = c.name;
    obj["value"] = c.value;
    obj["domain"] = c.domain;
    obj["hostOnly"] = c.host_only;
    obj["path"] = c.path.empty() ? std::string("/") : c.path;
    obj["secure"] = c.secure;
    obj["httpOnly"] = c.http_only;
    obj["sameSite"] = c.same_site.empty() ? std::string("unspecified") : c.same_site;
    obj["session"] = c.session;
    if(c.expiration_date) {
        obj["expirationDate"] = *c.expiration_date;
    }
    obj["storeId"] = c.store_id.empty() ? std::string("0") : c.store_id;
    return rfl::Generic(std::move(obj));
}

inline std::string
escape_regex_literal(const std::string& text)
{
    std::string out;
    out.reserve(text.size() * 2);
    for(char c : text) {
        switch(c) {
        case '.': case '+': case '?': case '^': case '$':
        case '(': case ')': case '[': case ']': case '{':
        case '}': case '\\': case '|': case '*':
            out.push_back('\\');
            out.push_back(c);
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    return out;
}

inline std::optional<std::string>
dnr_url_filter_to_webkit_regex(const std::string& url_filter)
{
    if(!is_pure_ascii(url_filter)) {
        return std::nullopt;
    }
    if(url_filter.empty() || url_filter == "*") {
        return std::string(".*");
    }

    std::string out;
    size_t i = 0;
    const size_t n = url_filter.size();

    if(n >= 2 && url_filter[0] == '|' && url_filter[1] == '|') {
        out += "^https?://([^/]+\\.)?";
        i = 2;
    } else if(url_filter[0] == '|') {
        out += '^';
        i = 1;
    }

    for(; i < n; ++i) {
        const char c = url_filter[i];
        if(c == '|' && i + 1 == n) {
            out += '$';
        } else if(c == '*') {
            out += ".*";
        } else if(c == '^') {
            out += "([^a-zA-Z0-9_.%-]|$)";
        } else {
            switch(c) {
            case '.': case '+': case '?': case '$':
            case '(': case ')': case '[': case ']': case '{':
            case '}': case '\\': case '|':
                out.push_back('\\');
                out.push_back(c);
                break;
            default:
                out.push_back(c);
                break;
            }
        }
    }
    return out;
}

inline std::optional<std::string>
map_dnr_resource_type(const std::string& rt)
{
    if(rt == "main_frame" || rt == "sub_frame") return std::string("document");
    if(rt == "stylesheet") return std::string("style-sheet");
    if(rt == "script") return std::string("script");
    if(rt == "image") return std::string("image");
    if(rt == "font") return std::string("font");
    if(rt == "media" || rt == "object") return std::string("media");
    if(rt == "popup") return std::string("popup");
    if(rt == "xmlhttprequest" || rt == "ping" || rt == "websocket"
        || rt == "other" || rt == "csp_report" || rt == "webtransport"
        || rt == "webbundle") {
        return std::string("raw");
    }
    return std::nullopt;
}

inline bool
is_webkit_safe_regex(const std::string& regex)
{
    if(regex.empty() || !is_pure_ascii(regex)) return false;
    // WebKit Content Blocker regex engine does not support lookarounds or backreferences.
    if(regex.find("(?=") != std::string::npos
        || regex.find("(?!") != std::string::npos
        || regex.find("(?<=") != std::string::npos
        || regex.find("(?<!") != std::string::npos) {
        return false;
    }
    for(size_t i = 0; i + 1 < regex.size(); ++i) {
        if(regex[i] == '\\') {
            const char next = regex[i + 1];
            if(next >= '1' && next <= '9') return false;
            ++i;
        }
    }
    return true;
}

inline std::vector<std::string>
normalize_webkit_domains(const std::vector<std::string>& raw_domains)
{
    std::vector<std::string> out;
    for(const auto& raw : raw_domains) {
        if(raw.empty() || !is_pure_ascii(raw)) continue;
        std::string d = to_lower_ascii(raw);
        while(!d.empty() && d.front() == '.') d.erase(d.begin());
        if(d.empty()) continue;
        if(d.front() != '*') {
            d = "*" + d;
        }
        out.push_back(std::move(d));
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace extra_detail

// ============================================================================
// commands API
// ============================================================================

class CommandsImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    void load_extension(const WebExtension& extension)
    {
        const std::string ext_id = extension.extension_id().value;
        std::vector<WebExtensionCommandInfo> commands;
        if(auto manifest_data = extension.resources().data_for_path("manifest.json")) {
            const std::string json = strip_utf8_bom(std::string_view(
                reinterpret_cast<const char*>(manifest_data->data), manifest_data->datalen));
            if(auto parsed = rfl::json::read<rfl::Generic>(json)) {
                if(const auto* root = std::get_if<rfl::Generic::Object>(&parsed->get())) {
                    if(const auto* cmds_val = extra_detail::find_prop(*root, "commands")) {
                        if(const auto* cmds_obj = std::get_if<rfl::Generic::Object>(&cmds_val->get())) {
                            for(const auto& [name, entry_val] : *cmds_obj) {
                                const auto* entry = std::get_if<rfl::Generic::Object>(&entry_val.get());
                                if(!entry) continue;
                                WebExtensionCommandInfo info;
                                info.name = name;
                                info.description = extra_detail::get_string_prop(*entry, "description").value_or("");
                                if(const auto* sk_val = extra_detail::find_prop(*entry, "suggested_key")) {
                                    if(const auto* sk_str = std::get_if<std::string>(&sk_val->get())) {
                                        info.shortcut = *sk_str;
                                    } else if(const auto* sk_obj = std::get_if<rfl::Generic::Object>(&sk_val->get())) {
                                        if(auto s = extra_detail::get_string_prop(*sk_obj, "linux")) {
                                            info.shortcut = *s;
                                        } else if(auto s2 = extra_detail::get_string_prop(*sk_obj, "default")) {
                                            info.shortcut = *s2;
                                        }
                                    }
                                }
                                commands.push_back(std::move(info));
                            }
                        }
                    }
                }
            }
        }
        if(commands.empty()) {
            m_commands.erase(ext_id);
        } else {
            m_commands[ext_id] = std::move(commands);
        }
    }

    void clear_extension(const std::string& extension_id)
    {
        m_commands.erase(extension_id);
    }

    void clear_all()
    {
        m_commands.clear();
    }

    std::vector<WebExtensionCommandInfo> commands_for_extension(const std::string& extension_id) const
    {
        auto it = m_commands.find(extension_id);
        return it == m_commands.end() ? std::vector<WebExtensionCommandInfo>{} : it->second;
    }

    void trigger_command(
        const std::string& command,
        std::optional<std::string> extension_id,
        WebExtensionsRuntime* runtime)
    {
        if(command.empty()) return;
        const bool is_action_cmd =
            command == "_execute_action"
            || command == "_execute_browser_action"
            || command == "_execute_page_action";

        if(extension_id) {
            if(is_action_cmd) {
                if(runtime) runtime->trigger_action_clicked(orion::ExtensionId(*extension_id));
            } else {
                onCommand.notify_extension(*extension_id, command);
            }
            return;
        }

        for(const auto& [ext_id, list] : m_commands) {
            const bool declared = std::any_of(list.begin(), list.end(), [&](const auto& c) {
                return c.name == command;
            });
            if(!declared) continue;
            if(is_action_cmd) {
                if(runtime) runtime->trigger_action_clicked(orion::ExtensionId(ext_id));
            } else {
                onCommand.notify_extension(ext_id, command);
            }
        }
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string&,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        if(function == "getAll") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            std::vector<rfl::Generic> result;
            for(const auto& cmd : commands_for_extension(extension_id)) {
                rfl::Generic::Object obj;
                obj["name"] = cmd.name;
                obj["description"] = cmd.description;
                obj["shortcut"] = cmd.shortcut;
                result.emplace_back(std::move(obj));
            }
            promise.resolve(result);
            return true;
        }
        error = "Unknown Commands function: " + function;
        return false;
    }

    bool handle_event(
        int listener,
        const std::string& event,
        const std::string& command,
        const std::string& registration_arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        if(event == "onCommand") {
            if(command == "add") {
                onCommand.addListener(
                    webview, listener, registration_arguments_json,
                    extension_id, script_world, security_profile);
                return true;
            }
            if(command == "remove") {
                onCommand.removeListener(webview, listener, script_world);
                return true;
            }
        }
        error = "Unknown Commands event: " + event;
        return false;
    }

    v2::Listener<std::string> onCommand;

private:
    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<std::string, std::vector<WebExtensionCommandInfo>> m_commands;
};

// ============================================================================
// cookies API
// ============================================================================

class CookiesImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        auto parsed_args = rfl::json::read<rfl::Generic>(arguments_json.empty() ? "{}" : arguments_json);
        const rfl::Generic::Object empty_obj{};
        const rfl::Generic::Object* args = parsed_args
            ? std::get_if<rfl::Generic::Object>(&parsed_args->get())
            : nullptr;
        if(!args) args = &empty_obj;

        if(function == "getAllCookieStores") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            rfl::Generic::Object store;
            store["id"] = (runtime && runtime->private_mode() == orion::PrivateMode::yes)
                ? std::string("1")
                : std::string("0");
            store["tabIds"] = rfl::Generic::Array{};
            promise.resolve(std::vector<rfl::Generic>{rfl::Generic(std::move(store))});
            return true;
        }

        const auto* details_val = extra_detail::find_prop(*args, "details");
        const auto* details = details_val
            ? std::get_if<rfl::Generic::Object>(&details_val->get())
            : nullptr;
        if(!details) details = &empty_obj;

        if(function == "get") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto url = extra_detail::get_string_prop(*details, "url");
            const auto name = extra_detail::get_string_prop(*details, "name");
            if(!url || !name) {
                promise.reject("cookies.get requires details.url and details.name");
                return true;
            }
            if(!runtime || !runtime->platform_bridge().cookies_get_all) {
                promise.resolve(rfl::Generic());
                return true;
            }
            const orion::Uri parsed_url = orion::Uri::parse_strict(url->c_str());
            const std::string req_host = extra_detail::uri_host(parsed_url);
            const std::string req_path = parsed_url.path().empty() ? "/" : parsed_url.path();
            const bool is_https = extra_detail::to_lower_ascii(parsed_url.scheme()) == "https";
            runtime->platform_bridge().cookies_get_all(
                url,
                [promise, name = *name, req_host, req_path, is_https](
                    std::vector<WebExtensionCookie> cookies,
                    std::optional<std::string> err) mutable {
                    if(err) {
                        promise.reject(*err);
                        return;
                    }
                    const WebExtensionCookie* best = nullptr;
                    for(const auto& c : cookies) {
                        if(c.name != name) continue;
                        if(c.secure && !is_https) continue;
                        if(!extra_detail::cookie_domain_matches(c.domain, c.host_only, req_host)) continue;
                        if(!extra_detail::cookie_path_matches(c.path, req_path)) continue;
                        if(!best || c.path.size() > best->path.size()) {
                            best = &c;
                        }
                    }
                    if(best) {
                        promise.resolve(extra_detail::cookie_to_generic(*best));
                    } else {
                        promise.resolve(rfl::Generic());
                    }
                });
            return true;
        }

        if(function == "getAll") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            if(!runtime || !runtime->platform_bridge().cookies_get_all) {
                promise.resolve(std::vector<rfl::Generic>{});
                return true;
            }
            const auto url = extra_detail::get_string_prop(*details, "url");
            const auto name = extra_detail::get_string_prop(*details, "name");
            const auto domain = extra_detail::get_string_prop(*details, "domain");
            const auto path = extra_detail::get_string_prop(*details, "path");
            const auto secure = extra_detail::get_bool_prop(*details, "secure");
            const auto session = extra_detail::get_bool_prop(*details, "session");
            runtime->platform_bridge().cookies_get_all(
                url,
                [promise, url, name, domain, path, secure, session](
                    std::vector<WebExtensionCookie> cookies,
                    std::optional<std::string> err) mutable {
                    if(err) {
                        promise.reject(*err);
                        return;
                    }
                    std::string req_host;
                    std::string req_path;
                    bool is_https = true;
                    if(url && !url->empty()) {
                        const orion::Uri parsed_url = orion::Uri::parse_strict(url->c_str());
                        req_host = extra_detail::uri_host(parsed_url);
                        req_path = parsed_url.path().empty() ? "/" : parsed_url.path();
                        is_https = extra_detail::to_lower_ascii(parsed_url.scheme()) == "https";
                    }
                    std::vector<rfl::Generic> out;
                    for(const auto& c : cookies) {
                        if(name && c.name != *name) continue;
                        if(domain && !extra_detail::cookie_domain_matches(c.domain, false, *domain)
                            && extra_detail::to_lower_ascii(c.domain) != extra_detail::to_lower_ascii(*domain)) {
                            continue;
                        }
                        if(path && c.path != *path) continue;
                        if(secure && c.secure != *secure) continue;
                        if(session && c.session != *session) continue;
                        if(url && !url->empty()) {
                            if(c.secure && !is_https) continue;
                            if(!extra_detail::cookie_domain_matches(c.domain, c.host_only, req_host)) continue;
                            if(!extra_detail::cookie_path_matches(c.path, req_path)) continue;
                        }
                        out.push_back(extra_detail::cookie_to_generic(c));
                    }
                    promise.resolve(out);
                });
            return true;
        }

        if(function == "set") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto url = extra_detail::get_string_prop(*details, "url");
            if(!url || url->empty()) {
                promise.reject("cookies.set requires details.url");
                return true;
            }
            if(!runtime || !runtime->platform_bridge().cookies_set) {
                promise.reject("cookies.set bridge is unavailable");
                return true;
            }
            const orion::Uri parsed_url = orion::Uri::parse_strict(url->c_str());
            WebExtensionCookie cookie;
            cookie.name = extra_detail::get_string_prop(*details, "name").value_or("");
            cookie.value = extra_detail::get_string_prop(*details, "value").value_or("");
            if(auto dom = extra_detail::get_string_prop(*details, "domain"); dom && !dom->empty()) {
                cookie.domain = *dom;
                cookie.host_only = false;
            } else {
                cookie.domain = extra_detail::uri_host(parsed_url);
                cookie.host_only = true;
            }
            if(auto p = extra_detail::get_string_prop(*details, "path"); p && !p->empty()) {
                cookie.path = *p;
            } else {
                cookie.path = "/";
            }
            cookie.secure = extra_detail::get_bool_prop(*details, "secure")
                .value_or(extra_detail::to_lower_ascii(parsed_url.scheme()) == "https");
            cookie.http_only = extra_detail::get_bool_prop(*details, "httpOnly").value_or(false);
            cookie.same_site = extra_detail::get_string_prop(*details, "sameSite").value_or("lax");
            if(auto exp = extra_detail::get_double_prop(*details, "expirationDate")) {
                cookie.expiration_date = *exp;
                cookie.session = false;
            } else {
                cookie.session = true;
            }
            cookie.store_id = extra_detail::get_string_prop(*details, "storeId").value_or("0");

            auto self_world = m_profile_world;
            runtime->platform_bridge().cookies_set(
                cookie,
                [this, self_world, promise](
                    std::optional<WebExtensionCookie> saved,
                    std::optional<std::string> err) mutable {
                    if(err) {
                        promise.reject(*err);
                        return;
                    }
                    if(saved) {
                        const rfl::Generic cookie_obj = extra_detail::cookie_to_generic(*saved);
                        if(!self_world.expired()) {
                            rfl::Generic::Object change;
                            change["removed"] = false;
                            change["cookie"] = cookie_obj;
                            change["cause"] = std::string("explicit");
                            onChanged.notify(rfl::Generic(std::move(change)));
                        }
                        promise.resolve(cookie_obj);
                    } else {
                        promise.resolve(rfl::Generic());
                    }
                });
            return true;
        }

        if(function == "remove") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto url = extra_detail::get_string_prop(*details, "url");
            const auto name = extra_detail::get_string_prop(*details, "name");
            const std::string store_id = extra_detail::get_string_prop(*details, "storeId").value_or("0");
            if(!url || !name) {
                promise.reject("cookies.remove requires details.url and details.name");
                return true;
            }
            if(!runtime || !runtime->platform_bridge().cookies_remove) {
                promise.resolve(rfl::Generic());
                return true;
            }
            auto self_world = m_profile_world;
            runtime->platform_bridge().cookies_remove(
                *url, *name,
                [this, self_world, promise, url = *url, name = *name, store_id](
                    std::optional<std::string> err) mutable {
                    if(err) {
                        promise.reject(*err);
                        return;
                    }
                    rfl::Generic::Object removed;
                    removed["url"] = url;
                    removed["name"] = name;
                    removed["storeId"] = store_id;
                    if(!self_world.expired()) {
                        const orion::Uri parsed_url = orion::Uri::parse_strict(url.c_str());
                        WebExtensionCookie stub;
                        stub.name = name;
                        stub.domain = extra_detail::uri_host(parsed_url);
                        stub.path = parsed_url.path().empty() ? "/" : parsed_url.path();
                        stub.store_id = store_id;
                        rfl::Generic::Object change;
                        change["removed"] = true;
                        change["cookie"] = extra_detail::cookie_to_generic(stub);
                        change["cause"] = std::string("explicit");
                        onChanged.notify(rfl::Generic(std::move(change)));
                    }
                    promise.resolve(rfl::Generic(std::move(removed)));
                });
            return true;
        }

        error = "Unknown Cookies function: " + function;
        return false;
    }

    bool handle_event(
        int listener,
        const std::string& event,
        const std::string& command,
        const std::string& registration_arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        if(event == "onChanged") {
            if(command == "add") {
                onChanged.addListener(
                    webview, listener, registration_arguments_json,
                    extension_id, script_world, security_profile);
                return true;
            }
            if(command == "remove") {
                onChanged.removeListener(webview, listener, script_world);
                return true;
            }
        }
        error = "Unknown Cookies event: " + event;
        return false;
    }

    v2::Listener<rfl::Generic> onChanged;

private:
    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
};

// ============================================================================
// declarativeNetRequest API -> WebKitUserContentFilter compiler
// ============================================================================

class DeclarativeNetRequestImpl {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
    {
        m_profile_world = std::move(profile_world);
    }

    void load_extension(const WebExtension& extension)
    {
        const std::string ext_id = extension.extension_id().value;
        auto& state = m_states[ext_id];
        state.static_rulesets.clear();
        state.enabled_ruleset_ids.clear();

        if(auto manifest_data = extension.resources().data_for_path("manifest.json")) {
            const std::string json = strip_utf8_bom(std::string_view(
                reinterpret_cast<const char*>(manifest_data->data), manifest_data->datalen));
            if(auto parsed = rfl::json::read<rfl::Generic>(json)) {
                if(const auto* root = std::get_if<rfl::Generic::Object>(&parsed->get())) {
                    if(const auto* dnr_val = extra_detail::find_prop(*root, "declarative_net_request")) {
                        if(const auto* dnr_obj = std::get_if<rfl::Generic::Object>(&dnr_val->get())) {
                            if(const auto* rr_val = extra_detail::find_prop(*dnr_obj, "rule_resources")) {
                                if(const auto* rr_arr = std::get_if<rfl::Generic::Array>(&rr_val->get())) {
                                    for(const auto& item : *rr_arr) {
                                        const auto* obj = std::get_if<rfl::Generic::Object>(&item.get());
                                        if(!obj) continue;
                                        const auto id = extra_detail::get_string_prop(*obj, "id");
                                        const auto path = extra_detail::get_string_prop(*obj, "path");
                                        if(!id || id->empty() || !path || path->empty()) continue;
                                        StaticRuleset rs;
                                        rs.id = *id;
                                        rs.path = *path;
                                        rs.default_enabled = extra_detail::get_bool_prop(*obj, "enabled").value_or(false);
                                        if(rs.default_enabled) {
                                            state.enabled_ruleset_ids.insert(rs.id);
                                        }
                                        state.static_rulesets[rs.id] = std::move(rs);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        if(!state.enabled_ruleset_ids.empty() || !state.dynamic_rules.empty() || !state.session_rules.empty()) {
            rebuild_and_apply_filter(ext_id, &extension, nullptr);
        }
    }

    void reapply_all_filters()
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        if(!runtime) return;
        for(const auto& [ext_id, state] : m_states) {
            if(state.enabled_ruleset_ids.empty()
                && state.dynamic_rules.empty()
                && state.session_rules.empty()) {
                continue;
            }
            auto ext = runtime->extension_for_id(orion::ExtensionId(ext_id));
            rebuild_and_apply_filter(ext_id, ext.get(), nullptr);
        }
    }

    void clear_extension(const std::string& extension_id)
    {
        m_states.erase(extension_id);
        if(auto world = m_profile_world.lock()) {
            if(auto* runtime = world->runtime(); runtime && runtime->platform_bridge().remove_dnr_filter) {
                runtime->platform_bridge().remove_dnr_filter(filter_id_for(extension_id));
            }
        }
    }

    void clear_all()
    {
        std::vector<std::string> ids;
        ids.reserve(m_states.size());
        for(const auto& [ext_id, _] : m_states) {
            ids.push_back(ext_id);
        }
        m_states.clear();
        if(auto world = m_profile_world.lock()) {
            if(auto* runtime = world->runtime(); runtime && runtime->platform_bridge().remove_dnr_filter) {
                for(const auto& ext_id : ids) {
                    runtime->platform_bridge().remove_dnr_filter(filter_id_for(ext_id));
                }
            }
        }
    }

    bool handle_call(
        int promise_id,
        const std::string& function,
        const std::string& arguments_json,
        orion::bridge::WebViewBridge& webview,
        const std::string& extension_id,
        const std::string& script_world,
        v2::SecurityProfile security_profile,
        std::string& error)
    {
        auto parsed_args = rfl::json::read<rfl::Generic>(arguments_json.empty() ? "{}" : arguments_json);
        const rfl::Generic::Object empty_obj{};
        const rfl::Generic::Object* args = parsed_args
            ? std::get_if<rfl::Generic::Object>(&parsed_args->get())
            : nullptr;
        if(!args) args = &empty_obj;

        auto& state = m_states[extension_id];

        if(function == "getEnabledRulesets") {
            v2::Promise<std::vector<std::string>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            std::vector<std::string> ids(
                state.enabled_ruleset_ids.begin(), state.enabled_ruleset_ids.end());
            promise.resolve(ids);
            return true;
        }

        if(function == "updateEnabledRulesets") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto* opts_val = extra_detail::find_prop(*args, "options");
            const auto* opts = opts_val
                ? std::get_if<rfl::Generic::Object>(&opts_val->get())
                : args;
            if(opts) {
                for(const auto& id : extra_detail::get_string_array_prop(*opts, "disableRulesetIds")) {
                    state.enabled_ruleset_ids.erase(id);
                }
                for(const auto& id : extra_detail::get_string_array_prop(*opts, "enableRulesetIds")) {
                    if(state.static_rulesets.contains(id)) {
                        state.enabled_ruleset_ids.insert(id);
                    }
                }
            }
            auto ext = resolve_extension(extension_id);
            rebuild_and_apply_filter(extension_id, ext.get(), [promise](std::optional<std::string>) mutable {
                promise.resolve();
            });
            return true;
        }

        if(function == "getDynamicRules" || function == "getSessionRules") {
            v2::Promise<std::vector<rfl::Generic>> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto& rule_map = (function == "getDynamicRules")
                ? state.dynamic_rules
                : state.session_rules;
            std::set<int> filter_ids;
            if(const auto* filter_val = extra_detail::find_prop(*args, "filter")) {
                if(const auto* filter_obj = std::get_if<rfl::Generic::Object>(&filter_val->get())) {
                    for(int rid : extra_detail::get_int_array_prop(*filter_obj, "ruleIds")) {
                        filter_ids.insert(rid);
                    }
                }
            }
            std::vector<rfl::Generic> out;
            for(const auto& [id, rule] : rule_map) {
                if(!filter_ids.empty() && !filter_ids.contains(id)) continue;
                out.push_back(rule);
            }
            promise.resolve(out);
            return true;
        }

        if(function == "updateDynamicRules" || function == "updateSessionRules") {
            v2::Promise<void> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            auto& rule_map = (function == "updateDynamicRules")
                ? state.dynamic_rules
                : state.session_rules;
            const auto* opts_val = extra_detail::find_prop(*args, "options");
            const auto* opts = opts_val
                ? std::get_if<rfl::Generic::Object>(&opts_val->get())
                : args;
            if(opts) {
                for(int rid : extra_detail::get_int_array_prop(*opts, "removeRuleIds")) {
                    rule_map.erase(rid);
                }
                if(const auto* add_val = extra_detail::find_prop(*opts, "addRules")) {
                    if(const auto* add_arr = std::get_if<rfl::Generic::Array>(&add_val->get())) {
                        for(const auto& rule_val : *add_arr) {
                            const auto* rule_obj = std::get_if<rfl::Generic::Object>(&rule_val.get());
                            if(!rule_obj) continue;
                            auto id = extra_detail::get_int_prop(*rule_obj, "id");
                            if(!id || *id <= 0) continue;
                            rule_map[*id] = rule_val;
                        }
                    }
                }
            }
            auto ext = resolve_extension(extension_id);
            rebuild_and_apply_filter(extension_id, ext.get(), [promise](std::optional<std::string>) mutable {
                promise.resolve();
            });
            return true;
        }

        if(function == "getAvailableStaticRuleCount") {
            v2::Promise<int> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            constexpr int kGuaranteedStaticRuleLimit = 30000;
            size_t count = 0;
            auto ext = resolve_extension(extension_id);
            for(const auto& rs_id : state.enabled_ruleset_ids) {
                auto it = state.static_rulesets.find(rs_id);
                if(it == state.static_rulesets.end()) continue;
                ensure_ruleset_loaded(it->second, ext.get());
                count += it->second.rules.size();
            }
            const int available = count >= static_cast<size_t>(kGuaranteedStaticRuleLimit)
                ? 0
                : kGuaranteedStaticRuleLimit - static_cast<int>(count);
            promise.resolve(available);
            return true;
        }

        if(function == "isRegexSupported") {
            v2::Promise<rfl::Generic> promise(
                extension_id, webview, promise_id, script_world, security_profile);
            const auto* opts_val = extra_detail::find_prop(*args, "regexOptions");
            const auto* opts = opts_val
                ? std::get_if<rfl::Generic::Object>(&opts_val->get())
                : args;
            const std::string regex = opts
                ? extra_detail::get_string_prop(*opts, "regex").value_or("")
                : "";
            const bool supported = extra_detail::is_webkit_safe_regex(regex);
            rfl::Generic::Object res;
            res["isSupported"] = supported;
            if(!supported) {
                res["reason"] = std::string("syntaxError");
            }
            promise.resolve(rfl::Generic(std::move(res)));
            return true;
        }

        error = "Unknown DeclarativeNetRequest function: " + function;
        return false;
    }

    bool handle_event(
        int,
        const std::string& event,
        const std::string&,
        const std::string&,
        orion::bridge::WebViewBridge&,
        const std::string&,
        const std::string&,
        v2::SecurityProfile,
        std::string& error)
    {
        if(event == "onRuleMatchedDebug") {
            return true;
        }
        error = "Unknown DeclarativeNetRequest event: " + event;
        return false;
    }

private:
    struct StaticRuleset {
        std::string id;
        std::string path;
        bool default_enabled = false;
        bool loaded = false;
        std::vector<rfl::Generic> rules;
    };

    struct ExtensionDnrState {
        std::map<std::string, StaticRuleset> static_rulesets;
        std::set<std::string> enabled_ruleset_ids;
        std::map<int, rfl::Generic> dynamic_rules;
        std::map<int, rfl::Generic> session_rules;
    };

    static std::string filter_id_for(const std::string& extension_id)
    {
        return "dnr-" + extension_id;
    }

    std::shared_ptr<WebExtension> resolve_extension(const std::string& extension_id) const
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        return runtime ? runtime->extension_for_id(orion::ExtensionId(extension_id)) : nullptr;
    }

    static void ensure_ruleset_loaded(StaticRuleset& rs, const WebExtension* extension)
    {
        if(rs.loaded || !extension) return;
        rs.loaded = true;
        auto data = extension->resources().data_for_path(rs.path);
        if(!data) {
            orion::log_warning(
                "WebExtensions DNR: ruleset resource not found for %s: %s",
                extension->extension_id().value.c_str(), rs.path.c_str());
            return;
        }
        const std::string json = strip_utf8_bom(std::string_view(
            reinterpret_cast<const char*>(data->data), data->datalen));
        auto parsed = rfl::json::read<rfl::Generic>(json);
        if(!parsed) {
            orion::log_warning(
                "WebExtensions DNR: failed to parse ruleset JSON %s", rs.path.c_str());
            return;
        }
        if(const auto* arr = std::get_if<rfl::Generic::Array>(&parsed->get())) {
            rs.rules = *arr;
        }
    }

    static void translate_dnr_rule(
        const rfl::Generic& rule_val,
        std::vector<rfl::Generic>& block_rules,
        std::vector<rfl::Generic>& allow_rules)
    {
        const auto* rule = std::get_if<rfl::Generic::Object>(&rule_val.get());
        if(!rule) return;

        const auto* action_val = extra_detail::find_prop(*rule, "action");
        const auto* cond_val = extra_detail::find_prop(*rule, "condition");
        if(!action_val || !cond_val) return;
        const auto* action = std::get_if<rfl::Generic::Object>(&action_val->get());
        const auto* cond = std::get_if<rfl::Generic::Object>(&cond_val->get());
        if(!action || !cond) return;

        const std::string action_type = extra_detail::get_string_prop(*action, "type").value_or("");
        std::string webkit_action_type;
        bool is_allow = false;
        if(action_type == "block") {
            webkit_action_type = "block";
        } else if(action_type == "allow" || action_type == "allowAllRequests") {
            webkit_action_type = "ignore-previous-rules";
            is_allow = true;
        } else if(action_type == "upgradeScheme") {
            webkit_action_type = "make-https";
        } else {
            return;
        }

        // Build URL filter regex(es). If requestDomains is specified without urlFilter/regexFilter,
        // chunk domains into small regex groups so WebKit's DFA compiler stays fast and compact.
        std::vector<std::string> url_filters;
        const auto raw_url_filter = extra_detail::get_string_prop(*cond, "urlFilter");
        const auto raw_regex_filter = extra_detail::get_string_prop(*cond, "regexFilter");
        const auto req_domains = extra_detail::get_string_array_prop(*cond, "requestDomains");

        if(raw_regex_filter && !raw_regex_filter->empty()) {
            if(!extra_detail::is_webkit_safe_regex(*raw_regex_filter)) {
                return;
            }
            url_filters.push_back(*raw_regex_filter);
        } else if(raw_url_filter && !raw_url_filter->empty()) {
            auto compiled = extra_detail::dnr_url_filter_to_webkit_regex(*raw_url_filter);
            if(!compiled) return;
            url_filters.push_back(std::move(*compiled));
        } else if(!req_domains.empty()) {
            std::vector<std::string> clean_domains;
            clean_domains.reserve(req_domains.size());
            for(const auto& d : req_domains) {
                if(d.empty() || !extra_detail::is_pure_ascii(d)) continue;
                std::string ld = extra_detail::to_lower_ascii(d);
                while(!ld.empty() && ld.front() == '.') ld.erase(ld.begin());
                if(!ld.empty()) clean_domains.push_back(std::move(ld));
            }
            if(clean_domains.empty()) return;
            constexpr size_t kDomainsPerChunk = 25;
            for(size_t offset = 0; offset < clean_domains.size(); offset += kDomainsPerChunk) {
                const size_t end = std::min(offset + kDomainsPerChunk, clean_domains.size());
                std::string rx = "^https?://([^/]+\\.)?(";
                for(size_t j = offset; j < end; ++j) {
                    if(j > offset) rx.push_back('|');
                    rx += extra_detail::escape_regex_literal(clean_domains[j]);
                }
                rx += ")([:/?#]|$)";
                url_filters.push_back(std::move(rx));
            }
        } else {
            url_filters.push_back(".*");
        }

        // Map resourceTypes / excludedResourceTypes.
        std::vector<std::string> webkit_resource_types;
        const auto rtypes = extra_detail::get_string_array_prop(*cond, "resourceTypes");
        const auto ex_rtypes = extra_detail::get_string_array_prop(*cond, "excludedResourceTypes");
        if(!rtypes.empty()) {
            for(const auto& rt : rtypes) {
                if(auto mapped = extra_detail::map_dnr_resource_type(rt)) {
                    webkit_resource_types.push_back(std::move(*mapped));
                }
            }
            std::sort(webkit_resource_types.begin(), webkit_resource_types.end());
            webkit_resource_types.erase(
                std::unique(webkit_resource_types.begin(), webkit_resource_types.end()),
                webkit_resource_types.end());
            if(webkit_resource_types.empty()) {
                return;
            }
        } else if(!ex_rtypes.empty()) {
            std::set<std::string> excluded;
            for(const auto& rt : ex_rtypes) {
                if(auto mapped = extra_detail::map_dnr_resource_type(rt)) {
                    excluded.insert(*mapped);
                }
            }
            static const char* const kAllWebKitTypes[] = {
                "document", "image", "style-sheet", "script", "font", "raw", "media", "popup"
            };
            for(const char* t : kAllWebKitTypes) {
                if(!excluded.contains(t)) {
                    webkit_resource_types.emplace_back(t);
                }
            }
            if(webkit_resource_types.empty()) return;
        }

        // Map initiatorDomains / excludedInitiatorDomains (and MV3 legacy domains / excludedDomains).
        auto if_domains = extra_detail::get_string_array_prop(*cond, "initiatorDomains");
        if(if_domains.empty()) {
            if_domains = extra_detail::get_string_array_prop(*cond, "domains");
        }
        auto unless_domains = extra_detail::get_string_array_prop(*cond, "excludedInitiatorDomains");
        if(unless_domains.empty()) {
            unless_domains = extra_detail::get_string_array_prop(*cond, "excludedDomains");
        }
        const auto webkit_if_domains = extra_detail::normalize_webkit_domains(if_domains);
        const auto webkit_unless_domains = extra_detail::normalize_webkit_domains(unless_domains);

        // Map domainType -> load-type.
        std::optional<std::string> load_type;
        if(auto dt = extra_detail::get_string_prop(*cond, "domainType")) {
            if(*dt == "firstParty") load_type = "first-party";
            else if(*dt == "thirdParty") load_type = "third-party";
        }

        const bool case_sensitive = extra_detail::get_bool_prop(*cond, "isUrlFilterCaseSensitive").value_or(false);

        auto& dest = is_allow ? allow_rules : block_rules;
        for(const auto& uf : url_filters) {
            rfl::Generic::Object trigger;
            trigger["url-filter"] = uf;
            if(case_sensitive) {
                trigger["url-filter-is-case-sensitive"] = true;
            }
            if(!webkit_resource_types.empty()) {
                rfl::Generic::Array arr;
                for(const auto& t : webkit_resource_types) arr.emplace_back(t);
                trigger["resource-type"] = std::move(arr);
            }
            if(load_type) {
                rfl::Generic::Array arr;
                arr.emplace_back(*load_type);
                trigger["load-type"] = std::move(arr);
            }
            if(!webkit_if_domains.empty()) {
                rfl::Generic::Array arr;
                for(const auto& d : webkit_if_domains) arr.emplace_back(d);
                trigger["if-domain"] = std::move(arr);
            } else if(!webkit_unless_domains.empty()) {
                rfl::Generic::Array arr;
                for(const auto& d : webkit_unless_domains) arr.emplace_back(d);
                trigger["unless-domain"] = std::move(arr);
            }

            rfl::Generic::Object act;
            act["type"] = webkit_action_type;

            rfl::Generic::Object entry;
            entry["trigger"] = std::move(trigger);
            entry["action"] = std::move(act);
            dest.emplace_back(std::move(entry));
        }
    }

    void rebuild_and_apply_filter(
        const std::string& extension_id,
        const WebExtension* extension,
        std::function<void(std::optional<std::string>)> completion)
    {
        auto world = m_profile_world.lock();
        auto* runtime = world ? world->runtime() : nullptr;
        if(!runtime || !runtime->platform_bridge().apply_dnr_filter) {
            if(completion) completion(std::nullopt);
            return;
        }

        auto state_it = m_states.find(extension_id);
        if(state_it == m_states.end()) {
            if(runtime->platform_bridge().remove_dnr_filter) {
                runtime->platform_bridge().remove_dnr_filter(filter_id_for(extension_id));
            }
            if(completion) completion(std::nullopt);
            return;
        }
        auto& state = state_it->second;

        std::vector<rfl::Generic> block_rules;
        std::vector<rfl::Generic> allow_rules;
        constexpr size_t kMaxWebKitRules = 45000;

        for(const auto& rs_id : state.enabled_ruleset_ids) {
            auto rs_it = state.static_rulesets.find(rs_id);
            if(rs_it == state.static_rulesets.end()) continue;
            ensure_ruleset_loaded(rs_it->second, extension);
            for(const auto& rule : rs_it->second.rules) {
                if(block_rules.size() + allow_rules.size() >= kMaxWebKitRules) break;
                translate_dnr_rule(rule, block_rules, allow_rules);
            }
        }
        for(const auto& [id, rule] : state.dynamic_rules) {
            if(block_rules.size() + allow_rules.size() >= kMaxWebKitRules) break;
            translate_dnr_rule(rule, block_rules, allow_rules);
        }
        for(const auto& [id, rule] : state.session_rules) {
            if(block_rules.size() + allow_rules.size() >= kMaxWebKitRules) break;
            translate_dnr_rule(rule, block_rules, allow_rules);
        }

        if(block_rules.empty() && allow_rules.empty()) {
            if(runtime->platform_bridge().remove_dnr_filter) {
                runtime->platform_bridge().remove_dnr_filter(filter_id_for(extension_id));
            }
            if(completion) completion(std::nullopt);
            return;
        }

        rfl::Generic::Array combined;
        combined.reserve(block_rules.size() + allow_rules.size());
        for(auto& r : block_rules) combined.push_back(std::move(r));
        for(auto& r : allow_rules) combined.push_back(std::move(r));

        const std::string webkit_json = rfl::json::write(rfl::Generic(std::move(combined)));
        orion::log_debug(
            "WebExtensions DNR: compiled %zu WebKit content-blocker rules for {%s}",
            block_rules.size() + allow_rules.size(), extension_id.c_str());

        runtime->platform_bridge().apply_dnr_filter(
            filter_id_for(extension_id),
            webkit_json,
            std::move(completion));
    }

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<std::string, ExtensionDnrState> m_states;
};

// ============================================================================
// JS bindings for commands, cookies, declarativeNetRequest
// ============================================================================

inline std::string
extra_apis_script_source(
    const std::vector<std::string>& permissions,
    v2::SecurityProfile security_profile)
{
    if(security_profile == v2::SecurityProfile::ContentScript) {
        return {};
    }
    const auto has_perm = [&](const char* p) {
        return std::find(permissions.begin(), permissions.end(), p) != permissions.end();
    };
    const bool enable_cookies = has_perm("cookies");
    const bool enable_dnr = has_perm("declarativeNetRequest")
        || has_perm("declarativeNetRequestWithHostAccess")
        || has_perm("declarativeNetRequestFeedback");

    std::ostringstream ss;
    ss << R"extrajs(
(function(){
    if(!window.__bridge_v2__) return;
    const bridge = window.__bridge_v2__;
    window.chrome = window.chrome || {};
    window.browser = window.browser || {};

    function callNative(clazz, fn, args, callback) {
        const p = bridge.postMessage(clazz, fn, args || {});
        if(typeof callback === "function") {
            p.then(
                value => callback(value),
                error => bridge.callbackWithError(callback, error)
            );
            return undefined;
        }
        return p;
    }

    function makeEvent(clazz, eventName) {
        return {
            addListener(listener) {
                if(typeof listener !== "function") throw new TypeError(clazz + "." + eventName + ".addListener requires a function");
                bridge.addListener(clazz, eventName, listener, [], {});
            },
            removeListener(listener) {
                bridge.removeListener(clazz, eventName, listener);
            },
            hasListener(listener) {
                return bridge.hasListener(clazz, eventName, listener);
            },
            hasListeners() {
                return bridge.hasListeners(clazz, eventName);
            }
        };
    }

    // chrome.commands
    if(!window.chrome.commands) {
        const commandsApi = {
            getAll(callback) {
                return callNative("Commands", "getAll", {}, callback);
            },
            onCommand: makeEvent("Commands", "onCommand")
        };
        window.chrome.commands = window.browser.commands = commandsApi;
    }
)extrajs";

    if(enable_cookies) {
        ss << R"extrajs(
    // chrome.cookies
    if(!window.chrome.cookies) {
        const cookiesApi = {
            get(details, callback) {
                return callNative("Cookies", "get", {details: details || {}}, callback);
            },
            getAll(details, callback) {
                if(typeof details === "function") {
                    callback = details;
                    details = {};
                }
                return callNative("Cookies", "getAll", {details: details || {}}, callback);
            },
            set(details, callback) {
                return callNative("Cookies", "set", {details: details || {}}, callback);
            },
            remove(details, callback) {
                return callNative("Cookies", "remove", {details: details || {}}, callback);
            },
            getAllCookieStores(callback) {
                return callNative("Cookies", "getAllCookieStores", {}, callback);
            },
            onChanged: makeEvent("Cookies", "onChanged")
        };
        window.chrome.cookies = window.browser.cookies = cookiesApi;
    }
)extrajs";
    }

    if(enable_dnr) {
        ss << R"extrajs(
    // chrome.declarativeNetRequest
    if(!window.chrome.declarativeNetRequest) {
        const dnrApi = {
            GUARANTEED_MINIMUM_STATIC_RULES: 30000,
            MAX_NUMBER_OF_DYNAMIC_RULES: 30000,
            MAX_NUMBER_OF_DYNAMIC_AND_SESSION_RULES: 5000,
            MAX_NUMBER_OF_ENABLED_STATIC_RULESETS: 50,
            MAX_NUMBER_OF_REGEX_RULES: 1000,
            MAX_NUMBER_OF_SESSION_RULES: 5000,
            MAX_NUMBER_OF_STATIC_RULESETS: 100,
            DYNAMIC_RULESET_ID: "_dynamic",
            SESSION_RULESET_ID: "_session",
            RuleActionType: {
                BLOCK: "block",
                REDIRECT: "redirect",
                ALLOW: "allow",
                UPGRADE_SCHEME: "upgradeScheme",
                MODIFY_HEADERS: "modifyHeaders",
                ALLOW_ALL_REQUESTS: "allowAllRequests"
            },
            ResourceType: {
                MAIN_FRAME: "main_frame",
                SUB_FRAME: "sub_frame",
                STYLESHEET: "stylesheet",
                SCRIPT: "script",
                IMAGE: "image",
                FONT: "font",
                OBJECT: "object",
                XMLHTTPREQUEST: "xmlhttprequest",
                PING: "ping",
                CSP_REPORT: "csp_report",
                MEDIA: "media",
                WEBSOCKET: "websocket",
                WEBTRANSPORT: "webtransport",
                WEBBUNDLE: "webbundle",
                OTHER: "other"
            },
            DomainType: {
                FIRST_PARTY: "firstParty",
                THIRD_PARTY: "thirdParty"
            },
            getEnabledRulesets(callback) {
                return callNative("DeclarativeNetRequest", "getEnabledRulesets", {}, callback);
            },
            updateEnabledRulesets(options, callback) {
                return callNative("DeclarativeNetRequest", "updateEnabledRulesets", {options: options || {}}, callback);
            },
            getDynamicRules(filter, callback) {
                if(typeof filter === "function") {
                    callback = filter;
                    filter = undefined;
                }
                return callNative("DeclarativeNetRequest", "getDynamicRules", filter ? {filter} : {}, callback);
            },
            updateDynamicRules(options, callback) {
                return callNative("DeclarativeNetRequest", "updateDynamicRules", {options: options || {}}, callback);
            },
            getSessionRules(filter, callback) {
                if(typeof filter === "function") {
                    callback = filter;
                    filter = undefined;
                }
                return callNative("DeclarativeNetRequest", "getSessionRules", filter ? {filter} : {}, callback);
            },
            updateSessionRules(options, callback) {
                return callNative("DeclarativeNetRequest", "updateSessionRules", {options: options || {}}, callback);
            },
            getAvailableStaticRuleCount(callback) {
                return callNative("DeclarativeNetRequest", "getAvailableStaticRuleCount", {}, callback);
            },
            isRegexSupported(regexOptions, callback) {
                return callNative("DeclarativeNetRequest", "isRegexSupported", {regexOptions: regexOptions || {}}, callback);
            },
            onRuleMatchedDebug: makeEvent("DeclarativeNetRequest", "onRuleMatchedDebug")
        };
        window.chrome.declarativeNetRequest = window.browser.declarativeNetRequest = dnrApi;
    }
)extrajs";
    }

    ss << "})();\n";
    return ss.str();
}

} // namespace WebExtensions
