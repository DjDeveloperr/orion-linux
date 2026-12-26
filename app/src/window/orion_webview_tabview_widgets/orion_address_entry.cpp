#include <gtk/gtk.h>
#include <libsoup/soup.h>
#include "app.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <ctime>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <common/src/log.h>

#include "orion_address_entry.h"

#include "cirruskit/cirrus_controls.h"
#include "util/dialog_util.h"
#include "util/search_engines.h"
#include "util/url_or_search_detector.h"

#include "window/main_window/main_window.h"
#include "window/main_window/orion_window_iface.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"

#include "window/search_completion_popover.h"
#include "window/search_popover.h"
#include "window/set_default_search_engine_dialog.h"

namespace {

constexpr const char* kOmniboxPlaceholder = "Search or enter URL";
constexpr const char* kGoogleSuggestPrefix = "https://suggestqueries.google.com/complete/search?client=firefox&q=";
constexpr size_t kMaxCacheHistoryIds = 8000;
constexpr size_t kCacheBatchSize = 500;
constexpr int64_t kCacheRefreshIntervalUs = 60LL * 1000LL * 1000LL;
constexpr guint kDbSupplementDebounceMs = 45;
constexpr guint kLiveSuggestDebounceMs = 150;
constexpr guint kLiveSuggestTimeoutMs = 1500;
constexpr size_t kMaxTotalRows = 9;
constexpr size_t kMaxLocalWithRemote = 5;
constexpr size_t kMaxLocalOnly = 7;
constexpr size_t kMaxRemoteSuggestions = 4;

enum class OmniboxItemKind {
    ActionNavigate,
    ActionSearch,
    Bookmark,
    History,
    SearchSuggestion,
};

struct OmniboxSuggestion {
    OmniboxItemKind kind = OmniboxItemKind::History;
    std::string title;
    std::string subtitle;
    std::string url;
    std::string query;
    std::string fill_text;
    std::string badge;
    int score = 0;
    int visit_count = 0;
    int64_t visited_at = 0;
};

struct CachedUrlEntry {
    std::string url;
    std::string title;
    std::string clean_display; // scheme + www stripped, original case
    std::string clean_lower;
    std::string host_lower;
    std::string title_lower;
    bool is_bookmark = false;
    int visit_count = 1;
    int64_t visited_at = 0;
};

struct CachedHostEntry {
    std::string host_lower;
    std::string best_url;
    std::string title;
    bool has_root_title = false;
    bool is_bookmark = false;
    int visit_count = 0;
    int64_t visited_at = 0;
};

struct ProfileOmniboxCache {
    orion::ProfileId profile_id = orion::ProfileId(0);
    bool loaded = false;
    bool loading = false;
    int64_t last_refresh_us = 0;
    std::string default_search_engine_name = "Web Search";

    std::unordered_map<std::string, CachedUrlEntry> url_map;
    std::unordered_map<std::string, CachedHostEntry> host_map;
    std::vector<CachedUrlEntry> urls;
    std::vector<CachedHostEntry> hosts;
};

struct InlineCompletionMatch {
    bool found = false;
    std::string completed_text;
    std::string navigate_url;
    std::string title;
    bool is_bookmark = false;
};

struct OmniboxState {
    uint64_t generation = 0;
    guint db_debounce_source_id = 0;
    guint suggest_debounce_source_id = 0;
    guint suggest_timeout_source_id = 0;
    guint inline_idle_source_id = 0;

    SoupSession* soup_session = nullptr;
    GCancellable* suggest_cancellable = nullptr;

    orion::ProfileId observed_profile_id = orion::ProfileId(0);
    orion::ObserverId history_observer_id = orion::ObserverId(0);
    orion::ObserverId bookmarks_observer_id = orion::ObserverId(0);

    bool suppress_on_changed = false;
    bool suppress_inline_next_change = false;
    bool user_is_editing = false;
    bool user_navigated_dropdown = false;
    bool restored_full_url_on_focus = false;

    bool pointer_pressed_inside = false;
    bool pointer_dragged = false;
    bool select_all_on_release = false;
    double press_x = 0.0;
    double press_y = 0.0;

    std::string last_typed_text;
    std::string raw_typed_text;
    std::string active_display_text;
    bool has_inline_completion = false;
    std::string inline_completed_text;
    std::string inline_completed_url;
    std::string inline_completed_title;

    std::vector<OmniboxSuggestion> local_suggestions;
    std::vector<std::string> remote_suggestions;
    std::vector<OmniboxSuggestion> presented_items;

