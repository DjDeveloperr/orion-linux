#include "design_util.h"

#include <array>
#include <cstring>

#include <glib.h>

#include <common/src/defer.h>

namespace orion::design {

namespace {

bool
starts_with_ci(const std::string& s, const char* prefix)
{
    return g_ascii_strncasecmp(s.c_str(), prefix, strlen(prefix)) == 0;
}

// Same hash as SiteBadges.StableHash on Windows, so ASCII hosts get the same
// badge colour on both platforms.
int
stable_hash(const std::string& s)
{
    uint32_t h = 17;
    for (unsigned char c : s) {
        h = (h * 31u) + c;
    }
    return static_cast<int>(h & 0x7FFFFFFFu);
}

struct ParsedUri {
    std::string scheme;
    std::string host;
    int port = -1;
};

bool
parse_uri(const std::string& url, ParsedUri* out)
{
    if (url.empty()) return false;
    GUri* uri = g_uri_parse(url.c_str(), G_URI_FLAGS_NONE, nullptr);
    if (!uri) return false;
    defer([uri]{ g_uri_unref(uri); });

    const char* scheme = g_uri_get_scheme(uri);
    const char* host = g_uri_get_host(uri);
    if (!host || !*host) return false;

    out->scheme = scheme ? scheme : "";
    gchar* host_lower = g_ascii_strdown(host, -1);
    out->host = host_lower;
    g_free(host_lower);
    out->port = g_uri_get_port(uri);
    return true;
}

bool
is_default_port(const std::string& scheme, int port)
{
    return port < 0 || (scheme == "http" && port == 80) || (scheme == "https" && port == 443);
}

} // namespace

int
space_color_index(int64_t window_id)
{
    int64_t index = window_id % space_color_count;
    if (index < 0) index += space_color_count;
    return static_cast<int>(index);
}

std::string
space_css_class(int64_t window_id)
{
    return "orion-space-" + std::to_string(space_color_index(window_id));
}

bool
is_new_tab_url(const std::string& url)
{
    return url.empty() || starts_with_ci(url, "orion://newtab") || url == "about:blank";
}

bool
is_web_url(const std::string& url)
{
    return starts_with_ci(url, "https://") || starts_with_ci(url, "http://");
}

std::string
host_of(const std::string& url)
{
    ParsedUri parsed;
    if (!parse_uri(url, &parsed)) return "";
    if (parsed.host.rfind("www.", 0) == 0) return parsed.host.substr(4);
    return parsed.host;
}

std::string
site_root_of(const std::string& url)
{
    ParsedUri parsed;
    if (!is_web_url(url) || !parse_uri(url, &parsed)) return "";
    // Keep a non-default port: example.com:8443 and example.com are different sites. GUri adds the
    // brackets of IPv6 hosts and leaves out user info, path, query and fragment.
    int port = is_default_port(parsed.scheme, parsed.port) ? -1 : parsed.port;
    gchar* root = g_uri_join(G_URI_FLAGS_NONE, parsed.scheme.c_str(), nullptr, parsed.host.c_str(), port, "/",
        nullptr, nullptr);
    std::string result = root ? root : "";
    g_free(root);
    return result;
}

std::string
short_site_name(const std::string& host)
{
    gchar** parts = g_strsplit(host.c_str(), ".", -1);
    defer([parts]{ g_strfreev(parts); });

    guint n = g_strv_length(parts);
    std::string label = n >= 2 ? parts[n - 2] : host;
    if (label.empty()) return host;
    label[0] = g_ascii_toupper(label[0]);
    return label;
}

std::string
badge_initial(const std::string& title, const std::string& url)
{
    if (is_new_tab_url(url)) return "+";
    if (starts_with_ci(url, "orion://settings")) return "S";
    if (starts_with_ci(url, "orion://downloads")) return "D";

    std::string host = host_of(url);
    std::string source = title;
    if (source.empty() || g_ascii_strcasecmp(source.c_str(), url.c_str()) == 0) {
        source = short_site_name(host);
    }
    if (source.empty()) source = host;

    if (g_utf8_validate(source.c_str(), -1, nullptr)) {
        for (const char* p = source.c_str(); *p; p = g_utf8_next_char(p)) {
            gunichar c = g_utf8_get_char(p);
            if (g_unichar_isalnum(c)) {
                char buf[8] = {};
                g_unichar_to_utf8(g_unichar_toupper(c), buf);
                return buf;
            }
        }
    }
    return "•";
}

std::string
badge_css_class(const std::string& url, const std::string& title)
{
    if (is_new_tab_url(url)) return "orion-badge-newtab";
    if (starts_with_ci(url, "orion://")) return "orion-badge-internal";
    std::string key = host_of(url);
    if (key.empty()) key = title.empty() ? url : title;
    return "orion-badge-" + std::to_string(stable_hash(key) % badge_color_count);
}

namespace {

std::string
lower_utf8(const std::string& s)
{
    gchar* folded = g_utf8_strdown(s.c_str(), static_cast<gssize>(s.size()));
    std::string result = folded ? folded : s;
    g_free(folded);
    return result;
}

std::string
trim_spaces(const std::string& s)
{
    size_t begin = s.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(begin, end - begin + 1);
}

std::string
strip_scheme_and_www(const std::string& url)
{
    std::string rest = url;
    for (const char* scheme : {"https://", "http://"}) {
        if (starts_with_ci(rest, scheme)) {
            rest = rest.substr(strlen(scheme));
            break;
        }
    }
    if (starts_with_ci(rest, "www.")) rest = rest.substr(4);
    return rest;
}

std::string
trim_trailing_slashes(std::string s)
{
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

} // namespace

std::string
page_key(const std::string& url)
{
    std::string key = trim_spaces(url);
    size_t hash = key.find('#');
    if (hash != std::string::npos) key.resize(hash);
    key = strip_scheme_and_www(key);
    // Host names ignore case, paths and queries don't: only the host part is lowered
    size_t host_end = key.find_first_of("/?");
    if (host_end == std::string::npos) host_end = key.size();
    return trim_trailing_slashes(lower_utf8(key.substr(0, host_end)) + key.substr(host_end));
}

std::string
display_url(const std::string& url)
{
    return trim_trailing_slashes(strip_scheme_and_www(trim_spaces(url)));
}

bool
favorite_covers(const std::string& favorite_url, const std::string& url)
{
    std::string favorite = page_key(favorite_url);
    std::string page = page_key(url);
    if (favorite.empty() || page.empty()) return false;
    if (page == favorite) return true;
    if (page.compare(0, favorite.size(), favorite) != 0) return false;
    char next = page[favorite.size()];
    return next == '/' || next == '?';
}

} // namespace orion::design
