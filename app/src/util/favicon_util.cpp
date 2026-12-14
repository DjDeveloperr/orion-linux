#include "favicon_util.h"
#include "custom_uri_util.h"
#include "coro_util.h"
#include "design_util.h"
#include "ref_util.h"

#include "window/main_window/main_window.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <libsoup/soup.h>

#include <common/src/defer.h>
#include <core/core_api.h>

namespace orion::gtk {

namespace {

std::unordered_map<std::string, GObjectPtr>&
favicon_memory_cache()
{
    static std::unordered_map<std::string, GObjectPtr> cache;
    return cache;
}

std::unordered_map<std::string, std::vector<std::function<void(GIcon*)>>>&
inflight_favicon_callbacks()
{
    static std::unordered_map<std::string, std::vector<std::function<void(GIcon*)>>> inflight;
    return inflight;
}

SoupSession*
shared_favicon_soup_session()
{
    static SoupSession* session = nullptr;
    if (!session) {
        session = soup_session_new();
        soup_session_set_timeout(session, 6);
        soup_session_set_user_agent(session, "Mozilla/5.0 (X11; Linux) Orion/0.6");
    }
    return session;
}

GdkTexture*
decode_favicon_bytes(const uint8_t* data, size_t size)
{
    if (!data || size == 0) return nullptr;

    GBytes* bytes = g_bytes_new(data, size);
    defer([bytes]{ g_bytes_unref(bytes); });

    // Fast path: PNG, JPEG, WebP, TIFF
    if (GdkTexture* tex = gdk_texture_new_from_bytes(bytes, nullptr)) {
        return tex;
    }

    // Fallback for .ico, .svg, .gif via GdkPixbuf -> GdkMemoryTexture (no deprecated GDK APIs)
    GInputStream* stream = g_memory_input_stream_new_from_bytes(bytes);
    defer([stream]{ g_object_unref(stream); });

    GdkPixbuf* pixbuf = gdk_pixbuf_new_from_stream_at_scale(stream, 64, 64, TRUE, nullptr, nullptr);
    if (!pixbuf) return nullptr;
    defer([pixbuf]{ g_object_unref(pixbuf); });

    int width = gdk_pixbuf_get_width(pixbuf);
    int height = gdk_pixbuf_get_height(pixbuf);
    int rowstride = gdk_pixbuf_get_rowstride(pixbuf);
    bool has_alpha = gdk_pixbuf_get_has_alpha(pixbuf);
    gsize byte_len = gdk_pixbuf_get_byte_length(pixbuf);
    const guint8* pixels = gdk_pixbuf_read_pixels(pixbuf);
    if (width <= 0 || height <= 0 || !pixels || byte_len == 0) return nullptr;

    GBytes* pixel_bytes = g_bytes_new(pixels, byte_len);
    defer([pixel_bytes]{ g_bytes_unref(pixel_bytes); });

    GdkMemoryFormat fmt = has_alpha ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8;
    return gdk_memory_texture_new(width, height, fmt, pixel_bytes, static_cast<gsize>(rowstride));
}

std::string
ascii_lower(std::string s)
{
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string
extract_attr(const std::string& tag, const std::string& lower_tag, const char* attr_name)
{
    size_t pos = 0;
    size_t name_len = std::strlen(attr_name);
    while ((pos = lower_tag.find(attr_name, pos)) != std::string::npos) {
        bool left_ok = (pos == 0) || std::isspace(static_cast<unsigned char>(lower_tag[pos - 1])) ||
            lower_tag[pos - 1] == '"' || lower_tag[pos - 1] == '\'';
        size_t i = pos + name_len;
        while (i < lower_tag.size() && std::isspace(static_cast<unsigned char>(lower_tag[i]))) i++;
        if (left_ok && i < lower_tag.size() && lower_tag[i] == '=') {
            i++;
            while (i < lower_tag.size() && std::isspace(static_cast<unsigned char>(lower_tag[i]))) i++;
            if (i >= tag.size()) return "";
            char quote = tag[i];
            if (quote == '"' || quote == '\'') {
                size_t end = tag.find(quote, i + 1);
                if (end != std::string::npos) {
                    return tag.substr(i + 1, end - (i + 1));
                }
                return "";
            }
            size_t end = i;
            while (end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[end])) && tag[end] != '>') {
                end++;
            }
            return tag.substr(i, end - i);
        }
        pos += name_len;
    }
    return "";
}

std::string
resolve_relative_url(GUri* base_uri, const std::string& fallback_base, const std::string& href)
{
    if (href.empty()) return "";
    if (g_ascii_strncasecmp(href.c_str(), "http://", 7) == 0 ||
        g_ascii_strncasecmp(href.c_str(), "https://", 8) == 0 ||
        g_ascii_strncasecmp(href.c_str(), "data:", 5) == 0) {
        return href;
    }
    GUri* owned_base = nullptr;
    if (!base_uri) {
        owned_base = g_uri_parse(fallback_base.c_str(), G_URI_FLAGS_NONE, nullptr);
        base_uri = owned_base;
    }
    defer([owned_base]{ if (owned_base) g_uri_unref(owned_base); });
    if (!base_uri) return "";

    GUri* resolved = g_uri_parse_relative(base_uri, href.c_str(), G_URI_FLAGS_NONE, nullptr);
    if (!resolved) return "";
    defer([resolved]{ g_uri_unref(resolved); });

    char* str = g_uri_to_string(resolved);
    std::string out = str ? str : "";
    g_free(str);
    return out;
}

// Extracts icon URLs from HTML <head>, ordered best-first
std::vector<std::string>
extract_html_icon_urls(const char* html_data, size_t html_len, GUri* base_uri, const std::string& fallback_base)
{
    size_t scan_len = std::min<size_t>(html_len, 131072);
    std::string html(html_data, scan_len);
    std::string lower = ascii_lower(html);

    size_t head_end = lower.find("</head>");
    if (head_end != std::string::npos) {
        scan_len = head_end;
    }

    struct ScoredUrl {
        int priority;
        std::string url;
    };
    std::vector<ScoredUrl> found;

    size_t pos = 0;
    while (pos < scan_len && (pos = lower.find("<link", pos)) != std::string::npos) {
        if (pos + 5 < lower.size() && !std::isspace(static_cast<unsigned char>(lower[pos + 5])) && lower[pos + 5] != '/') {
            pos += 5;
            continue;
        }
        size_t close = lower.find('>', pos + 5);
        if (close == std::string::npos || close > scan_len + 1024) break;

        std::string tag = html.substr(pos, close - pos + 1);
        std::string lower_tag = lower.substr(pos, close - pos + 1);
        pos = close + 1;

        std::string rel = ascii_lower(extract_attr(tag, lower_tag, "rel"));
        if (rel.find("icon") == std::string::npos) continue;
        // Skip Safari monochrome mask-icon unless nothing else exists
        int priority = 2;
        if (rel.find("mask-icon") != std::string::npos) {
            priority = 0;
        } else if (rel == "icon" || rel == "shortcut icon") {
            priority = 3;
        } else if (rel.find("apple-touch-icon") != std::string::npos) {
            priority = 2;
        }

        std::string href = extract_attr(tag, lower_tag, "href");
        std::string resolved = resolve_relative_url(base_uri, fallback_base, href);
        if (!resolved.empty()) {
            found.push_back({priority, std::move(resolved)});
        }
    }

    std::stable_sort(found.begin(), found.end(),
        [](const ScoredUrl& a, const ScoredUrl& b) { return a.priority > b.priority; });

    std::vector<std::string> urls;
    for (auto& item : found) {
        if (std::find(urls.begin(), urls.end(), item.url) == urls.end()) {
            urls.push_back(std::move(item.url));
        }
    }
    return urls;
}

GdkTexture*
decode_data_uri_favicon(const std::string& data_uri)
{
    size_t comma = data_uri.find(',');
    if (comma == std::string::npos) return nullptr;
    std::string header = ascii_lower(data_uri.substr(0, comma));
    std::string payload = data_uri.substr(comma + 1);
    if (header.find(";base64") != std::string::npos) {
        gsize out_len = 0;
        guchar* decoded = g_base64_decode(payload.c_str(), &out_len);
        if (!decoded) return nullptr;
        defer([decoded]{ g_free(decoded); });
        return decode_favicon_bytes(decoded, out_len);
    }
    char* unescaped = g_uri_unescape_string(payload.c_str(), nullptr);
    if (!unescaped) return nullptr;
    defer([unescaped]{ g_free(unescaped); });
    return decode_favicon_bytes(reinterpret_cast<const uint8_t*>(unescaped), std::strlen(unescaped));
}

void
finish_inflight(const std::string& cache_key, GdkTexture* texture)
{
    if (texture) {
        favicon_memory_cache()[cache_key] = GObjectPtr(G_OBJECT(g_object_ref(texture)));
    }
    auto it = inflight_favicon_callbacks().find(cache_key);
    if (it == inflight_favicon_callbacks().end()) return;
    auto callbacks = std::move(it->second);
    inflight_favicon_callbacks().erase(it);
    for (auto& cb : callbacks) {
        if (cb) cb(texture ? G_ICON(texture) : nullptr);
    }
}

void
persist_favicon_bytes(const std::string& page_url, const std::string& site_root,
    const std::string& icon_url, const uint8_t* data, size_t len)
{
    if (!global_core_api || !data || len == 0) return;
    std::vector<uint8_t> vec(data, data + len);
    orion::SetFaviconQuery q1;
    q1.page_url = page_url;
    q1.icon_url = icon_url;
    q1.data = vec;
    global_core_api->set_favicon(std::move(q1), [](orion::Error){});

    if (!site_root.empty() && site_root != page_url) {
        orion::SetFaviconQuery q2;
        q2.page_url = site_root;
        q2.icon_url = icon_url;
        q2.data = std::move(vec);
        global_core_api->set_favicon(std::move(q2), [](orion::Error){});
    }
}

struct CandidateFetchState {
    std::string cache_key;
    std::string page_url;
    std::string site_root;
    std::vector<std::string> icon_urls;
    size_t index = 0;
};

void fetch_next_icon_candidate(std::shared_ptr<CandidateFetchState> st);

void
on_icon_candidate_downloaded(GObject* source, GAsyncResult* res, gpointer user_data)
{
    std::unique_ptr<std::shared_ptr<CandidateFetchState>> holder(
        static_cast<std::shared_ptr<CandidateFetchState>*>(user_data));
    std::shared_ptr<CandidateFetchState> st = std::move(*holder);

    SoupSession* session = SOUP_SESSION(source);
    SoupMessage* msg = soup_session_get_async_result_message(session, res);
    GError* err = nullptr;
    GBytes* bytes = soup_session_send_and_read_finish(session, res, &err);
    if (err) {
        g_error_free(err);
    }
    defer([bytes]{ if (bytes) g_bytes_unref(bytes); });

    guint status = msg ? soup_message_get_status(msg) : 0;
    const std::string& current_icon_url = st->icon_urls[st->index];

    if (bytes && status >= 200 && status < 400) {
        gsize len = 0;
        const auto* raw = static_cast<const uint8_t*>(g_bytes_get_data(bytes, &len));
        if (GdkTexture* tex = decode_favicon_bytes(raw, len)) {
            defer([tex]{ g_object_unref(tex); });
            persist_favicon_bytes(st->page_url, st->site_root, current_icon_url, raw, len);
            finish_inflight(st->cache_key, tex);
            return;
        }
    }

    st->index++;
    fetch_next_icon_candidate(std::move(st));
}

void
fetch_next_icon_candidate(std::shared_ptr<CandidateFetchState> st)
{
    while (st->index < st->icon_urls.size()) {
        const std::string& icon_url = st->icon_urls[st->index];
        if (g_ascii_strncasecmp(icon_url.c_str(), "data:", 5) == 0) {
            if (GdkTexture* tex = decode_data_uri_favicon(icon_url)) {
                defer([tex]{ g_object_unref(tex); });
                finish_inflight(st->cache_key, tex);
                return;
            }
            st->index++;
            continue;
        }

        SoupMessage* msg = soup_message_new("GET", icon_url.c_str());
        if (!msg) {
            st->index++;
            continue;
        }
        defer([msg]{ g_object_unref(msg); });

        auto* holder = new std::shared_ptr<CandidateFetchState>(st);
        soup_session_send_and_read_async(
            shared_favicon_soup_session(), msg, G_PRIORITY_DEFAULT_IDLE, nullptr,
            on_icon_candidate_downloaded, holder);
        return;
    }

    finish_inflight(st->cache_key, nullptr);
}

void
fetch_favicon_over_http(const std::string& cache_key, const std::string& page_url, const std::string& site_root)
{
    auto st = std::make_shared<CandidateFetchState>();
    st->cache_key = cache_key;
    st->page_url = page_url;
    st->site_root = site_root;

    // Only ever request the site's home page, never the page itself: history and bookmark rows can
    // hold one-time links (sign-in, password reset, unsubscribe) that a background GET would use up,
    // and full addresses would tell sites which pages are open here.
    if (site_root.empty()) {
        finish_inflight(cache_key, nullptr);
        return;
    }
    const std::string& html_target = site_root;
    SoupMessage* msg = soup_message_new("GET", html_target.c_str());
    if (!msg) {
        if (!site_root.empty()) {
            st->icon_urls.push_back(site_root + "favicon.ico");
            st->icon_urls.push_back(site_root + "apple-touch-icon.png");
            fetch_next_icon_candidate(std::move(st));
        } else {
            finish_inflight(cache_key, nullptr);
        }
        return;
    }
    defer([msg]{ g_object_unref(msg); });

    auto* holder = new std::shared_ptr<CandidateFetchState>(st);
    soup_session_send_and_read_async(
        shared_favicon_soup_session(), msg, G_PRIORITY_DEFAULT_IDLE, nullptr,
        [](GObject* source, GAsyncResult* res, gpointer user_data) {
            std::unique_ptr<std::shared_ptr<CandidateFetchState>> holder(
                static_cast<std::shared_ptr<CandidateFetchState>*>(user_data));
            std::shared_ptr<CandidateFetchState> st = std::move(*holder);

            SoupSession* session = SOUP_SESSION(source);
            SoupMessage* msg = soup_session_get_async_result_message(session, res);
            GError* err = nullptr;
            GBytes* bytes = soup_session_send_and_read_finish(session, res, &err);
            if (err) {
                g_error_free(err);
            }
            defer([bytes]{ if (bytes) g_bytes_unref(bytes); });

            guint status = msg ? soup_message_get_status(msg) : 0;
            if (bytes && status >= 200 && status < 400) {
                gsize len = 0;
                const char* data = static_cast<const char*>(g_bytes_get_data(bytes, &len));
                GUri* final_uri = msg ? soup_message_get_uri(msg) : nullptr;
                for (std::string& u : extract_html_icon_urls(data, len, final_uri, st->page_url)) {
                    st->icon_urls.push_back(std::move(u));
                }
            }

            if (!st->site_root.empty()) {
                std::string ico = st->site_root + "favicon.ico";
                if (std::find(st->icon_urls.begin(), st->icon_urls.end(), ico) == st->icon_urls.end()) {
                    st->icon_urls.push_back(std::move(ico));
                }
                std::string touch = st->site_root + "apple-touch-icon.png";
                if (std::find(st->icon_urls.begin(), st->icon_urls.end(), touch) == st->icon_urls.end()) {
                    st->icon_urls.push_back(std::move(touch));
                }
            }

            fetch_next_icon_candidate(std::move(st));
        }, holder);
}

void
check_core_db_then_http(const std::string& cache_key, const std::string& page_url, const std::string& site_root)
{
    if (!global_core_api) {
        if (orion::design::is_web_url(page_url)) {
            fetch_favicon_over_http(cache_key, page_url, site_root);
        } else {
            finish_inflight(cache_key, nullptr);
        }
        return;
    }

    global_core_api->get_favicon(page_url,
        [cache_key, page_url, site_root](orion::GetFaviconReply reply) {
            if (!reply.err && reply.found && !reply.data.empty()) {
                if (GdkTexture* tex = decode_favicon_bytes(reply.data.data(), reply.data.size())) {
                    defer([tex]{ g_object_unref(tex); });
                    finish_inflight(cache_key, tex);
                    return;
                }
            }

            if (!site_root.empty() && site_root != page_url) {
                global_core_api->get_favicon(site_root,
                    [cache_key, page_url, site_root](orion::GetFaviconReply root_reply) {
                        if (!root_reply.err && root_reply.found && !root_reply.data.empty()) {
                            if (GdkTexture* tex = decode_favicon_bytes(root_reply.data.data(), root_reply.data.size())) {
                                defer([tex]{ g_object_unref(tex); });
                                finish_inflight(cache_key, tex);
                                return;
                            }
                        }
                        if (orion::design::is_web_url(page_url)) {
                            fetch_favicon_over_http(cache_key, page_url, site_root);
                        } else {
                            finish_inflight(cache_key, nullptr);
                        }
                    });
                return;
            }

            if (orion::design::is_web_url(page_url)) {
                fetch_favicon_over_http(cache_key, page_url, site_root);
            } else {
                finish_inflight(cache_key, nullptr);
            }
        });
}

} // namespace

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