    // Preserves the submitted URL or search query in the address bar while the
    // page is initiating/loading so pressing Enter never flashes blank or reverts
    // to the previous page's URL before WebKit commits the navigation.
    bool has_pending_navigation = false;
    std::string pending_navigation_display;
    std::string pending_navigation_full;
    std::string pending_navigation_base_uri;
    GWeakRef pending_tab_content{};
    bool pending_tab_ref_inited = false;
};

static std::unordered_map<int64_t, std::shared_ptr<ProfileOmniboxCache>>&
profile_cache_registry()
{
    static std::unordered_map<int64_t, std::shared_ptr<ProfileOmniboxCache>> registry;
    return registry;
}

static std::shared_ptr<ProfileOmniboxCache>
get_or_create_profile_cache(orion::ProfileId profile_id)
{
    auto& reg = profile_cache_registry();
    auto it = reg.find(profile_id.value);
    if (it != reg.end()) {
        return it->second;
    }
    auto cache = std::make_shared<ProfileOmniboxCache>();
    cache->profile_id = profile_id;
    reg.emplace(profile_id.value, cache);
    return cache;
}

static bool
is_internal_newtab_uri(std::string_view uri)
{
    return uri.empty() ||
           uri == "orion://newtab/" ||
           uri == "orion://newtab" ||
           uri == "about:blank";
}

static std::string
to_lower_ascii(std::string_view input)
{
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

static std::string
trim_whitespace(std::string_view input)
{
    size_t first = input.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return "";
    }
    size_t last = input.find_last_not_of(" \t\r\n");
    return std::string(input.substr(first, last - first + 1));
}

static bool
contains_whitespace(std::string_view input)
{
    for (unsigned char ch : input) {
        if (std::isspace(ch)) {
            return true;
        }
    }
    return false;
}

static bool
starts_with_ci(std::string_view text, std::string_view prefix)
{
    if (text.size() < prefix.size()) {
        return false;
    }
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

static bool
is_http_or_https_url(std::string_view url)
{
    return starts_with_ci(url, "https://") || starts_with_ci(url, "http://");
}

// Clean unfocused display URL: Safari-style clean domain (e.g. "x.com", "github.com")
// for http(s) pages; falls back to stripped URL for internal/custom schemes.
static std::string
clean_display_url(std::string_view uri)
{
    if (is_internal_newtab_uri(uri)) {
        return "";
    }

    if (is_http_or_https_url(uri)) {
        std::string_view s = uri;
        if (starts_with_ci(s, "https://")) {
            s.remove_prefix(8);
        } else if (starts_with_ci(s, "http://")) {
            s.remove_prefix(7);
        }
        if (starts_with_ci(s, "www.") && s.size() > 4) {
            s.remove_prefix(4);
        }
        size_t delim = s.find_first_of("/?#");
        std::string_view host = (delim == std::string_view::npos) ? s : s.substr(0, delim);
        if (!host.empty()) {
            return std::string(host);
        }
    }

    std::string_view s = uri;
    size_t host_start = 0;
    size_t scheme_pos = s.find("://");
    if (scheme_pos != std::string_view::npos) {
        host_start = scheme_pos + 3;
    }

    if (host_start < s.size()) {
        size_t first_slash = s.find('/', host_start);
        if (first_slash != std::string_view::npos && first_slash == s.size() - 1) {
            s.remove_suffix(1);
        }
    }
    return std::string(s);
}

static std::string
full_uri_for_window(OrionWindow* win)
{
    if (!win) return "";
    std::string uri = orion_window_get_uri(win);
    if (is_internal_newtab_uri(uri)) {
        return "";
    }
    return uri;
}

static std::string
unfocused_uri_for_window(OrionWindow* win)
{
    return clean_display_url(full_uri_for_window(win));
}

// Strip http(s)://, leading www., and trailing root slash for matching/display in dropdown.
static std::string
strip_scheme_and_www(std::string_view url)
{
    std::string_view s = url;
    if (starts_with_ci(s, "https://")) {
        s.remove_prefix(8);
    } else if (starts_with_ci(s, "http://")) {
        s.remove_prefix(7);
    }
    if (starts_with_ci(s, "www.") && s.size() > 4) {
        s.remove_prefix(4);
    }
    size_t first_slash = s.find('/');
    if (first_slash != std::string_view::npos && first_slash == s.size() - 1) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

static std::string
extract_host_lower(std::string_view clean_no_scheme_www)
{
    size_t end = clean_no_scheme_www.find_first_of("/?#");
    std::string_view host = (end == std::string_view::npos)
        ? clean_no_scheme_www
        : clean_no_scheme_www.substr(0, end);
    return to_lower_ascii(host);
}

// Canonical deduplication key: lowercase host, strip scheme/www/root trailing slash,
// keep path/query case-sensitive so distinct case-sensitive IDs don't collide.
static std::string
canonical_dedup_key(std::string_view url)
{
    std::string stripped = strip_scheme_and_www(url);
    size_t delim = stripped.find_first_of("/?#");
    if (delim == std::string::npos) {
        return to_lower_ascii(stripped);
    }
    std::string key = to_lower_ascii(std::string_view(stripped).substr(0, delim));
    key.append(stripped.data() + delim, stripped.size() - delim);
    return key;
}

static const char*
search_engine_display_name(orion::settings::SearchEngine engine)
{
    switch (engine) {
        case orion::settings::SearchEngine::kagi:       return "Kagi Search";
        case orion::settings::SearchEngine::google:     return "Google Search";
        case orion::settings::SearchEngine::bing:       return "Bing Search";
        case orion::settings::SearchEngine::yandex:     return "Yandex Search";
        case orion::settings::SearchEngine::duckduckgo: return "DuckDuckGo";
        case orion::settings::SearchEngine::startpage:  return "Startpage";
        case orion::settings::SearchEngine::brave:      return "Brave Search";
        case orion::settings::SearchEngine::ecosia:     return "Ecosia";
        case orion::settings::SearchEngine::yahoo:      return "Yahoo Search";
        case orion::settings::SearchEngine::baidu:      return "Baidu";
        case orion::settings::SearchEngine::qwant:      return "Qwant";
        case orion::settings::SearchEngine::mojeek:     return "Mojeek";
        case orion::settings::SearchEngine::you_com:    return "You.com";
        default:                                        return "Web Search";
    }
}

static int
recency_bonus(int64_t visited_at, int64_t now_sec)
{
    if (visited_at <= 0 || now_sec <= 0) {
        return 0;
    }
    int64_t age = now_sec - visited_at;
    if (age < 0) age = 0;
    if (age < 86400) return 30;            // Last 24h
    if (age < 7 * 86400) return 20;        // Last 7 days
    if (age < 30 * 86400) return 10;       // Last 30 days
    if (age < 90 * 86400) return 5;        // Last 90 days
    return 0;
}

static void
upsert_cache_entry(
    std::unordered_map<std::string, CachedUrlEntry>& url_map,
    std::unordered_map<std::string, CachedHostEntry>& host_map,
    std::string_view url,
    std::string_view title,
    bool is_bookmark,
    int64_t visited_at)
{
    if (url.empty() || is_internal_newtab_uri(url)) {
        return;
    }

    std::string canon = canonical_dedup_key(url);
    if (canon.empty()) {
        return;
    }

    std::string clean = strip_scheme_and_www(url);
    std::string clean_lower = to_lower_ascii(clean);
    std::string host_lower = extract_host_lower(clean);

    auto url_it = url_map.find(canon);
    if (url_it == url_map.end()) {
        CachedUrlEntry entry;
        entry.url = std::string(url);
        entry.title = std::string(title);
        entry.clean_display = std::move(clean);
        entry.clean_lower = std::move(clean_lower);
        entry.host_lower = host_lower;
        entry.title_lower = to_lower_ascii(title);
        entry.is_bookmark = is_bookmark;
        entry.visit_count = is_bookmark ? 2 : 1;
        entry.visited_at = visited_at;
        url_map.emplace(std::move(canon), std::move(entry));
    } else {
        CachedUrlEntry& existing = url_it->second;
        existing.visit_count++;
        if (is_bookmark) {
            existing.is_bookmark = true;
            if (!title.empty()) {
                existing.title = std::string(title);
                existing.title_lower = to_lower_ascii(title);
            }
            existing.url = std::string(url);
        } else {
            if (visited_at > existing.visited_at) {
                existing.visited_at = visited_at;
                if (!title.empty() && !existing.is_bookmark) {
                    existing.title = std::string(title);
                    existing.title_lower = to_lower_ascii(title);
                }
            }
            // Prefer https over http when merging duplicate history entries
            if (starts_with_ci(url, "https://") && starts_with_ci(existing.url, "http://")) {
                existing.url = std::string(url);
            }
        }
    }

    // Only index web hosts for domain inline completion
    if (!is_http_or_https_url(url) || host_lower.empty() || host_lower.find('.') == std::string::npos) {
        return;
    }

    bool is_root = (clean_lower == host_lower);
    std::string root_url = (starts_with_ci(url, "http://") ? "http://" : "https://") + host_lower + "/";

    auto host_it = host_map.find(host_lower);
    if (host_it == host_map.end()) {
        CachedHostEntry h;
        h.host_lower = host_lower;
        h.best_url = std::move(root_url);
        h.title = std::string(title);
        h.has_root_title = is_root && !title.empty();
        h.is_bookmark = is_bookmark;
        h.visit_count = is_bookmark ? 2 : 1;
        h.visited_at = visited_at;
        host_map.emplace(std::move(host_lower), std::move(h));
    } else {
        CachedHostEntry& existing = host_it->second;
        existing.visit_count++;
        if (is_bookmark) {
            existing.is_bookmark = true;
        }
        if (visited_at > existing.visited_at) {
            existing.visited_at = visited_at;
        }
        if (starts_with_ci(url, "https://") && starts_with_ci(existing.best_url, "http://")) {
            existing.best_url = "https://" + existing.host_lower + "/";
        }
        if (is_root && !title.empty()) {
            existing.title = std::string(title);
            existing.has_root_title = true;
        } else if (!existing.has_root_title && existing.title.empty() && !title.empty()) {
            existing.title = std::string(title);
        }
    }
}

static void
rebuild_flat_cache_vectors(ProfileOmniboxCache& cache)
{
    cache.urls.clear();
    cache.urls.reserve(cache.url_map.size());
    for (const auto& kv : cache.url_map) {
        cache.urls.push_back(kv.second);
    }

    cache.hosts.clear();
    cache.hosts.reserve(cache.host_map.size());
    for (const auto& kv : cache.host_map) {
        cache.hosts.push_back(kv.second);
    }
}

static void
refresh_profile_cache_async(orion::ProfileId profile_id, bool force)
{
    if (profile_id == orion::ProfileId(0) || !global_core_api) {
        return;
    }

    auto cache = get_or_create_profile_cache(profile_id);
    if (cache->loading) {
        return;
    }

    int64_t now_us = g_get_monotonic_time();
    if (!force && cache->loaded && (now_us - cache->last_refresh_us) < kCacheRefreshIntervalUs) {
        return;
    }

    cache->loading = true;

    // Refresh default search engine name for Top Action Row subtitle
    global_core_api->get_setting(profile_id, orion::settings::search::search_engine,
        [cache](orion::GetSettingReply<orion::settings::SearchEngine> reply) {
            if (!reply.err) {
                cache->default_search_engine_name = search_engine_display_name(reply.value);
            }
        });

    struct Staging {
        std::shared_ptr<ProfileOmniboxCache> cache;
        std::unordered_map<std::string, CachedUrlEntry> url_map;
        std::unordered_map<std::string, CachedHostEntry> host_map;
        std::vector<orion::HistoryEntryId> history_ids;
        size_t next_offset = 0;
        bool bookmarks_done = false;
        bool history_done = false;
        bool published_initial = false;
    };

    auto staging = std::make_shared<Staging>();
    staging->cache = cache;

    auto publish_snapshot = [staging](bool final_publish) {
        auto& c = *staging->cache;
        c.url_map = staging->url_map;
        c.host_map = staging->host_map;
        rebuild_flat_cache_vectors(c);
        c.loaded = true;
        if (final_publish) {
            c.loading = false;
            c.last_refresh_us = g_get_monotonic_time();
        }
    };

    auto check_finish = [staging, publish_snapshot]() {
        if (staging->bookmarks_done && staging->history_done) {
            publish_snapshot(true);
        } else if (!staging->published_initial && staging->bookmarks_done && staging->next_offset > 0) {
            staging->published_initial = true;
            publish_snapshot(false);
        }
    };

    // 1. Fetch all bookmarks
    orion::GetBookmarksByQuery bm_query{
        .profile_id = profile_id,
        .search_filter = "",
    };
    global_core_api->get_bookmarks_by_query(bm_query, [staging, check_finish](orion::GetBookmarksReply reply) {
        if (!reply.err) {
            for (const auto& bm : reply.bookmarks) {
                upsert_cache_entry(staging->url_map, staging->host_map, bm.address, bm.name, true, 0);
            }
        }
        staging->bookmarks_done = true;
        check_finish();
    });

    // 2. Fetch up to kMaxCacheHistoryIds most recent history entries in safe chunks
    orion::GetHistoryEntryIdsQuery hist_query{
        .profile_id = profile_id,
        .visited_after = orion::UnixTimeUtc64(0),
        .visited_before = orion::UnixTimeUtc64(std::numeric_limits<int64_t>::max()),
        .search_filter = "",
    };
    global_core_api->get_history_entry_ids(hist_query, [staging, check_finish](orion::GetHistoryEntryIdsReply reply) {
        if (reply.err || reply.ids.empty()) {
            staging->history_done = true;
            check_finish();
            return;
        }

        staging->history_ids = std::move(reply.ids);
        if (staging->history_ids.size() > kMaxCacheHistoryIds) {
            staging->history_ids.resize(kMaxCacheHistoryIds);
        }

        auto fetch_batch = std::make_shared<std::function<void()>>();
        *fetch_batch = [staging, check_finish, fetch_batch]() {
            if (staging->next_offset >= staging->history_ids.size()) {
                staging->history_done = true;
                check_finish();
                return;
            }

            size_t end = std::min(staging->next_offset + kCacheBatchSize, staging->history_ids.size());
            std::vector<orion::HistoryEntryId> chunk(
                staging->history_ids.begin() + static_cast<std::ptrdiff_t>(staging->next_offset),
                staging->history_ids.begin() + static_cast<std::ptrdiff_t>(end));
            staging->next_offset = end;

            global_core_api->get_history_entries(chunk, [staging, check_finish, fetch_batch](orion::GetHistoryEntriesReply entries_reply) {
                if (!entries_reply.err) {
                    for (const auto& h : entries_reply.entries) {
                        upsert_cache_entry(
                            staging->url_map,
                            staging->host_map,
                            h.address,
                            h.website,
                            false,
                            h.visited_at.value);
                    }
                }

                if (staging->next_offset >= staging->history_ids.size()) {
                    staging->history_done = true;
                    check_finish();
                } else {
                    // Publish early snapshot after first chunk so inline completion is warm immediately
                    check_finish();
                    (*fetch_batch)();
                }
            });
        };

        (*fetch_batch)();
    });
}

// ---------------------------------------------------------------------------
// Ranking & Scoring: exact domain prefix > URL prefix > title prefix >
// host substring > URL/title/token substring > recency
// ---------------------------------------------------------------------------
static int
score_candidate(
    std::string_view query_lower,
    const std::vector<std::string_view>& tokens,
    std::string_view title_lower,
    std::string_view clean_lower,
    std::string_view host_lower,
    std::string_view url_lower,
    bool is_bookmark,
    int visit_count,
    int64_t visited_at,
    int64_t now_sec)
{
    if (query_lower.empty()) {
        return 0;
    }

    int base_score = 0;
    bool is_root = (clean_lower == host_lower);

    if (tokens.size() <= 1) {
        if (!host_lower.empty() && host_lower.starts_with(query_lower)) {
            // Tier 1: Exact domain / domain prefix (1000+)
            base_score = 1000;
            if (host_lower == query_lower) {
                base_score += 150;
            }
            if (is_root) {
                base_score += 80;
            }
            base_score += static_cast<int>(
                (query_lower.size() * 60) / std::max<size_t>(host_lower.size(), 1));
        } else if (clean_lower.starts_with(query_lower) || url_lower.starts_with(query_lower)) {
            // Tier 2: URL prefix (800+)
            base_score = 800;
            int len_penalty = static_cast<int>(clean_lower.size() / 4);
            base_score += std::max(0, 40 - len_penalty);
        } else if (!title_lower.empty() && title_lower.starts_with(query_lower)) {
            // Tier 3a: Exact title prefix (650)
            base_score = 650;
        } else if (!title_lower.empty() &&
                   title_lower.find(" " + std::string(query_lower)) != std::string::npos) {
            // Tier 3b: Word-start title prefix (600)
            base_score = 600;
        } else if (!host_lower.empty() && host_lower.find(query_lower) != std::string_view::npos) {
            // Tier 4: Host substring (400+)
            base_score = 400;
            if (host_lower.find("." + std::string(query_lower)) != std::string::npos) {
                base_score += 40;
            }
            if (is_root) {
                base_score += 25;
            }
        } else if (clean_lower.find(query_lower) != std::string_view::npos ||
                   url_lower.find(query_lower) != std::string_view::npos) {
            // Tier 5a: URL substring (240)
            base_score = 240;
        } else if (!title_lower.empty() && title_lower.find(query_lower) != std::string_view::npos) {
            // Tier 5b: Title substring (200)
            base_score = 200;
        } else {
            return 0;
        }
    } else {
        // Multi-word query: every token must appear in clean_lower or title_lower
        bool host_hit = false;
        bool title_prefix_hit = !title_lower.empty() && title_lower.starts_with(tokens[0]);
        for (std::string_view tok : tokens) {
            bool in_url = (clean_lower.find(tok) != std::string_view::npos);
            bool in_title = (!title_lower.empty() && title_lower.find(tok) != std::string_view::npos);
            if (!in_url && !in_title) {
                return 0;
            }
            if (!host_lower.empty() && host_lower.find(tok) != std::string_view::npos) {
                host_hit = true;
            }
        }
        base_score = title_prefix_hit ? 600 : (host_hit ? 420 : 240);
    }

    // Tie-breaker bonuses strictly capped below the 200-point inter-tier gap
    int bonus = 0;
    if (is_bookmark) {
        bonus += 45;
    }
    bonus += std::min(visit_count * 4, 40);
    bonus += recency_bonus(visited_at, now_sec);

    return base_score + bonus;
}

static std::vector<std::string_view>
split_tokens(std::string_view s)
{
    std::vector<std::string_view> tokens;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) {
            ++i;
        }
        if (i >= s.size()) break;
        size_t start = i;
        while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) {
            ++i;
        }
        tokens.push_back(s.substr(start, i - start));
    }
    return tokens;
}

static InlineCompletionMatch
find_inline_completion(const ProfileOmniboxCache* cache, std::string_view typed)
{
    InlineCompletionMatch result;
    if (!cache || typed.empty() || contains_whitespace(typed) || typed[0] == '?') {
        return result;
    }

    std::string_view scheme_prefix;
    std::string_view rest = typed;
    if (starts_with_ci(rest, "https://")) {
        scheme_prefix = rest.substr(0, 8);
        rest.remove_prefix(8);
    } else if (starts_with_ci(rest, "http://")) {
        scheme_prefix = rest.substr(0, 7);
        rest.remove_prefix(7);
    }
    if (rest.empty()) {
        return result;
    }

    std::string_view www_prefix;
    if (starts_with_ci(rest, "www.")) {
        www_prefix = rest.substr(0, 4);
        rest.remove_prefix(4);
    }
    if (rest.empty()) {
        return result;
    }

    std::string core_lower = to_lower_ascii(rest);
    int64_t now_sec = static_cast<int64_t>(std::time(nullptr));

    if (core_lower.find('/') == std::string::npos) {
        // Domain-level inline completion (e.g., "git" -> "github.com")
        const CachedHostEntry* best = nullptr;
        int best_score = -1;

        for (const auto& h : cache->hosts) {
            if (h.host_lower.size() <= core_lower.size()) continue;
            if (!h.host_lower.starts_with(core_lower)) continue;

            int score = (h.is_bookmark ? 120 : 0) +
                        std::min(h.visit_count * 15, 300) +
                        recency_bonus(h.visited_at, now_sec) +
                        std::max(0, 60 - static_cast<int>(h.host_lower.size()) * 2);

            if (!best || score > best_score ||
                (score == best_score && h.visited_at > best->visited_at)) {
                best = &h;
                best_score = score;
            }
        }

        if (best) {
            result.found = true;
            result.completed_text = std::string(typed) + best->host_lower.substr(core_lower.size());
            if (!scheme_prefix.empty()) {
                result.navigate_url = to_lower_ascii(scheme_prefix) +
                                      to_lower_ascii(www_prefix) +
                                      best->host_lower + "/";
            } else {
                result.navigate_url = best->best_url;
            }
            result.title = best->title;
            result.is_bookmark = best->is_bookmark;
            return result;
        }
    }

    // Path-level inline completion (e.g., "github.com/o" -> "github.com/omacom/omasnap")
    const CachedUrlEntry* best_url = nullptr;
    int best_url_score = -1;

    for (const auto& u : cache->urls) {
        if (!is_http_or_https_url(u.url)) continue;
        if (u.clean_lower.size() <= core_lower.size()) continue;
        if (!u.clean_lower.starts_with(core_lower)) continue;
        if (u.clean_display.size() <= rest.size()) continue;

        int score = (u.is_bookmark ? 120 : 0) +
                    std::min(u.visit_count * 15, 300) +
                    recency_bonus(u.visited_at, now_sec) +
                    std::max(0, 80 - static_cast<int>(u.clean_lower.size()));

        if (!best_url || score > best_url_score ||
            (score == best_url_score && u.visited_at > best_url->visited_at)) {
            best_url = &u;
            best_url_score = score;
        }
    }

    if (best_url) {
        result.found = true;
        result.completed_text = std::string(typed) + best_url->clean_display.substr(rest.size());
        result.navigate_url = best_url->url;
        result.title = best_url->title;
        result.is_bookmark = best_url->is_bookmark;
    }

    return result;
}

static std::vector<OmniboxSuggestion>
query_local_cache_suggestions(const ProfileOmniboxCache* cache, std::string_view query_text)
{
    std::vector<OmniboxSuggestion> out;
    if (!cache || query_text.empty()) {
        return out;
    }

    std::string query_lower = to_lower_ascii(query_text);
    std::vector<std::string_view> tokens = split_tokens(query_lower);
    int64_t now_sec = static_cast<int64_t>(std::time(nullptr));

    for (const auto& u : cache->urls) {
        std::string url_lower = to_lower_ascii(u.url);
        int score = score_candidate(
            query_lower,
            tokens,
            u.title_lower,
            u.clean_lower,
            u.host_lower,
            url_lower,
            u.is_bookmark,
            u.visit_count,
            u.visited_at,
            now_sec);
        if (score <= 0) continue;

        OmniboxSuggestion s;
        s.kind = u.is_bookmark ? OmniboxItemKind::Bookmark : OmniboxItemKind::History;
        s.title = u.title.empty() ? u.clean_display : u.title;
        s.subtitle = u.clean_display;
        s.url = u.url;
        s.fill_text = u.url;
        s.badge = u.is_bookmark ? "Bookmark" : "";
        s.score = score;
        s.visit_count = u.visit_count;
        s.visited_at = u.visited_at;
        out.push_back(std::move(s));
    }

    std::stable_sort(out.begin(), out.end(), [](const OmniboxSuggestion& a, const OmniboxSuggestion& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.visit_count != b.visit_count) return a.visit_count > b.visit_count;
        return a.visited_at > b.visited_at;
    });

    if (out.size() > 12) {
        out.resize(12);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Zero-exception RFC 8259 JSON parser for Google Firefox Suggest:
// ["query", ["suggestion 1", "suggestion 2", ...]]
// ---------------------------------------------------------------------------
static void
append_utf8_codepoint(std::string& out, uint32_t cp)
{
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

static bool
parse_hex4(std::string_view s, size_t pos, uint32_t* out_val)
{
    if (pos + 4 > s.size()) return false;
    uint32_t val = 0;
    for (size_t i = 0; i < 4; ++i) {
        char c = s[pos + i];
        uint32_t digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<uint32_t>(10 + (c - 'a'));
        else if (c >= 'A' && c <= 'F') digit = static_cast<uint32_t>(10 + (c - 'A'));
        else return false;
        val = (val << 4) | digit;
    }
    *out_val = val;
    return true;
}

static void
json_skip_ws(std::string_view s, size_t& pos)
{
    while (pos < s.size() &&
           (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) {
        ++pos;
    }
}

static bool
json_parse_string(std::string_view s, size_t& pos, std::string& out)
{
    out.clear();
    if (pos >= s.size() || s[pos] != '"') {
        return false;
    }
    ++pos;

    while (pos < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[pos++]);
        if (c == '"') {
            return true;
        }
        if (c < 0x20) {
            return false;
        }
        if (c != '\\') {
            out.push_back(static_cast<char>(c));
            continue;
        }
        if (pos >= s.size()) {
            return false;
        }
        char esc = s[pos++];
        switch (esc) {
            case '"':  out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/':  out.push_back('/'); break;
            case 'b':  out.push_back('\b'); break;
            case 'f':  out.push_back('\f'); break;
            case 'n':  out.push_back('\n'); break;
            case 'r':  out.push_back('\r'); break;
            case 't':  out.push_back('\t'); break;
            case 'u': {
                uint32_t cp = 0;
                if (!parse_hex4(s, pos, &cp)) {
                    return false;
                }
                pos += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (pos + 6 <= s.size() && s[pos] == '\\' && s[pos + 1] == 'u') {
                        uint32_t low = 0;
                        if (parse_hex4(s, pos + 2, &low) && low >= 0xDC00 && low <= 0xDFFF) {
                            pos += 6;
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        }
                    }
                }
                append_utf8_codepoint(out, cp);
                break;
            }
            default:
                return false;
        }
    }
    return false;
}

static std::vector<std::string>
parse_firefox_suggest_json(std::string_view body)
{
    std::vector<std::string> suggestions;
    size_t pos = 0;

    json_skip_ws(body, pos);
    if (pos >= body.size() || body[pos] != '[') return suggestions;
    ++pos;

    json_skip_ws(body, pos);
    std::string echoed_query;
    if (!json_parse_string(body, pos, echoed_query)) return suggestions;

    json_skip_ws(body, pos);
    if (pos >= body.size() || body[pos] != ',') return suggestions;
    ++pos;

    json_skip_ws(body, pos);
    if (pos >= body.size() || body[pos] != '[') return suggestions;
    ++pos;

    while (pos < body.size()) {
        json_skip_ws(body, pos);
        if (pos < body.size() && body[pos] == ']') {
            break;
        }
        std::string item;
        if (!json_parse_string(body, pos, item)) {
            break;
        }
        std::string cleaned = trim_whitespace(item);
        if (!cleaned.empty()) {
            suggestions.push_back(std::move(cleaned));
            if (suggestions.size() >= 8) {
                break;
            }
        }
        json_skip_ws(body, pos);
        if (pos < body.size() && body[pos] == ',') {
            ++pos;
            continue;
        }
        break;
    }

    return suggestions;
}

static bool
should_skip_live_suggest(std::string_view query)
{
    if (query.empty() || query.size() > 256) {
        return true;
    }
    if (query.find("://") != std::string_view::npos) {
        return true;
    }
    if (starts_with_ci(query, "localhost") || starts_with_ci(query, "127.") ||
        starts_with_ci(query, "192.168.") || starts_with_ci(query, "10.")) {
        return true;
    }
    return false;
}

static bool
is_modifier_key(guint keyval)
{
    switch (keyval) {
        case GDK_KEY_Shift_L:
        case GDK_KEY_Shift_R:
        case GDK_KEY_Control_L:
        case GDK_KEY_Control_R:
        case GDK_KEY_Alt_L:
        case GDK_KEY_Alt_R:
        case GDK_KEY_Super_L:
        case GDK_KEY_Super_R:
        case GDK_KEY_Meta_L:
        case GDK_KEY_Meta_R:
        case GDK_KEY_Caps_Lock:
        case GDK_KEY_ISO_Level3_Shift:
            return true;
        default:
            return false;
    }
}

static void
focus_active_webpage(OrionWindow* win)
{
    if (!win) return;
    if (MAIN_IS_WINDOW(win)) {
        if (OrionWebviewTabContent* content = main_window_get_current_tab_content(MAIN_WINDOW(win))) {
#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
            if (WebKitWebView* webview = orion_webview_tab_content_get_webview(content)) {
                gtk_widget_grab_focus(GTK_WIDGET(webview));
                return;
            }
#endif
            gtk_widget_grab_focus(GTK_WIDGET(content));
            return;
        }
    }
    gtk_window_set_focus(GTK_WINDOW(win), NULL);
}

} // namespace

struct _OrionAddressEntryClass
{
    GtkEntryClass parent_class;
};

struct _OrionAddressEntry
{
    GtkEntry parent;

    GtkPopover* search_completion_popover;
    GtkPopover* search_popover;
    GtkPopover* omnibox_popover;
    CirrusGlassCard* omnibox_glass_card;
    AdwClamp* omnibox_clamp;
    GtkListBox* omnibox_list;

    OmniboxState* state;
    bool focus_within;
};

G_DEFINE_TYPE(OrionAddressEntry, orion_address_entry, GTK_TYPE_ENTRY)

static void
cancel_live_suggest(OmniboxState* state)
{
    if (!state) return;
    g_clear_handle_id(&state->suggest_debounce_source_id, g_source_remove);
    g_clear_handle_id(&state->suggest_timeout_source_id, g_source_remove);
    if (state->suggest_cancellable) {
        g_cancellable_cancel(state->suggest_cancellable);
        g_clear_object(&state->suggest_cancellable);
    }
}

static void
set_entry_text_silently(OrionAddressEntry* self, const std::string& text)
{
    if (!self->state) return;
    self->state->suppress_on_changed = true;
    gtk_editable_set_text(GTK_EDITABLE(self), text.c_str());
    self->state->suppress_on_changed = false;
}

static void
sync_popover_width(OrionAddressEntry* self)
{
    if (!self->omnibox_list) return;
    // Measure the outer address_entry_overlay pill width (padding: 0), NOT #address-entry's
    // padded content box (which is 76px narrower), and make the omnibox results box generously
    // wider than the URL pill so long titles & URLs have room to breathe.
    GtkWidget* pill = gtk_widget_get_parent(GTK_WIDGET(self));
    int pill_width = pill ? gtk_widget_get_width(pill) : 0;
    if (pill_width <= 0) {
        pill_width = gtk_widget_get_width(GTK_WIDGET(self)) + 76;
    }
    if (pill_width <= 76) {
        pill_width = 580;
    }
    int target_outer_width = std::max(pill_width + 120, 740);
    if (GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self)); root && GTK_IS_WIDGET(root)) {
        int win_width = gtk_widget_get_width(GTK_WIDGET(root));
        if (win_width > 360) {
            target_outer_width = std::min(target_outer_width, win_width - 48);
        }
    }
    // Subtract CirrusGlassCard horizontal padding (2 * 6px = 12px).
    int list_width = std::max(target_outer_width - 12, 320);
    gtk_widget_set_size_request(GTK_WIDGET(self->omnibox_list), list_width, -1);
    if (self->omnibox_clamp) {
        adw_clamp_set_maximum_size(self->omnibox_clamp, list_width);
        adw_clamp_set_tightening_threshold(self->omnibox_clamp, list_width);
        gtk_widget_set_size_request(GTK_WIDGET(self->omnibox_clamp), list_width, -1);
    }
}

static void
orion_address_entry_popdown(OrionAddressEntry* self)
{
    if (self->state) {
        self->state->generation++;
        g_clear_handle_id(&self->state->db_debounce_source_id, g_source_remove);
        g_clear_handle_id(&self->state->inline_idle_source_id, g_source_remove);
        cancel_live_suggest(self->state);
        self->state->user_navigated_dropdown = false;
    }
    if (self->search_completion_popover) {
        gtk_popover_popdown(self->search_completion_popover);
    }
    if (self->search_popover) {
        gtk_popover_popdown(self->search_popover);
    }
    if (self->omnibox_popover && gtk_widget_get_visible(GTK_WIDGET(self->omnibox_popover))) {
        gtk_popover_popdown(self->omnibox_popover);
    }
    if (self->omnibox_list) {
        gtk_list_box_unselect_all(self->omnibox_list);
    }
}

static void
clear_pending_navigation(OrionAddressEntry* self)
{
    if (!self || !self->state) return;
    self->state->has_pending_navigation = false;
    self->state->pending_navigation_display.clear();
    self->state->pending_navigation_full.clear();
    self->state->pending_navigation_base_uri.clear();
    if (self->state->pending_tab_ref_inited) {
        g_weak_ref_set(&self->state->pending_tab_content, nullptr);
    }
}

static bool
pending_navigation_matches_current_tab(OrionAddressEntry* self, OrionWindow* win)
{
    if (!self || !self->state || !self->state->has_pending_navigation) {
        return false;
    }
    if (!win || !MAIN_IS_WINDOW(win)) {
        return true;
    }
    OrionWebviewTabContent* current_tab = main_window_get_current_tab_content(MAIN_WINDOW(win));
    if (!self->state->pending_tab_ref_inited) {
        return true;
    }
    gpointer pending_obj = g_weak_ref_get(&self->state->pending_tab_content);
    if (!pending_obj) {
        return current_tab == nullptr;
    }
    bool same = (pending_obj == static_cast<gpointer>(current_tab));
    g_object_unref(pending_obj);
    return same;
}

static void
latch_pending_navigation(
    OrionAddressEntry* self,
    OrionWindow* win,
    const std::string& display_text,
    const std::string& full_text)
{
    if (!self || !self->state) return;
    if (!self->state->pending_tab_ref_inited) {
        g_weak_ref_init(&self->state->pending_tab_content, nullptr);
        self->state->pending_tab_ref_inited = true;
    }
    OrionWebviewTabContent* current_tab =
        (win && MAIN_IS_WINDOW(win)) ? main_window_get_current_tab_content(MAIN_WINDOW(win)) : nullptr;
    g_weak_ref_set(&self->state->pending_tab_content, current_tab);

    self->state->has_pending_navigation = true;
    self->state->pending_navigation_base_uri = full_uri_for_window(win);
    self->state->pending_navigation_display = display_text;
    self->state->pending_navigation_full = full_text;
}