static void
icon_callback(GObject* source, GAsyncResult* result, gpointer user_data)
{
    WebKitFaviconDatabase* db = WEBKIT_FAVICON_DATABASE(source);
    GtkImage* image = GTK_IMAGE(user_data);

    GError* err = NULL;
    GdkTexture* icon = webkit_favicon_database_get_favicon_finish(db, result, &err);
    if(!err)
    {
        gtk_image_set_from_gicon(image, G_ICON(icon));
        g_object_unref(icon);
    }
    else
    {
        log_verbose("favicon_util: %s", err->message);
        g_error_free(err);
        gtk_image_set_from_icon_name(image, "globe-alt2-symbolic");
    }

    g_object_unref(image);
}

#endif

void
load_gtk_image_favicon_from_uri(OrionWindow* win, GtkImage* image, const gchar* uri)
{
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (g_strcmp0(uri, "orion://newtab/") == 0)
    {
        gtk_image_set_from_icon_name(image, "compass-symbolic");
    }
    else if(strlen(uri))
    {
        WebExtensionWebViewFactory& factory = orion_window_get_webview_factory(win);
        WebKitNetworkSession* session = reinterpret_cast<WebKitNetworkSession*>(factory.network_session());
        WebKitFaviconDatabase* db = webkit_website_data_manager_get_favicon_database(webkit_network_session_get_website_data_manager(session));
        g_object_ref(image);
        
        webkit_favicon_database_get_favicon(db, uri, NULL, icon_callback, image);
    }
    else
    {
        gtk_image_set_from_icon_name(image, "globe-alt2-symbolic");
    }

#else

    gtk_image_set_from_icon_name(image, "orion-logo");

#endif
}