static void
navigate_to_uri_and_unfocus(OrionAddressEntry* self, const std::string& raw_uri, bool open_in_new_tab = false)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !ORION_IS_WINDOW(root)) return;
    OrionWindow* win = ORION_WINDOW(root);

    orion_address_entry_popdown(self);
    if (self->state) {
        self->state->user_is_editing = false;
        self->state->has_inline_completion = false;
        self->state->restored_full_url_on_focus = false;
    }

    orion::Uri uri = orion::Uri::parse_user_input(raw_uri.c_str());
    if (!uri.uri().empty()) {
        if (open_in_new_tab && MAIN_IS_WINDOW(win)) {
            if (OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(MAIN_WINDOW(win))) {
                OrionWebviewTabViewNewTabOptions opts{};
                opts.autoselect = true;
                opts.ignore_when_opening_setting = true;
                orion_webview_tab_view_new_tab_with_uri(tab_view, uri.uri().c_str(), opts);
            } else {
                std::string display = clean_display_url(uri.uri());
                latch_pending_navigation(self, win, display, uri.uri());
                set_entry_text_silently(self, display);
                g_object_set(win, "uri", uri.uri().c_str(), NULL);
            }
        } else {
            std::string display = clean_display_url(uri.uri());
            latch_pending_navigation(self, win, display, uri.uri());
            set_entry_text_silently(self, display);
            g_object_set(win, "uri", uri.uri().c_str(), NULL);
        }
    }
    focus_active_webpage(win);
}

static std::string
build_ctrl_enter_url(const std::string& raw_input)
{
    std::string trimmed = trim_whitespace(raw_input);
    if (trimmed.empty()) return {};
    if (trimmed.find("://") != std::string::npos) {
        return trimmed;
    }
    // Strip any whitespace-separated tokens beyond the first if single-word host
    if (trimmed.find_first_of(" \t\r\n") != std::string::npos) {
        return {};
    }
    bool has_dot = trimmed.find('.') != std::string::npos;
    bool has_slash = trimmed.find('/') != std::string::npos;
    bool has_colon = trimmed.find(':') != std::string::npos;
    if (has_dot || has_slash || has_colon) {
        return "https://" + trimmed;
    }
    return "https://www." + trimmed + ".com/";
}

static void
execute_search_and_unfocus(OrionAddressEntry* self, const std::string& search_query, bool open_in_new_tab = false)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !ORION_IS_WINDOW(root)) return;
    OrionWindow* win = ORION_WINDOW(root);

    orion_address_entry_popdown(self);
    if (self->state) {
        self->state->user_is_editing = false;
        self->state->has_inline_completion = false;
        self->state->restored_full_url_on_focus = false;
    }

    if (!open_in_new_tab) {
        // Keep the user's submitted search query visible immediately while the
        // search engine lookup and initial page load are in flight.
        latch_pending_navigation(self, win, search_query, search_query);
        set_entry_text_silently(self, search_query);
    }

    orion::ProfileId profile_id = orion_window_get_profile_id(win);
    orion::gtk::WeakRefWrapper win_weak(win);
    orion::gtk::WeakRefWrapper entry_weak(self);

    global_core_api->get_setting(profile_id, orion::settings::search::search_engine,
        [search_query, win_weak, entry_weak, profile_id, open_in_new_tab](orion::GetSettingReply<orion::settings::SearchEngine> reply) {
            VERIFY_LOG(reply.err);

            orion::settings::SearchEngine default_engine = reply.value;

            orion::MatchSearchEnginesQuery query{
                .query_string = search_query,
                .profile_id = profile_id,
            };

            global_core_api->match_search_engines(query,
                [default_engine, win_weak, entry_weak, search_query, open_in_new_tab](orion::MatchSearchEnginesReply match_reply) {
                    VERIFY_LOG(match_reply.err);

                    auto win_strong = win_weak.lock();
                    if (!win_strong) return;
                    OrionWindow* w = ORION_WINDOW(win_strong.get());
                    auto entry_strong = entry_weak.lock();
                    OrionAddressEntry* entry = entry_strong ? ORION_ADDRESS_ENTRY(entry_strong.get()) : nullptr;

                    auto open_uri = [w, entry, open_in_new_tab](const orion::Uri& uri) {
                        if (open_in_new_tab && MAIN_IS_WINDOW(w)) {
                            if (OrionWebviewTabView* tab_view = main_window_get_webview_tab_view(MAIN_WINDOW(w))) {
                                OrionWebviewTabViewNewTabOptions opts{};
                                opts.autoselect = true;
                                opts.ignore_when_opening_setting = true;
                                orion_webview_tab_view_new_tab_with_uri(tab_view, uri.uri().c_str(), opts);
                                return;
                            }
                        }
                        if (entry && entry->state && entry->state->has_pending_navigation &&
                            pending_navigation_matches_current_tab(entry, w)) {
                            entry->state->pending_navigation_full = uri.uri();
                            entry->state->pending_navigation_display = clean_display_url(uri.uri());
                            if (!entry->focus_within) {
                                set_entry_text_silently(entry, entry->state->pending_navigation_display);
                            }
                        }
                        g_object_set(w, "uri", uri.uri().c_str(), NULL);
                    };

                    if (match_reply.matches.empty()) {
                        if (default_engine == orion::settings::SearchEngine::none) {
                            if (entry) {
                                clear_pending_navigation(entry);
                            }
                            AdwDialog* dialog = set_default_search_engine_dialog_new(w);
                            adw_dialog_present(dialog, GTK_WIDGET(w));
                            return;
                        }

                        orion::SearchEngineInfo info{};
                        VERIFY_LOG(orion::get_search_engine_info(default_engine, &info));

                        orion::Uri uri = orion::get_search_uri(info.search_uri_template, search_query);
                        open_uri(uri);
                    } else {
                        const orion::SearchEngineMatch& match = match_reply.matches[0];
                        orion::Uri uri = orion::get_search_uri(match.search_url_template, match.search_query);
                        open_uri(uri);
                    }
                });
        });

    focus_active_webpage(win);
}

static void
execute_omnibox_item(OrionAddressEntry* self, const OmniboxSuggestion& item, bool open_in_new_tab = false)
{
    switch (item.kind) {
        case OmniboxItemKind::ActionNavigate:
        case OmniboxItemKind::Bookmark:
        case OmniboxItemKind::History:
            navigate_to_uri_and_unfocus(self, item.url, open_in_new_tab);
            break;
        case OmniboxItemKind::ActionSearch:
        case OmniboxItemKind::SearchSuggestion:
            execute_search_and_unfocus(self, item.query, open_in_new_tab);
            break;
    }
}

static void
omnibox_clear_rows(OrionAddressEntry* self)
{
    if (!self->omnibox_list) return;
    GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(self->omnibox_list));
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_list_box_remove(self->omnibox_list, child);
        child = next;
    }
}

static const char*
icon_name_for_item(OmniboxItemKind kind)
{
    switch (kind) {
        case OmniboxItemKind::ActionNavigate:   return "ph-globe-simple-symbolic";
        case OmniboxItemKind::ActionSearch:     return "ph-magnifying-glass-symbolic";
        case OmniboxItemKind::Bookmark:         return "ph-star-fill-symbolic";
        case OmniboxItemKind::History:          return "ph-clock-counter-clockwise-symbolic";
        case OmniboxItemKind::SearchSuggestion: return "ph-magnifying-glass-symbolic";
    }
    return "ph-globe-simple-symbolic";
}

static GtkWidget*
build_omnibox_row(const OmniboxSuggestion& item)
{
    GtkWidget* row = gtk_list_box_row_new();
    gtk_widget_add_css_class(row, "orion-omnibox-row");
    if (item.kind == OmniboxItemKind::ActionNavigate || item.kind == OmniboxItemKind::ActionSearch) {
        gtk_widget_add_css_class(row, "orion-omnibox-action-row");
    } else if (item.kind == OmniboxItemKind::SearchSuggestion) {
        gtk_widget_add_css_class(row, "orion-omnibox-search-row");
    }

    GtkWidget* hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_start(hbox, 10);
    gtk_widget_set_margin_end(hbox, 10);
    gtk_widget_set_margin_top(hbox, item.subtitle.empty() ? 7 : 6);
    gtk_widget_set_margin_bottom(hbox, item.subtitle.empty() ? 7 : 6);
    gtk_widget_set_valign(hbox, GTK_ALIGN_CENTER);

    GtkWidget* icon = gtk_image_new_from_icon_name(icon_name_for_item(item.kind));
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 15);
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(icon, "orion-omnibox-icon");
    if (item.kind == OmniboxItemKind::Bookmark) {
        gtk_widget_add_css_class(icon, "orion-omnibox-icon-bookmark");
    }
    gtk_box_append(GTK_BOX(hbox), icon);

    GtkWidget* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(vbox, TRUE);
    gtk_widget_set_valign(vbox, GTK_ALIGN_CENTER);

    GtkWidget* title_label = gtk_label_new(item.title.c_str());
    gtk_label_set_xalign(GTK_LABEL(title_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(title_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_single_line_mode(GTK_LABEL(title_label), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(title_label), 1);
    gtk_widget_set_hexpand(title_label, TRUE);
    gtk_widget_add_css_class(title_label, "orion-omnibox-title");
    gtk_box_append(GTK_BOX(vbox), title_label);

    if (!item.subtitle.empty()) {
        GtkWidget* url_label = gtk_label_new(item.subtitle.c_str());
        gtk_label_set_xalign(GTK_LABEL(url_label), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(url_label), PANGO_ELLIPSIZE_END);
        gtk_label_set_single_line_mode(GTK_LABEL(url_label), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(url_label), 1);
        gtk_widget_set_hexpand(url_label, TRUE);
        gtk_widget_add_css_class(url_label, "orion-omnibox-url");
        gtk_box_append(GTK_BOX(vbox), url_label);
    }

    gtk_box_append(GTK_BOX(hbox), vbox);

    if (!item.badge.empty()) {
        GtkWidget* badge_label = gtk_label_new(item.badge.c_str());
        gtk_widget_set_valign(badge_label, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(badge_label, "orion-omnibox-badge");
        gtk_box_append(GTK_BOX(hbox), badge_label);
    }

    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), hbox);
    return row;
}

static std::string
get_search_engine_label_for_entry(OrionAddressEntry* self)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (root && ORION_IS_WINDOW(root)) {
        orion::ProfileId pid = orion_window_get_profile_id(ORION_WINDOW(root));
        if (pid != orion::ProfileId(0)) {
            auto& reg = profile_cache_registry();
            auto it = reg.find(pid.value);
            if (it != reg.end() && !it->second->default_search_engine_name.empty()) {
                return it->second->default_search_engine_name;
            }
        }
    }
    return "Web Search";
}

static void
rebuild_and_present_omnibox(OrionAddressEntry* self)
{
    if (!self->focus_within || !self->state || !self->omnibox_popover || !self->omnibox_list) {
        return;
    }

    std::string trimmed = trim_whitespace(self->state->raw_typed_text);
    if (trimmed.empty()) {
        omnibox_clear_rows(self);
        self->state->presented_items.clear();
        if (gtk_widget_get_visible(GTK_WIDGET(self->omnibox_popover))) {
            gtk_popover_popdown(self->omnibox_popover);
        }
        return;
    }

    std::vector<OmniboxSuggestion> items;
    items.reserve(kMaxTotalRows);
    std::unordered_set<std::string> seen_urls;

    // Row 0: Top Action Row (always clearly shows what Enter will execute)
    OmniboxSuggestion top_action;
    if (self->state->has_inline_completion && !self->state->inline_completed_url.empty()) {
        std::string display_target = clean_display_url(self->state->inline_completed_url);
        if (display_target.empty()) {
            display_target = self->state->inline_completed_text;
        }
        top_action.kind = OmniboxItemKind::ActionNavigate;
        top_action.title = "Go to " + display_target;
        top_action.url = self->state->inline_completed_url;
        top_action.subtitle = !self->state->inline_completed_title.empty()
            ? self->state->inline_completed_title
            : self->state->inline_completed_url;
        top_action.fill_text = self->state->inline_completed_text;
        top_action.badge = "Visit";
        seen_urls.insert(canonical_dedup_key(top_action.url));
    } else if (orion::is_probably_url(trimmed)) {
        orion::Uri parsed = orion::Uri::parse_user_input(trimmed.c_str());
        std::string nav_url = parsed.uri().empty() ? trimmed : parsed.uri();
        std::string display_target = clean_display_url(nav_url);
        if (display_target.empty()) {
            display_target = trimmed;
        }
        top_action.kind = OmniboxItemKind::ActionNavigate;
        top_action.title = "Go to " + display_target;
        top_action.url = nav_url;
        top_action.subtitle = nav_url;
        top_action.fill_text = trimmed;
        top_action.badge = "Visit";
        seen_urls.insert(canonical_dedup_key(nav_url));
    } else {
        top_action.kind = OmniboxItemKind::ActionSearch;
        top_action.title = "Search for \"" + trimmed + "\"";
        top_action.query = trimmed;
        top_action.subtitle = get_search_engine_label_for_entry(self);
        top_action.fill_text = trimmed;
        top_action.badge = "Search";
    }
    items.push_back(std::move(top_action));

    // Local Bookmarks + History rows
    size_t max_local = self->state->remote_suggestions.empty() ? kMaxLocalOnly : kMaxLocalWithRemote;
    size_t local_added = 0;
    for (const auto& cand : self->state->local_suggestions) {
        if (local_added >= max_local || items.size() >= kMaxTotalRows) break;
        std::string canon = canonical_dedup_key(cand.url);
        if (canon.empty() || !seen_urls.insert(canon).second) continue;
        items.push_back(cand);
        ++local_added;
    }

    // Live Search Suggestions rows
    std::string trimmed_lower = to_lower_ascii(trimmed);
    std::unordered_set<std::string> seen_queries;
    seen_queries.insert(trimmed_lower);
    size_t remote_added = 0;
    for (const auto& q : self->state->remote_suggestions) {
        if (remote_added >= kMaxRemoteSuggestions || items.size() >= kMaxTotalRows) break;
        std::string q_lower = to_lower_ascii(q);
        if (!seen_queries.insert(q_lower).second) continue;

        OmniboxSuggestion s;
        s.kind = OmniboxItemKind::SearchSuggestion;
        s.title = q;
        s.query = q;
        s.fill_text = q;
        items.push_back(std::move(s));
        ++remote_added;
    }

    omnibox_clear_rows(self);
    self->state->presented_items = std::move(items);

    for (const auto& item : self->state->presented_items) {
        gtk_list_box_append(self->omnibox_list, build_omnibox_row(item));
    }

    if (GtkListBoxRow* first = gtk_list_box_get_row_at_index(self->omnibox_list, 0)) {
        gtk_list_box_select_row(self->omnibox_list, first);
    }

    sync_popover_width(self);

    if (gtk_widget_get_native(GTK_WIDGET(self))) {
        if (!gtk_widget_get_visible(GTK_WIDGET(self->omnibox_popover))) {
            gtk_popover_popup(self->omnibox_popover);
            if (self->omnibox_glass_card) {
                cirrus_glass_card_animate_entrance(self->omnibox_glass_card);
            }
        } else {
            gtk_popover_present(self->omnibox_popover);
        }
    }
}

static void
append_remote_suggestions_preserving_selection(OrionAddressEntry* self)
{
    if (!self->focus_within || !self->state || !self->omnibox_list) return;

    std::unordered_set<std::string> seen_queries;
    seen_queries.insert(to_lower_ascii(trim_whitespace(self->state->raw_typed_text)));
    for (const auto& existing : self->state->presented_items) {
        if (existing.kind == OmniboxItemKind::SearchSuggestion ||
            existing.kind == OmniboxItemKind::ActionSearch) {
            seen_queries.insert(to_lower_ascii(existing.query));
        }
    }

    size_t remote_added = 0;
    for (const auto& q : self->state->remote_suggestions) {
        if (remote_added >= kMaxRemoteSuggestions || self->state->presented_items.size() >= kMaxTotalRows) {
            break;
        }
        std::string q_lower = to_lower_ascii(q);
        if (!seen_queries.insert(q_lower).second) continue;

        OmniboxSuggestion s;
        s.kind = OmniboxItemKind::SearchSuggestion;
        s.title = q;
        s.query = q;
        s.fill_text = q;
        gtk_list_box_append(self->omnibox_list, build_omnibox_row(s));
        self->state->presented_items.push_back(std::move(s));
        ++remote_added;
    }

    if (remote_added > 0 && self->omnibox_popover &&
        gtk_widget_get_visible(GTK_WIDGET(self->omnibox_popover))) {
        gtk_popover_present(self->omnibox_popover);
    }
}

static void
merge_local_suggestions(
    std::vector<OmniboxSuggestion>& target,
    std::vector<OmniboxSuggestion> incoming)
{
    std::unordered_map<std::string, size_t> index_by_canon;
    index_by_canon.reserve(target.size() + incoming.size());
    for (size_t i = 0; i < target.size(); ++i) {
        index_by_canon.emplace(canonical_dedup_key(target[i].url), i);
    }

    for (auto& item : incoming) {
        std::string canon = canonical_dedup_key(item.url);
        if (canon.empty()) continue;
        auto it = index_by_canon.find(canon);
        if (it == index_by_canon.end()) {
            index_by_canon.emplace(std::move(canon), target.size());
            target.push_back(std::move(item));
        } else {
            OmniboxSuggestion& existing = target[it->second];
            if (item.kind == OmniboxItemKind::Bookmark) {
                existing.kind = OmniboxItemKind::Bookmark;
                existing.badge = "Bookmark";
            }
            if (item.score > existing.score) {
                existing.score = item.score;
            }
            if (item.visited_at > existing.visited_at) {
                existing.visited_at = item.visited_at;
            }
        }
    }

    std::stable_sort(target.begin(), target.end(), [](const OmniboxSuggestion& a, const OmniboxSuggestion& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.visit_count != b.visit_count) return a.visit_count > b.visit_count;
        return a.visited_at > b.visited_at;
    });

    if (target.size() > 12) {
        target.resize(12);
    }
}

static void
omnibox_run_db_supplement_query(OrionAddressEntry* self, const std::string& query_text, uint64_t generation)
{
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !ORION_IS_WINDOW(root) || !global_core_api) return;
    orion::ProfileId profile_id = orion_window_get_profile_id(ORION_WINDOW(root));
    if (profile_id == orion::ProfileId(0)) return;

    struct PendingResults {
        std::vector<orion::BookmarkDto> bookmarks;
        std::vector<orion::HistoryEntryDto> history;
        bool bookmarks_done = false;
        bool history_done = false;
    };

    auto pending = std::make_shared<PendingResults>();
    orion::gtk::WeakRefWrapper entry_weak(self);

    auto finish_if_ready = [entry_weak, pending, query_text, generation]() {
        if (!pending->bookmarks_done || !pending->history_done) return;
        auto strong = entry_weak.lock();
        if (!strong) return;
        OrionAddressEntry* entry = ORION_ADDRESS_ENTRY(strong.get());
        if (!entry->state || entry->state->generation != generation || !entry->focus_within) return;

        std::string query_lower = to_lower_ascii(query_text);
        std::vector<std::string_view> tokens = split_tokens(query_lower);
        int64_t now_sec = static_cast<int64_t>(std::time(nullptr));

        std::vector<OmniboxSuggestion> db_items;
        std::unordered_set<std::string> seen_canon;

        for (const auto& bm : pending->bookmarks) {
            if (bm.address.empty() || is_internal_newtab_uri(bm.address)) continue;
            std::string canon = canonical_dedup_key(bm.address);
            if (canon.empty() || !seen_canon.insert(canon).second) continue;

            std::string clean = strip_scheme_and_www(bm.address);
            std::string clean_lower = to_lower_ascii(clean);
            std::string host_lower = extract_host_lower(clean);
            std::string title_lower = to_lower_ascii(bm.name);
            std::string url_lower = to_lower_ascii(bm.address);

            int score = score_candidate(
                query_lower, tokens, title_lower, clean_lower, host_lower, url_lower,
                true, 2, 0, now_sec);
            if (score <= 0) continue;

            OmniboxSuggestion s;
            s.kind = OmniboxItemKind::Bookmark;
            s.title = bm.name.empty() ? clean : bm.name;
            s.subtitle = std::move(clean);
            s.url = bm.address;
            s.fill_text = bm.address;
            s.badge = "Bookmark";
            s.score = score;
            s.visit_count = 2;
            db_items.push_back(std::move(s));
        }

        for (const auto& h : pending->history) {
            if (h.address.empty() || is_internal_newtab_uri(h.address)) continue;
            std::string canon = canonical_dedup_key(h.address);
            if (canon.empty() || !seen_canon.insert(canon).second) continue;

            std::string clean = strip_scheme_and_www(h.address);
            std::string clean_lower = to_lower_ascii(clean);
            std::string host_lower = extract_host_lower(clean);
            std::string title_lower = to_lower_ascii(h.website);
            std::string url_lower = to_lower_ascii(h.address);

            int score = score_candidate(
                query_lower, tokens, title_lower, clean_lower, host_lower, url_lower,
                false, 1, h.visited_at.value, now_sec);
            if (score <= 0) continue;

            OmniboxSuggestion s;
            s.kind = OmniboxItemKind::History;
            s.title = h.website.empty() ? clean : h.website;
            s.subtitle = std::move(clean);
            s.url = h.address;
            s.fill_text = h.address;
            s.score = score;
            s.visit_count = 1;
            s.visited_at = h.visited_at.value;
            db_items.push_back(std::move(s));
        }

        if (db_items.empty()) return;

        merge_local_suggestions(entry->state->local_suggestions, std::move(db_items));
        if (!entry->state->user_navigated_dropdown) {
            rebuild_and_present_omnibox(entry);
        }
    };

    orion::GetBookmarksByQuery bm_query{
        .profile_id = profile_id,
        .search_filter = query_text,
    };
    global_core_api->get_bookmarks_by_query(bm_query, [pending, finish_if_ready](orion::GetBookmarksReply reply) {
        if (!reply.err) {
            pending->bookmarks = std::move(reply.bookmarks);
        }
        pending->bookmarks_done = true;
        finish_if_ready();
    });

    orion::GetHistoryEntryIdsQuery hist_query{
        .profile_id = profile_id,
        .visited_after = orion::UnixTimeUtc64(0),
        .visited_before = orion::UnixTimeUtc64(std::numeric_limits<int64_t>::max()),
        .search_filter = query_text,
    };
    global_core_api->get_history_entry_ids(hist_query, [pending, finish_if_ready](orion::GetHistoryEntryIdsReply reply) {
        if (reply.err || reply.ids.empty()) {
            pending->history_done = true;
            finish_if_ready();
            return;
        }

        constexpr size_t kMaxFetchIds = 64;
        std::vector<orion::HistoryEntryId> limited_ids = std::move(reply.ids);
        if (limited_ids.size() > kMaxFetchIds) {
            limited_ids.resize(kMaxFetchIds);
        }

        global_core_api->get_history_entries(limited_ids, [pending, finish_if_ready](orion::GetHistoryEntriesReply entries_reply) {
            if (!entries_reply.err) {
                pending->history = std::move(entries_reply.entries);
            }
            pending->history_done = true;
            finish_if_ready();
        });
    });
}

// ---------------------------------------------------------------------------
// Async Live Search Suggestions (libsoup-3.0 + GCancellable + 1.5s timeout)
// ---------------------------------------------------------------------------
struct SuggestRequestCtx {
    orion::gtk::WeakRefWrapper entry_weak;
    SoupMessage* msg = nullptr;
    GCancellable* cancellable = nullptr;
    uint64_t generation = 0;

    SuggestRequestCtx(OrionAddressEntry* entry, SoupMessage* m, GCancellable* c, uint64_t gen)
        : entry_weak(entry), msg(m), cancellable(c), generation(gen) {}

    ~SuggestRequestCtx()
    {
        g_clear_object(&msg);
        g_clear_object(&cancellable);
    }
};

static void
on_suggest_http_finished(GObject* source, GAsyncResult* res, gpointer user_data)
{
    std::unique_ptr<SuggestRequestCtx> ctx(static_cast<SuggestRequestCtx*>(user_data));

    GError* err = nullptr;
    GBytes* body = soup_session_send_and_read_finish(SOUP_SESSION(source), res, &err);
    if (err) {
        // Fail silently when offline, timed out, or cancelled
        g_clear_error(&err);
        return;
    }
    if (!body) {
        return;
    }

    auto bytes_guard = std::unique_ptr<GBytes, decltype(&g_bytes_unref)>(body, &g_bytes_unref);

    auto strong = ctx->entry_weak.lock();
    if (!strong) return;
    OrionAddressEntry* entry = ORION_ADDRESS_ENTRY(strong.get());
    if (!entry->state || !entry->focus_within || entry->state->generation != ctx->generation) {
        return;
    }

    if (entry->state->suggest_cancellable == ctx->cancellable) {
        g_clear_handle_id(&entry->state->suggest_timeout_source_id, g_source_remove);
        g_clear_object(&entry->state->suggest_cancellable);
    }

    if (soup_message_get_status(ctx->msg) != SOUP_STATUS_OK) {
        return;
    }

    gsize len = 0;
    const char* raw_data = static_cast<const char*>(g_bytes_get_data(body, &len));
    if (!raw_data || len == 0) {
        return;
    }

    std::vector<std::string> parsed = parse_firefox_suggest_json(std::string_view(raw_data, len));
    if (parsed.empty()) {
        return;
    }

    entry->state->remote_suggestions = std::move(parsed);
    if (entry->state->user_navigated_dropdown) {
        append_remote_suggestions_preserving_selection(entry);
    } else {
        rebuild_and_present_omnibox(entry);
    }
}