async_task<GIcon*>
get_icon_for_uri(OrionWindow* win, const orion::Uri& uri)
{
    if(uri.known_scheme() == orion::Uri::Scheme::orion)
    {
        co_return custom_uri_get_corresponding_icon(uri.uri());
    }
    else
    {
        WebExtensionWebViewFactory& factory = orion_window_get_webview_factory(win);
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
        WebKitNetworkSession* session = reinterpret_cast<WebKitNetworkSession*>(factory.network_session());
        WebKitFaviconDatabase* db = webkit_website_data_manager_get_favicon_database(webkit_network_session_get_website_data_manager(session));

        GlibResult res = co_await orion::gtk::await<webkit_favicon_database_get_favicon, webkit_favicon_database_get_favicon_finish>(
            db,
            uri.uri().c_str(),
            nullptr
        );

        if(!orion::gtk::log_result_error(res))
        {
            co_return G_ICON(res.value());
        }
        else
        {
            co_return NULL;
        }
#else
        co_return NULL; // Fallback if WebKit is not enabled
#endif // defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    }
}

void
load_favicon_for_url(OrionWindow* win, const std::string& url, std::function<void(GIcon*)> cb)
{
    if (url.empty()) {
        if (cb) cb(nullptr);
        return;
    }

    orion::Uri parsed = orion::Uri::parse_strict(url.c_str());
    if (parsed.known_scheme() == orion::Uri::Scheme::orion) {
        GIcon* icon = custom_uri_get_corresponding_icon(parsed.uri());
        if (cb) cb(icon);
        if (icon) g_object_unref(icon);
        return;
    }

    std::string host = orion::design::host_of(url);
    std::string site_root = orion::design::site_root_of(url);
    std::string cache_key = !host.empty() ? host : url;

    auto mem_it = favicon_memory_cache().find(cache_key);
    if (mem_it != favicon_memory_cache().end() && mem_it->second) {
        if (cb) cb(G_ICON(mem_it->second.get()));
        return;
    }

    auto& inflight = inflight_favicon_callbacks();
    auto inf_it = inflight.find(cache_key);
    if (inf_it != inflight.end()) {
        inf_it->second.push_back(std::move(cb));
        return;
    }
    inflight[cache_key].push_back(std::move(cb));

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
    if (win) {
        WebExtensionWebViewFactory& factory = orion_window_get_webview_factory(win);
        WebKitNetworkSession* session = reinterpret_cast<WebKitNetworkSession*>(factory.network_session());
        WebKitFaviconDatabase* db = session
            ? webkit_website_data_manager_get_favicon_database(
                webkit_network_session_get_website_data_manager(session))
            : nullptr;
        if (db) {
            struct WkCheckCtx {
                std::string cache_key;
                std::string page_url;
                std::string site_root;
            };
            auto* ctx = new WkCheckCtx{cache_key, url, site_root};
            webkit_favicon_database_get_favicon(db, url.c_str(), nullptr,
                [](GObject* source, GAsyncResult* res, gpointer user_data) {
                    std::unique_ptr<WkCheckCtx> ctx(static_cast<WkCheckCtx*>(user_data));
                    WebKitFaviconDatabase* db = WEBKIT_FAVICON_DATABASE(source);
                    GError* err = nullptr;
                    GdkTexture* tex = webkit_favicon_database_get_favicon_finish(db, res, &err);
                    if (err) g_error_free(err);
                    if (tex) {
                        defer([tex]{ g_object_unref(tex); });
                        finish_inflight(ctx->cache_key, tex);
                        return;
                    }

                    if (!ctx->site_root.empty() && ctx->site_root != ctx->page_url) {
                        auto* ctx2 = new WkCheckCtx(std::move(*ctx));
                        webkit_favicon_database_get_favicon(db, ctx2->site_root.c_str(), nullptr,
                            [](GObject* source2, GAsyncResult* res2, gpointer user_data2) {
                                std::unique_ptr<WkCheckCtx> ctx2(static_cast<WkCheckCtx*>(user_data2));
                                GError* err2 = nullptr;
                                GdkTexture* tex2 = webkit_favicon_database_get_favicon_finish(
                                    WEBKIT_FAVICON_DATABASE(source2), res2, &err2);
                                if (err2) g_error_free(err2);
                                if (tex2) {
                                    defer([tex2]{ g_object_unref(tex2); });
                                    finish_inflight(ctx2->cache_key, tex2);
                                    return;
                                }
                                check_core_db_then_http(ctx2->cache_key, ctx2->page_url, ctx2->site_root);
                            }, ctx2);
                        return;
                    }

                    check_core_db_then_http(ctx->cache_key, ctx->page_url, ctx->site_root);
                }, ctx);
            return;
        }
    }
#endif

    check_core_db_then_http(cache_key, url, site_root);
}

} // namespace orion::gtk