static void
start_live_suggest_request(OrionAddressEntry* self, const std::string& query_text, uint64_t generation)
{
    if (!self->state || !self->focus_within || self->state->generation != generation) {
        return;
    }
    if (should_skip_live_suggest(query_text)) {
        return;
    }

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (root && ORION_IS_WINDOW(root)) {
        if (orion_window_get_private_mode(ORION_WINDOW(root)) == orion::PrivateMode::yes) {
            return;
        }
    }

    cancel_live_suggest(self->state);

    if (!self->state->soup_session) {
        self->state->soup_session = soup_session_new();
        soup_session_set_timeout(self->state->soup_session, 2);
        soup_session_set_user_agent(self->state->soup_session, "Mozilla/5.0 (X11; Linux) Orion/0.6");
    }

    gchar* escaped = g_uri_escape_string(query_text.c_str(), nullptr, TRUE);
    if (!escaped) {
        return;
    }
    std::string url = std::string(kGoogleSuggestPrefix) + escaped;
    g_free(escaped);

    SoupMessage* msg = soup_message_new("GET", url.c_str());
    if (!msg) {
        return;
    }

    GCancellable* cancellable = g_cancellable_new();
    self->state->suggest_cancellable = G_CANCELLABLE(g_object_ref(cancellable));

    // Exact 1.5s timeout guard
    struct TimeoutData {
        orion::gtk::WeakRefWrapper entry_weak;
        GCancellable* cancellable;
    };
    auto* timeout_data = new TimeoutData{
        orion::gtk::WeakRefWrapper(self),
        G_CANCELLABLE(g_object_ref(cancellable)),
    };
    self->state->suggest_timeout_source_id = g_timeout_add_full(
        G_PRIORITY_DEFAULT,
        kLiveSuggestTimeoutMs,
        [](gpointer user_data) -> gboolean {
            auto* td = static_cast<TimeoutData*>(user_data);
            g_cancellable_cancel(td->cancellable);
            if (auto strong = td->entry_weak.lock()) {
                OrionAddressEntry* entry = ORION_ADDRESS_ENTRY(strong.get());
                if (entry->state && entry->state->suggest_cancellable == td->cancellable) {
                    entry->state->suggest_timeout_source_id = 0;
                    g_clear_object(&entry->state->suggest_cancellable);
                }
            }
            return G_SOURCE_REMOVE;
        },
        timeout_data,
        [](gpointer user_data) {
            auto* td = static_cast<TimeoutData*>(user_data);
            g_clear_object(&td->cancellable);
            delete td;
        });

    auto* ctx = new SuggestRequestCtx(self, msg, cancellable, generation);
    soup_session_send_and_read_async(
        self->state->soup_session,
        msg,
        G_PRIORITY_DEFAULT,
        cancellable,
        on_suggest_http_finished,
        ctx);
}

static void
on_omnibox_row_activated(GtkListBox* /*box*/, GtkListBoxRow* row, OrionAddressEntry* self)
{
    if (!row || !self->state) return;
    int idx = gtk_list_box_row_get_index(row);
    if (idx < 0 || static_cast<size_t>(idx) >= self->state->presented_items.size()) return;

    OmniboxSuggestion chosen = self->state->presented_items[static_cast<size_t>(idx)];
    execute_omnibox_item(self, chosen);
}

static gboolean
on_key_pressed(
    GtkEventControllerKey* /*controller*/,
    guint keyval,
    guint /*keycode*/,
    GdkModifierType state,
    OrionAddressEntry* self)
{
    if (!self->state) return GDK_EVENT_PROPAGATE;

    bool ctrl = (state & GDK_CONTROL_MASK) != 0;
    bool alt = (state & GDK_ALT_MASK) != 0;
    bool shift = (state & GDK_SHIFT_MASK) != 0;

    // Never inline-autocomplete on Backspace, Delete, Cut, Paste, Undo, or readline kills
    bool is_delete_or_non_forward =
        keyval == GDK_KEY_BackSpace ||
        keyval == GDK_KEY_Delete ||
        keyval == GDK_KEY_KP_Delete ||
        (ctrl && (keyval == GDK_KEY_x || keyval == GDK_KEY_X ||
                  keyval == GDK_KEY_v || keyval == GDK_KEY_V ||
                  keyval == GDK_KEY_z || keyval == GDK_KEY_Z ||
                  keyval == GDK_KEY_w || keyval == GDK_KEY_W ||
                  keyval == GDK_KEY_u || keyval == GDK_KEY_U ||
                  keyval == GDK_KEY_k || keyval == GDK_KEY_K));

    if (is_delete_or_non_forward) {
        self->state->suppress_inline_next_change = true;
        g_clear_handle_id(&self->state->inline_idle_source_id, g_source_remove);
    } else if (!is_modifier_key(keyval)) {
        self->state->suppress_inline_next_change = false;
    }

    // Accepting inline completion via Right/End arrow
    if ((keyval == GDK_KEY_Right || keyval == GDK_KEY_End) && !shift && !ctrl && !alt &&
        self->state->has_inline_completion) {
        self->state->has_inline_completion = false;
        self->state->raw_typed_text = self->state->inline_completed_text;
        self->state->last_typed_text = self->state->inline_completed_text;
        self->state->active_display_text = self->state->inline_completed_text;
    }

    bool popover_open = self->omnibox_popover &&
                        gtk_widget_get_visible(GTK_WIDGET(self->omnibox_popover)) &&
                        !self->state->presented_items.empty();

    if (keyval == GDK_KEY_Escape) {
        g_clear_handle_id(&self->state->inline_idle_source_id, g_source_remove);
        if (popover_open) {
            bool was_navigating = self->state->user_navigated_dropdown;
            bool had_inline = self->state->has_inline_completion;
            std::string restore_raw = self->state->raw_typed_text;
            orion_address_entry_popdown(self);
            if (was_navigating || had_inline) {
                self->state->has_inline_completion = false;
                self->state->active_display_text = restore_raw;
                set_entry_text_silently(self, restore_raw);
                gtk_editable_set_position(GTK_EDITABLE(self), -1);
            }
            return GDK_EVENT_STOP;
        }

        GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
        if (root && ORION_IS_WINDOW(root)) {
            OrionWindow* win = ORION_WINDOW(root);
            clear_pending_navigation(self);
            self->state->user_is_editing = false;
            self->state->has_inline_completion = false;
            self->state->restored_full_url_on_focus = false;
            set_entry_text_silently(self, unfocused_uri_for_window(win));
            focus_active_webpage(win);
            return GDK_EVENT_STOP;
        }
        return GDK_EVENT_PROPAGATE;
    }

    bool nav_down =
        (!ctrl && !alt && !shift && (keyval == GDK_KEY_Down || keyval == GDK_KEY_KP_Down)) ||
        (ctrl && !alt && !shift && (keyval == GDK_KEY_n || keyval == GDK_KEY_N)) ||
        (!ctrl && !alt && !shift && keyval == GDK_KEY_Tab);

    bool nav_up =
        (!ctrl && !alt && !shift && (keyval == GDK_KEY_Up || keyval == GDK_KEY_KP_Up)) ||
        (ctrl && !alt && !shift && (keyval == GDK_KEY_p || keyval == GDK_KEY_P)) ||
        (!ctrl && !alt && (keyval == GDK_KEY_ISO_Left_Tab || (shift && keyval == GDK_KEY_Tab)));

    if (popover_open && (nav_down || nav_up)) {
        g_clear_handle_id(&self->state->inline_idle_source_id, g_source_remove);

        int count = static_cast<int>(self->state->presented_items.size());
        GtkListBoxRow* selected = gtk_list_box_get_selected_row(self->omnibox_list);
        int cur = selected ? gtk_list_box_row_get_index(selected) : 0;
        int next = cur;
        if (nav_down) {
            next = (cur + 1 >= count) ? 0 : cur + 1;
        } else {
            next = (cur <= 0) ? count - 1 : cur - 1;
        }

        if (GtkListBoxRow* target = gtk_list_box_get_row_at_index(self->omnibox_list, next)) {
            gtk_list_box_select_row(self->omnibox_list, target);
            self->state->user_navigated_dropdown = (next != 0);

            if (next == 0) {
                set_entry_text_silently(self, self->state->active_display_text);
                if (self->state->has_inline_completion) {
                    int prefix_chars = static_cast<int>(
                        g_utf8_strlen(self->state->raw_typed_text.c_str(), -1));
                    gtk_editable_select_region(GTK_EDITABLE(self), prefix_chars, -1);
                } else {
                    gtk_editable_set_position(GTK_EDITABLE(self), -1);
                }
            } else {
                const auto& chosen = self->state->presented_items[static_cast<size_t>(next)];
                set_entry_text_silently(self, chosen.fill_text);
                gtk_editable_set_position(GTK_EDITABLE(self), -1);
            }
        }
        return GDK_EVENT_STOP;
    }

    if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
        // Chrome Ctrl+Enter: wrap bare word in https://www.<word>.com/ (combine with Alt for new tab)
        if (ctrl) {
            std::string raw_text = self->state->has_inline_completion && !self->state->raw_typed_text.empty()
                ? self->state->raw_typed_text
                : std::string(gtk_editable_get_text(GTK_EDITABLE(self)) ? gtk_editable_get_text(GTK_EDITABLE(self)) : "");
            std::string ctrl_url = build_ctrl_enter_url(raw_text);
            if (!ctrl_url.empty()) {
                navigate_to_uri_and_unfocus(self, ctrl_url, alt);
                return GDK_EVENT_STOP;
            }
        }

        // Chrome Alt+Enter: open selected omnibox item or current entry in a new active tab
        if (alt) {
            if (popover_open) {
                GtkListBoxRow* selected = gtk_list_box_get_selected_row(self->omnibox_list);
                int idx = selected ? gtk_list_box_row_get_index(selected) : 0;
                if (idx >= 0 && static_cast<size_t>(idx) < self->state->presented_items.size()) {
                    OmniboxSuggestion chosen = self->state->presented_items[static_cast<size_t>(idx)];
                    execute_omnibox_item(self, chosen, true);
                    return GDK_EVENT_STOP;
                }
            }
            if (self->state->has_inline_completion && !self->state->inline_completed_url.empty()) {
                navigate_to_uri_and_unfocus(self, self->state->inline_completed_url, true);
                return GDK_EVENT_STOP;
            }
            const gchar* raw = gtk_editable_get_text(GTK_EDITABLE(self));
            std::string user_input = trim_whitespace(raw ? raw : "");
            if (!user_input.empty()) {
                if (orion::is_probably_url(user_input)) {
                    navigate_to_uri_and_unfocus(self, user_input, true);
                } else {
                    execute_search_and_unfocus(self, user_input, true);
                }
                return GDK_EVENT_STOP;
            }
        }

        if (popover_open && !ctrl && !alt) {
            GtkListBoxRow* selected = gtk_list_box_get_selected_row(self->omnibox_list);
            int idx = selected ? gtk_list_box_row_get_index(selected) : 0;
            if (idx >= 0 && static_cast<size_t>(idx) < self->state->presented_items.size()) {
                OmniboxSuggestion chosen = self->state->presented_items[static_cast<size_t>(idx)];
                execute_omnibox_item(self, chosen, false);
                return GDK_EVENT_STOP;
            }
        }
    }

    return GDK_EVENT_PROPAGATE;
}

static void
restore_full_url_for_focus(OrionAddressEntry* self)
{
    if (!self->state) return;
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !ORION_IS_WINDOW(root)) return;

    OrionWindow* win = ORION_WINDOW(root);
    std::string full_url = full_uri_for_window(win);
    if (self->state->has_pending_navigation &&
        pending_navigation_matches_current_tab(self, win) &&
        (full_url.empty() || full_url == self->state->pending_navigation_base_uri)) {
        full_url = self->state->pending_navigation_full;
    }
    set_entry_text_silently(self, full_url);
    self->state->restored_full_url_on_focus = true;
    self->state->user_is_editing = false;
    self->state->has_inline_completion = false;
    self->state->last_typed_text = full_url;
    self->state->raw_typed_text.clear();
    self->state->active_display_text = full_url;
}

static gboolean
on_legacy_pointer_event(
    GtkEventControllerLegacy* /*controller*/,
    GdkEvent* event,
    OrionAddressEntry* self)
{
    if (!self->state || !event) return FALSE;

    const GdkEventType type = gdk_event_get_event_type(event);
    if (type == GDK_BUTTON_PRESS) {
        if (gdk_button_event_get_button(event) != GDK_BUTTON_PRIMARY) {
            return FALSE;
        }
        double x = 0.0, y = 0.0;
        gdk_event_get_position(event, &x, &y);
        self->state->pointer_pressed_inside = true;
        self->state->pointer_dragged = false;
        self->state->press_x = x;
        self->state->press_y = y;

        if (!self->focus_within) {
            // Left-align & restore full URL BEFORE GtkText computes click/drag coordinates
            gtk_editable_set_alignment(GTK_EDITABLE(self), 0.0f);
            restore_full_url_for_focus(self);
            self->state->select_all_on_release = true;
        } else {
            self->state->select_all_on_release = false;
        }
        return FALSE;
    }

    if (type == GDK_MOTION_NOTIFY && self->state->pointer_pressed_inside) {
        double x = 0.0, y = 0.0;
        gdk_event_get_position(event, &x, &y);
        const double dx = x - self->state->press_x;
        const double dy = y - self->state->press_y;
        if ((dx * dx + dy * dy) > 25.0) {
            self->state->pointer_dragged = true;
        }
        return FALSE;
    }

    if (type == GDK_BUTTON_RELEASE) {
        if (gdk_button_event_get_button(event) != GDK_BUTTON_PRIMARY) {
            return FALSE;
        }
        double x = 0.0, y = 0.0;
        gdk_event_get_position(event, &x, &y);
        const double dx = x - self->state->press_x;
        const double dy = y - self->state->press_y;
        bool should_select = self->state->select_all_on_release &&
                             !self->state->pointer_dragged &&
                             ((dx * dx + dy * dy) <= 25.0);

        self->state->pointer_pressed_inside = false;
        self->state->select_all_on_release = false;

        if (should_select && gtk_entry_get_text_length(GTK_ENTRY(self)) > 0) {
            g_idle_add_once([](gpointer data) {
                OrionAddressEntry* entry = ORION_ADDRESS_ENTRY(data);
                if (entry->focus_within && gtk_entry_get_text_length(GTK_ENTRY(entry)) > 0) {
                    gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
                }
                g_object_unref(entry);
            }, g_object_ref(self));
        }
        return FALSE;
    }

    return FALSE;
}

static void
queue_titlebar_glass_redraw(OrionAddressEntry* self)
{
    for (GtkWidget* p = gtk_widget_get_parent(GTK_WIDGET(self)); p != nullptr; p = gtk_widget_get_parent(p)) {
        const char* name = gtk_widget_get_name(p);
        if (name && std::strcmp(name, "header-bar-box") == 0) {
            gtk_widget_queue_draw(p);
            return;
        }
    }
}

static void
select_all_when_focused(gpointer data)
{
    OrionAddressEntry* self = ORION_ADDRESS_ENTRY(data);
    if (self->focus_within && gtk_entry_get_text_length(GTK_ENTRY(self)) > 0) {
        gtk_editable_select_region(GTK_EDITABLE(self), 0, -1);
    }
    queue_titlebar_glass_redraw(self);
    g_object_unref(self);
}

static void
on_focus_enter(GtkEventControllerFocus* /*controller*/, OrionAddressEntry* self)
{
    self->focus_within = true;
    gtk_editable_set_alignment(GTK_EDITABLE(self), 0.0f);
    queue_titlebar_glass_redraw(self);

    // Warm/refresh in-memory prefix cache asynchronously if stale
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (root && ORION_IS_WINDOW(root)) {
        refresh_profile_cache_async(orion_window_get_profile_id(ORION_WINDOW(root)), false);
    }

    if (self->state && !self->state->restored_full_url_on_focus) {
        restore_full_url_for_focus(self);
    }

    // If focus was entered via keyboard (Ctrl+L, New Tab, etc.) rather than a pointer click,
    // immediately select all text so Ctrl+C copies the full URL and typing replaces it cleanly.
    if (!self->state || !self->state->pointer_pressed_inside) {
        g_idle_add_once(select_all_when_focused, g_object_ref(self));
    }
}

static void
on_focus_leave(GtkEventControllerFocus* /*controller*/, OrionAddressEntry* self)
{
    self->focus_within = false;
    gtk_editable_set_alignment(GTK_EDITABLE(self), 0.5f);
    queue_titlebar_glass_redraw(self);
    if (self->state) {
        self->state->pointer_pressed_inside = false;
        self->state->select_all_on_release = false;
        self->state->user_is_editing = false;
        self->state->has_inline_completion = false;
        self->state->restored_full_url_on_focus = false;
        self->state->last_typed_text.clear();
    }

    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (root && ORION_IS_WINDOW(root)) {
        OrionWindow* win = ORION_WINDOW(root);
        if (self->state && self->state->has_pending_navigation &&
            pending_navigation_matches_current_tab(self, win)) {
            std::string current_full = full_uri_for_window(win);
            if (current_full.empty() || current_full == self->state->pending_navigation_base_uri) {
                set_entry_text_silently(self, self->state->pending_navigation_display);
            } else {
                clear_pending_navigation(self);
                set_entry_text_silently(self, clean_display_url(current_full));
            }
        } else {
            clear_pending_navigation(self);
            set_entry_text_silently(self, unfocused_uri_for_window(win));
        }
    }

    orion_address_entry_popdown(self);
}

static void
on_changed(OrionAddressEntry* self, gpointer /*user_data*/)
{
    if (!self->state || self->state->suppress_on_changed) return;

    const gchar* raw = gtk_editable_get_text(GTK_EDITABLE(self));
    std::string text = raw ? raw : "";
    std::string trimmed = trim_whitespace(text);

    self->state->generation++;
    uint64_t gen = self->state->generation;
    self->state->user_is_editing = true;
    self->state->user_navigated_dropdown = false;
    self->state->has_inline_completion = false;
    self->state->inline_completed_text.clear();
    self->state->inline_completed_url.clear();
    self->state->inline_completed_title.clear();
    self->state->remote_suggestions.clear();

    g_clear_handle_id(&self->state->db_debounce_source_id, g_source_remove);
    g_clear_handle_id(&self->state->inline_idle_source_id, g_source_remove);
    cancel_live_suggest(self->state);

    if (!self->focus_within || trimmed.empty()) {
        self->state->last_typed_text = text;
        self->state->raw_typed_text = text;
        self->state->active_display_text = text;
        self->state->local_suggestions.clear();
        self->state->presented_items.clear();
        if (self->omnibox_popover && gtk_widget_get_visible(GTK_WIDGET(self->omnibox_popover))) {
            gtk_popover_popdown(self->omnibox_popover);
        }
        return;
    }

    // Determine whether this change is a forward single-step character insertion at end of entry
    int cursor_pos = gtk_editable_get_position(GTK_EDITABLE(self));
    glong text_char_len = g_utf8_strlen(text.c_str(), -1);
    glong prev_char_len = g_utf8_strlen(self->state->last_typed_text.c_str(), -1);

    // Note: in GTK4, inside the "changed" signal fired from insert_text, cursor_pos can still
    // be at the pre-insert position (text_char_len - 1) OR already at text_char_len.
    bool cursor_at_end = (cursor_pos >= text_char_len - 1) && (cursor_pos <= text_char_len);
    bool forward_step = !self->state->suppress_inline_next_change &&
                        text_char_len > prev_char_len &&
                        (text_char_len - prev_char_len) <= 2 &&
                        cursor_at_end;

    self->state->suppress_inline_next_change = false;
    self->state->last_typed_text = text;
    self->state->raw_typed_text = text;
    self->state->active_display_text = text;

    // Fetch profile cache for instant 0ms inline autocomplete + local ranking
    std::shared_ptr<ProfileOmniboxCache> cache;
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (root && ORION_IS_WINDOW(root)) {
        orion::ProfileId profile_id = orion_window_get_profile_id(ORION_WINDOW(root));
        if (profile_id != orion::ProfileId(0)) {
            cache = get_or_create_profile_cache(profile_id);
            if (!cache->loaded && !cache->loading) {
                refresh_profile_cache_async(profile_id, false);
            }
        }
    }

    // 1. Chrome-style inline ghost autocomplete (forward typing at end ONLY)
    if (forward_step && cache && !contains_whitespace(text)) {
        InlineCompletionMatch match = find_inline_completion(cache.get(), text);
        if (match.found && match.completed_text.size() > text.size()) {
            self->state->has_inline_completion = true;
            self->state->inline_completed_text = match.completed_text;
            self->state->inline_completed_url = match.navigate_url;
            self->state->inline_completed_title = match.title;
            self->state->active_display_text = match.completed_text;

            struct InlineApplyData {
                orion::gtk::WeakRefWrapper entry_weak;
                std::string typed;
                std::string completed;
                int prefix_chars;
                uint64_t generation;
            };
            auto* apply_data = new InlineApplyData{
                orion::gtk::WeakRefWrapper(self),
                text,
                match.completed_text,
                static_cast<int>(text_char_len),
                gen,
            };

            // Apply at G_PRIORITY_HIGH so it runs immediately after GtkText finishes its
            // internal insert_text cursor update, before the next key event or frame paint.
            self->state->inline_idle_source_id = g_idle_add_full(
                G_PRIORITY_HIGH,
                [](gpointer user_data) -> gboolean {
                    auto* d = static_cast<InlineApplyData*>(user_data);
                    if (auto strong = d->entry_weak.lock()) {
                        OrionAddressEntry* entry = ORION_ADDRESS_ENTRY(strong.get());
                        if (entry->state) {
                            entry->state->inline_idle_source_id = 0;
                            if (entry->focus_within &&
                                entry->state->generation == d->generation &&
                                entry->state->has_inline_completion &&
                                !entry->state->user_navigated_dropdown) {
                                const gchar* cur = gtk_editable_get_text(GTK_EDITABLE(entry));
                                if (cur && d->typed == cur) {
                                    set_entry_text_silently(entry, d->completed);
                                    gtk_editable_select_region(GTK_EDITABLE(entry), d->prefix_chars, -1);
                                }
                            }
                        }
                    }
                    return G_SOURCE_REMOVE;
                },
                apply_data,
                [](gpointer user_data) {
                    delete static_cast<InlineApplyData*>(user_data);
                });
        }
    }

    // 2. Instant 0ms local suggestions from in-memory cache + immediate dropdown update
    self->state->local_suggestions = query_local_cache_suggestions(cache.get(), trimmed);
    rebuild_and_present_omnibox(self);

    // 3. Debounced DB supplement (covers full DB even while cache is warming or >8000 entries)
    struct QueryTimerData {
        orion::gtk::WeakRefWrapper entry_weak;
        std::string query;
        uint64_t generation;
    };

    auto* db_data = new QueryTimerData{
        orion::gtk::WeakRefWrapper(self),
        trimmed,
        gen,
    };
    self->state->db_debounce_source_id = g_timeout_add_full(
        G_PRIORITY_DEFAULT,
        kDbSupplementDebounceMs,
        [](gpointer user_data) -> gboolean {
            auto* d = static_cast<QueryTimerData*>(user_data);
            if (auto strong = d->entry_weak.lock()) {
                OrionAddressEntry* entry = ORION_ADDRESS_ENTRY(strong.get());
                if (entry->state) {
                    entry->state->db_debounce_source_id = 0;
                    if (entry->focus_within && entry->state->generation == d->generation) {
                        omnibox_run_db_supplement_query(entry, d->query, d->generation);
                    }
                }
            }
            return G_SOURCE_REMOVE;
        },
        db_data,
        [](gpointer user_data) {
            delete static_cast<QueryTimerData*>(user_data);
        });

    // 4. 150ms debounced async live search suggestions (libsoup-3.0 + GCancellable)
    if (!should_skip_live_suggest(trimmed)) {
        auto* suggest_data = new QueryTimerData{
            orion::gtk::WeakRefWrapper(self),
            trimmed,
            gen,
        };
        self->state->suggest_debounce_source_id = g_timeout_add_full(
            G_PRIORITY_DEFAULT,
            kLiveSuggestDebounceMs,
            [](gpointer user_data) -> gboolean {
                auto* d = static_cast<QueryTimerData*>(user_data);
                if (auto strong = d->entry_weak.lock()) {
                    OrionAddressEntry* entry = ORION_ADDRESS_ENTRY(strong.get());
                    if (entry->state) {
                        entry->state->suggest_debounce_source_id = 0;
                        if (entry->focus_within && entry->state->generation == d->generation) {
                            start_live_suggest_request(entry, d->query, d->generation);
                        }
                    }
                }
                return G_SOURCE_REMOVE;
            },
            suggest_data,
            [](gpointer user_data) {
                delete static_cast<QueryTimerData*>(user_data);
            });
    }
}

static void
on_activate(OrionAddressEntry* self, gpointer /*user_data*/)
{
    if (self->state && self->state->has_inline_completion && !self->state->inline_completed_url.empty()) {
        std::string target = self->state->inline_completed_url;
        navigate_to_uri_and_unfocus(self, target);
        return;
    }

    const gchar* raw = gtk_editable_get_text(GTK_EDITABLE(self));
    std::string user_input = trim_whitespace(raw ? raw : "");
    if (user_input.empty()) {
        return;
    }

    orion::log_debug("orion_address_entry: on_activate: is_probably_url=%d user_input=%s",
        orion::is_probably_url(user_input), user_input.c_str());

    if (orion::is_probably_url(user_input)) {
        navigate_to_uri_and_unfocus(self, user_input);
        return;
    }

    execute_search_and_unfocus(self, user_input);
}

OrionAddressEntry*
orion_address_entry_new(void)
{
    return ORION_ADDRESS_ENTRY(g_object_new(ORION_ADDRESS_ENTRY_TYPE, NULL));
}

void
orion_address_entry_focus_and_select(OrionAddressEntry* self)
{
    g_return_if_fail(ORION_IS_ADDRESS_ENTRY(self));
    if (self->state) {
        self->state->pointer_pressed_inside = false;
        self->state->select_all_on_release = false;
        if (!self->focus_within || !self->state->user_is_editing) {
            restore_full_url_for_focus(self);
        }
    }
    gtk_widget_grab_focus(GTK_WIDGET(self));
    if (gtk_entry_get_text_length(GTK_ENTRY(self)) > 0) {
        gtk_editable_select_region(GTK_EDITABLE(self), 0, -1);
    }
}

void
orion_address_entry_refresh_cache(OrionAddressEntry* self)
{
    g_return_if_fail(ORION_IS_ADDRESS_ENTRY(self));
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (root && ORION_IS_WINDOW(root)) {
        refresh_profile_cache_async(orion_window_get_profile_id(ORION_WINDOW(root)), true);
    }
}

static void
unregister_profile_observers(OmniboxState* state)
{
    if (!state || !global_core_api) return;
    if (state->history_observer_id.value != 0) {
        global_core_api->history_entries_change().clear_observer(&state->history_observer_id);
    }
    if (state->bookmarks_observer_id.value != 0) {
        global_core_api->bookmarks_change().clear_observer(&state->bookmarks_observer_id);
    }
    state->observed_profile_id = orion::ProfileId(0);
}

static void
orion_address_entry_dispose(GObject* object)
{
    OrionAddressEntry* self = ORION_ADDRESS_ENTRY(object);

    if (self->state) {
        g_clear_handle_id(&self->state->db_debounce_source_id, g_source_remove);
        g_clear_handle_id(&self->state->inline_idle_source_id, g_source_remove);
        cancel_live_suggest(self->state);
        if (self->state->soup_session) {
            soup_session_abort(self->state->soup_session);
            g_clear_object(&self->state->soup_session);
        }
        if (self->state->pending_tab_ref_inited) {
            g_weak_ref_clear(&self->state->pending_tab_content);
            self->state->pending_tab_ref_inited = false;
        }
        unregister_profile_observers(self->state);
        delete self->state;
        self->state = nullptr;
    }

    g_clear_pointer(&self->search_completion_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->search_popover, orion::gtk::widget_unparent_wrapper);
    g_clear_pointer(&self->omnibox_popover, orion::gtk::widget_unparent_wrapper);
    self->omnibox_glass_card = nullptr;
    self->omnibox_clamp = nullptr;
    self->omnibox_list = nullptr;

    G_OBJECT_CLASS(orion_address_entry_parent_class)->dispose(object);
}

static void
on_main_window_primary_pressed(MainWindow* win, gdouble x, gdouble y, OrionAddressEntry* entry)
{
    graphene_point_t win_point = {.x = static_cast<float>(x), .y = static_cast<float>(y)}, entry_point{};
    if (gtk_widget_compute_point(GTK_WIDGET(win), GTK_WIDGET(entry), &win_point, &entry_point)) {
        bool in_entry = gtk_widget_contains(GTK_WIDGET(entry), entry_point.x, entry_point.y);
        bool in_popover = false;
        if (entry->omnibox_popover && gtk_widget_get_visible(GTK_WIDGET(entry->omnibox_popover))) {
            graphene_point_t pop_point{};
            if (gtk_widget_compute_point(GTK_WIDGET(win), GTK_WIDGET(entry->omnibox_popover), &win_point, &pop_point)) {
                in_popover = gtk_widget_contains(GTK_WIDGET(entry->omnibox_popover), pop_point.x, pop_point.y);
            }
        }
        if (!in_entry && !in_popover) {
            orion_address_entry_popdown(entry);
        }
    }
}

static void
on_main_window_notify_active(MainWindow* win, GParamSpec* /*pspec*/, OrionAddressEntry* entry)
{
    if (!gtk_window_is_active(GTK_WINDOW(win))) {
        orion_address_entry_popdown(entry);
    }
}

static void
setup_profile_cache_and_observers(OrionAddressEntry* self, orion::ProfileId profile_id)
{
    if (!self->state || !global_core_api || profile_id == orion::ProfileId(0)) {
        return;
    }

    refresh_profile_cache_async(profile_id, false);

    if (self->state->observed_profile_id == profile_id) {
        return;
    }

    unregister_profile_observers(self->state);
    self->state->observed_profile_id = profile_id;

    self->state->history_observer_id = global_core_api->history_entries_change().add_observer(
        [profile_id](const orion::HistoryEntriesChange& change) {
            auto cache = get_or_create_profile_cache(profile_id);
            bool modified = false;
            for (const auto& h : change.created) {
                if (h.profile_id == profile_id) {
                    upsert_cache_entry(cache->url_map, cache->host_map, h.address, h.website, false, h.visited_at.value);
                    modified = true;
                }
            }
            for (const auto& h : change.updated) {
                if (h.profile_id == profile_id) {
                    upsert_cache_entry(cache->url_map, cache->host_map, h.address, h.website, false, h.visited_at.value);
                    modified = true;
                }
            }
            if (!change.deleted.empty()) {
                refresh_profile_cache_async(profile_id, true);
            } else if (modified) {
                rebuild_flat_cache_vectors(*cache);
            }
        });

    self->state->bookmarks_observer_id = global_core_api->bookmarks_change().add_observer(
        [profile_id](const orion::BookmarksChange& change) {
            if (!change.deleted.empty() || !change.updated.empty()) {
                refresh_profile_cache_async(profile_id, true);
                return;
            }
            auto cache = get_or_create_profile_cache(profile_id);
            bool modified = false;
            for (const auto& bm : change.created) {
                if (bm.profile_id == profile_id) {
                    upsert_cache_entry(cache->url_map, cache->host_map, bm.address, bm.name, true, 0);
                    modified = true;
                }
            }
            if (modified) {
                rebuild_flat_cache_vectors(*cache);
            }
        });
}

static void
orion_address_entry_root(GtkWidget* widget)
{
    GTK_WIDGET_CLASS(orion_address_entry_parent_class)->root(widget);

    OrionAddressEntry* self = ORION_ADDRESS_ENTRY(widget);
    gtk_entry_set_placeholder_text(GTK_ENTRY(self), kOmniboxPlaceholder);

    GtkRoot* root = gtk_widget_get_root(widget);
    if (root && MAIN_IS_WINDOW(root)) {
        MainWindow* win = MAIN_WINDOW(root);
        g_signal_connect_object(win, "primary-pressed", G_CALLBACK(on_main_window_primary_pressed), self, G_CONNECT_DEFAULT);
        g_signal_connect_object(win, "notify::is-active", G_CALLBACK(on_main_window_notify_active), self, G_CONNECT_DEFAULT);
    }
    if (root && ORION_IS_WINDOW(root)) {
        OrionWindow* win = ORION_WINDOW(root);
        setup_profile_cache_and_observers(self, orion_window_get_profile_id(win));
        if (!self->focus_within) {
            set_entry_text_silently(self, unfocused_uri_for_window(win));
        }
    }
}

static void
orion_address_entry_size_allocate(GtkWidget* widget, int width, int height, int baseline)
{
    GTK_WIDGET_CLASS(orion_address_entry_parent_class)->size_allocate(widget, width, height, baseline);

    OrionAddressEntry* self = ORION_ADDRESS_ENTRY(widget);
    if (self->omnibox_popover && gtk_widget_get_visible(GTK_WIDGET(self->omnibox_popover))) {
        sync_popover_width(self);
        gtk_popover_present(self->omnibox_popover);
    }
}

static void
on_root_uri_notify(gpointer data)
{
    OrionAddressEntry* self = ORION_ADDRESS_ENTRY(data);
    GtkRoot* root = gtk_widget_get_root(GTK_WIDGET(self));
    if (!root || !ORION_IS_WINDOW(root)) return;
    OrionWindow* win = ORION_WINDOW(root);

    std::string current_full = full_uri_for_window(win);
    if (self->state && self->state->has_pending_navigation) {
        if (!pending_navigation_matches_current_tab(self, win)) {
            clear_pending_navigation(self);
        } else if (current_full.empty() || current_full == self->state->pending_navigation_base_uri) {
            if (!self->focus_within) {
                set_entry_text_silently(self, self->state->pending_navigation_display);
            }
            return;
        } else {
            clear_pending_navigation(self);
        }
    }

    if (!self->focus_within) {
        set_entry_text_silently(self, clean_display_url(current_full));
    } else if (self->state && !self->state->user_is_editing) {
        set_entry_text_silently(self, current_full);
        self->state->last_typed_text = current_full;
        self->state->active_display_text = current_full;
        if (!current_full.empty()) {
            gtk_editable_select_region(GTK_EDITABLE(self), 0, -1);
        }
    }
}

static void
orion_address_entry_init(OrionAddressEntry* self)
{
    gtk_widget_set_name(GTK_WIDGET(self), "address-entry");
    gtk_entry_set_placeholder_text(GTK_ENTRY(self), kOmniboxPlaceholder);
    gtk_editable_set_alignment(GTK_EDITABLE(self), 0.5f);
    self->state = new OmniboxState();

    self->search_completion_popover = search_completion_popover_new();
    self->search_popover = search_popover_new();

    gtk_widget_set_parent(GTK_WIDGET(self->search_completion_popover), GTK_WIDGET(self));
    gtk_widget_set_parent(GTK_WIDGET(self->search_popover), GTK_WIDGET(self));
    gtk_widget_set_focusable(GTK_WIDGET(self->search_completion_popover), FALSE);
    gtk_widget_set_focusable(GTK_WIDGET(self->search_popover), FALSE);
    gtk_popover_set_autohide(self->search_completion_popover, FALSE);
    gtk_popover_set_autohide(self->search_popover, FALSE);

    // Tahoe Liquid Glass omnibox suggestion popover
    self->omnibox_popover = GTK_POPOVER(gtk_popover_new());
    gtk_popover_set_has_arrow(self->omnibox_popover, FALSE);
    gtk_popover_set_position(self->omnibox_popover, GTK_POS_BOTTOM);
    gtk_popover_set_offset(self->omnibox_popover, 0, 4);
    gtk_popover_set_autohide(self->omnibox_popover, FALSE);
    gtk_widget_set_focusable(GTK_WIDGET(self->omnibox_popover), FALSE);
    gtk_widget_add_css_class(GTK_WIDGET(self->omnibox_popover), "cirrus-popover");

    self->omnibox_list = GTK_LIST_BOX(gtk_list_box_new());
    gtk_list_box_set_selection_mode(self->omnibox_list, GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(self->omnibox_list, TRUE);
    gtk_widget_set_focusable(GTK_WIDGET(self->omnibox_list), FALSE);
    gtk_widget_set_hexpand(GTK_WIDGET(self->omnibox_list), TRUE);
    gtk_widget_set_overflow(GTK_WIDGET(self->omnibox_list), GTK_OVERFLOW_HIDDEN);
    gtk_widget_add_css_class(GTK_WIDGET(self->omnibox_list), "orion-omnibox-list");
    g_signal_connect(self->omnibox_list, "row-activated", G_CALLBACK(on_omnibox_row_activated), self);

    self->omnibox_clamp = ADW_CLAMP(adw_clamp_new());
    adw_clamp_set_unit(self->omnibox_clamp, ADW_LENGTH_UNIT_PX);
    adw_clamp_set_maximum_size(self->omnibox_clamp, 480);
    adw_clamp_set_tightening_threshold(self->omnibox_clamp, 480);
    adw_clamp_set_child(self->omnibox_clamp, GTK_WIDGET(self->omnibox_list));
    gtk_widget_set_focusable(GTK_WIDGET(self->omnibox_clamp), FALSE);
    gtk_widget_set_overflow(GTK_WIDGET(self->omnibox_clamp), GTK_OVERFLOW_HIDDEN);

    GtkWidget* glass_card = cirrus_glass_card_new(CK_CARD_POPOVER, 16.0f);
    gtk_widget_set_focusable(glass_card, FALSE);
    cirrus_glass_card_set_padding(CIRRUS_GLASS_CARD(glass_card), 6, 6, 6, 6);
    cirrus_glass_card_set_child(CIRRUS_GLASS_CARD(glass_card), GTK_WIDGET(self->omnibox_clamp));
    self->omnibox_glass_card = CIRRUS_GLASS_CARD(glass_card);

    gtk_popover_set_child(self->omnibox_popover, glass_card);
    gtk_widget_set_parent(GTK_WIDGET(self->omnibox_popover), GTK_WIDGET(self));

    // Focus controller
    GtkEventController* focus_controller = gtk_event_controller_focus_new();
    g_signal_connect(focus_controller, "enter", G_CALLBACK(on_focus_enter), self);
    g_signal_connect(focus_controller, "leave", G_CALLBACK(on_focus_leave), self);
    gtk_widget_add_controller(GTK_WIDGET(self), focus_controller);

    // Key controller (Capture phase so Up/Down/Tab/Ctrl+N/P/Escape/Return work before GtkEntry)
    GtkEventController* key_controller = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_controller, GTK_PHASE_CAPTURE);
    g_signal_connect(key_controller, "key-pressed", G_CALLBACK(on_key_pressed), self);
    gtk_widget_add_controller(GTK_WIDGET(self), key_controller);

    // Non-claiming capture-phase pointer observer so tapping an unfocused URL bar always
    // selects the entire URL on release even though GtkText claims its internal GtkGestureClick.
    GtkEventController* pointer_controller = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(pointer_controller, GTK_PHASE_CAPTURE);
    g_signal_connect(pointer_controller, "event", G_CALLBACK(on_legacy_pointer_event), self);
    gtk_widget_add_controller(GTK_WIDGET(self), pointer_controller);

    g_signal_connect(self, "changed", G_CALLBACK(on_changed), NULL);
    g_signal_connect(self, "activate", G_CALLBACK(on_activate), NULL);

    GtkExpression* root_expression = gtk_property_expression_new(GTK_TYPE_WIDGET, NULL, "root");
    GtkExpression* uri_expression = gtk_property_expression_new(ORION_TYPE_WINDOW, root_expression, "uri");
    gtk_expression_watch(uri_expression, self, on_root_uri_notify, self, NULL);
    gtk_expression_unref(uri_expression);
}

static void
orion_address_entry_class_init(OrionAddressEntryClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->dispose = orion_address_entry_dispose;

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->root = orion_address_entry_root;
    widget_class->size_allocate = orion_address_entry_size_allocate;
}
