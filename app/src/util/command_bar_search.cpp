#include "command_bar_search.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <set>

#include <glib.h>
#include <glib/gi18n.h>

#include "util/design_util.h"

namespace orion::command_bar {

namespace {

constexpr int tab_bonus = 10;
constexpr int bookmark_bonus = 7;
constexpr int max_visit_bonus = 6;
constexpr int title_starts_with_query_bonus = 25;
constexpr int host_starts_with_query_bonus = 30;

constexpr std::array<Kind, 4> canonical_order{Kind::tab, Kind::history, Kind::bookmark, Kind::action};

std::string
lower(const std::string& s)
{
    gchar* folded = g_utf8_strdown(s.c_str(), static_cast<gssize>(s.size()));
    std::string result = folded ? folded : s;
    g_free(folded);
    return result;
}

bool
starts_with(const std::string& s, const std::string& prefix)
{
    return s.compare(0, prefix.size(), prefix) == 0;
}

bool
contains(const std::string& s, const std::string& needle)
{
    return s.find(needle) != std::string::npos;
}

std::string
trim(const std::string& s)
{
    size_t begin = 0;
    size_t end = s.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(s[begin]))) begin++;
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) end--;
    return s.substr(begin, end - begin);
}

std::vector<std::string>
split_tokens(const std::string& lowered)
{
    std::vector<std::string> tokens;
    std::string current;
    for (char c : lowered) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!current.empty()) tokens.push_back(std::move(current));
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.empty()) tokens.push_back(std::move(current));
    return tokens;
}

std::string
strip_www(const std::string& s)
{
    return starts_with(lower(s.substr(0, 4)), "www.") ? s.substr(4) : s;
}

bool
is_blank_page(const std::string& url)
{
    return url.empty() || url == "about:blank" || orion::design::is_new_tab_url(url);
}

// A byte that continues a word: ASCII letters and digits, and every non-ASCII byte (letters of
// other scripts are not split mid-word).
bool
is_word_byte(char c)
{
    unsigned char u = static_cast<unsigned char>(c);
    return u >= 0x80 || std::isalnum(u);
}

// Index of the first match of token (lower case) that starts a word in text (lower case), else -1
long
word_prefix_index(const std::string& text, const std::string& token)
{
    size_t i = 0;
    while ((i = text.find(token, i)) != std::string::npos) {
        if (i == 0 || !is_word_byte(text[i - 1])) return static_cast<long>(i);
        i++;
    }
    return -1;
}

// Lower-case host without www., and the rest (path, query) without the fragment, lower case
std::pair<std::string, std::string>
split_url(const std::string& url)
{
    GUri* uri = g_uri_parse(url.c_str(), G_URI_FLAGS_NONE, nullptr);
    if (!uri || !g_uri_get_host(uri) || !*g_uri_get_host(uri)) {
        if (uri) g_uri_unref(uri);
        return {"", lower(url)};
    }
    std::string host = strip_www(lower(g_uri_get_host(uri)));
    std::string rest = g_uri_get_path(uri) ? g_uri_get_path(uri) : "";
    if (g_uri_get_query(uri)) {
        rest += "?";
        rest += g_uri_get_query(uri);
    }
    g_uri_unref(uri);
    return {host, lower(rest)};
}

int
score_token(const std::string& token, const std::string& title, const std::string& host, const std::string& rest)
{
    int best = 0;
    long word_start = word_prefix_index(title, token);
    if (word_start == 0) {
        best = 36;
    } else if (word_start > 0) {
        best = 28;
    } else if (token.size() >= 2 && contains(title, token)) {
        best = 16;
    }

    if (!host.empty() && starts_with(host, token)) {
        best = std::max(best, 34);
    } else if (!host.empty() && contains(host, "." + token)) {
        best = std::max(best, 24);
    } else if (!host.empty() && token.size() >= 2 && contains(host, token)) {
        best = std::max(best, 14);
    } else if (token.size() >= 3 && contains(rest, token)) {
        // Also for addresses without a host, eg. file:///tmp/report.pdf
        best = std::max(best, 8);
    }
    return best;
}

int
score_tokens(const Candidate& candidate, const std::string& query, const std::vector<std::string>& tokens)
{
    if (tokens.empty()) return 0;
    bool is_action = candidate.kind == Kind::action;
    std::string title = lower(is_action && !candidate.keywords.empty()
        ? candidate.title + " " + candidate.keywords
        : candidate.title);
    auto [host, rest] = is_action ? std::pair<std::string, std::string>{"", ""} : split_url(candidate.url);

    int sum = 0;
    for (const std::string& token : tokens) {
        int token_score = score_token(token, title, host, rest);
        if (token_score == 0) return 0;
        sum += token_score;
    }

    int result = sum / static_cast<int>(tokens.size());
    if (starts_with(lower(candidate.title), lower(query))) {
        result += title_starts_with_query_bonus;
    }
    if (!host.empty() && tokens.size() == 1 && starts_with(host, tokens[0])) {
        result += host_starts_with_query_bonus;
    }

    switch (candidate.kind) {
        case Kind::tab: result += tab_bonus; break;
        case Kind::bookmark: result += bookmark_bonus; break;
        case Kind::history: result += std::min(candidate.visits - 1, max_visit_bonus); break;
        case Kind::action: break;
    }
    return std::max(result, 1);
}

// Best matches first; equal scores keep source order (recency for history)
std::vector<Match>
top(const std::vector<Candidate>& candidates, const std::string& query, const std::vector<std::string>& tokens,
    int count, const std::set<std::string>* exclude)
{
    std::vector<Match> matches;
    for (const Candidate& candidate : candidates) {
        if (exclude && exclude->count(url_key(candidate.url))) continue;
        int s = score_tokens(candidate, query, tokens);
        if (s > 0) matches.push_back({candidate, s});
    }
    std::stable_sort(matches.begin(), matches.end(), [](const Match& a, const Match& b){ return a.score > b.score; });
    if (static_cast<int>(matches.size()) > count) matches.resize(std::max(count, 0));
    return matches;
}

std::vector<Match>
take(const std::vector<Candidate>& candidates, int count, const std::function<bool(const Candidate&)>& keep)
{
    std::vector<Match> matches;
    for (const Candidate& candidate : candidates) {
        if (static_cast<int>(matches.size()) >= count) break;
        if (keep(candidate)) matches.push_back({candidate, 0});
    }
    return matches;
}

// No query: other open tabs and recent history, plus the actions. Ctrl+T leads with the actions
// ("New tab" is the host's first action), so Ctrl+T, Enter still opens a plain new tab.
std::vector<GroupResult>
rank_empty(const std::vector<Candidate>& tabs, const std::vector<Candidate>& history,
    const std::vector<Candidate>& actions, const RankOptions& options, int per_group)
{
    int tab_count = options.scope ? per_group : per_group + 1;
    std::set<std::string> open_keys;
    for (const Candidate& tab : tabs) open_keys.insert(url_key(tab.url));

    GroupResult tab_group{Kind::tab, take(tabs, tab_count, [&](const Candidate& t){
        return options.active_tab == 0 || t.tag != options.active_tab;
    })};
    GroupResult history_group{Kind::history, take(history, per_group, [&](const Candidate& h){
        return !open_keys.count(url_key(h.url));
    })};
    GroupResult action_group{Kind::action, take(actions, options.scope ? per_group : per_group + 1,
        [](const Candidate&){ return true; })};

    if (options.new_tab_mode) {
        return {action_group, tab_group, history_group};
    }
    return {tab_group, history_group, action_group};
}

std::vector<GroupResult>
rank_query(const std::string& query, const std::vector<Candidate>& tabs, const std::vector<Candidate>& history,
    const std::vector<Candidate>& bookmarks, const std::vector<Candidate>& actions, const RankOptions& options,
    int per_group)
{
    std::vector<std::string> tokens = split_tokens(lower(query));

    std::vector<Match> tab_matches = top(tabs, query, tokens, per_group, nullptr);

    // A shown open tab beats a bookmark of the same page, and a shown bookmark beats its history
    // entry. Only rows actually shown hide their duplicates: a tab that doesn't match the query (or
    // a group the scope filter hides) must not suppress a matching bookmark.
    std::set<std::string> shown_keys;
    if (!options.scope || *options.scope == Kind::tab) {
        for (const Match& m : tab_matches) shown_keys.insert(url_key(m.candidate.url));
    }
    std::vector<Match> bookmark_matches = top(bookmarks, query, tokens, per_group,
        options.scope ? nullptr : &shown_keys);
    if (!options.scope || *options.scope == Kind::bookmark) {
        for (const Match& m : bookmark_matches) shown_keys.insert(url_key(m.candidate.url));
    }
    std::vector<Match> history_matches = top(history, query, tokens, per_group,
        options.scope ? nullptr : &shown_keys);

    std::vector<Match> action_matches;
    std::optional<std::string> address = options.resolve_address ? options.resolve_address(query) : std::nullopt;
    bool is_address = address.has_value();
    if (address) {
        Candidate open;
        open.kind = Kind::action;
        open.title = display_url(query);
        open.url = *address;
        open.action = Action::open_address;
        open.icon_name = "ph-globe-simple-symbolic";
        action_matches.push_back({open, open_address_score});
    }
    for (Match& m : top(actions, query, tokens, per_group, nullptr)) {
        action_matches.push_back(std::move(m));
    }
    {
        Candidate search;
        search.kind = Kind::action;
        gchar* title = g_strdup_printf(_("Search the web for “%s”"), query.c_str());
        search.title = title;
        g_free(title);
        search.url = query; // the host resolves the search engine when it runs
        search.action = Action::search_web;
        search.icon_name = "ph-magnifying-glass-symbolic";
        action_matches.push_back({search, is_address ? search_web_score_for_address : search_web_score});
    }

    // Keep an "Open a new tab in <space>" companion under Actions
    for (const Candidate& space_action : actions) {
        if (space_action.action != Action::new_tab_in_space) continue;
        bool shown = std::any_of(action_matches.begin(), action_matches.end(), [&](const Match& m){
            return m.candidate.action == Action::new_tab_in_space && m.candidate.tag == space_action.tag;
        });
        if (!shown) {
            action_matches.push_back({space_action, space_fallback_action_score});
            break;
        }
    }
    std::stable_sort(action_matches.begin(), action_matches.end(),
        [](const Match& a, const Match& b){ return a.score > b.score; });

    // "Search the web" is always offered for a typed query: when stronger commands fill the group,
    // it takes the last slot.
    if (static_cast<int>(action_matches.size()) > per_group) {
        auto search_it = std::find_if(action_matches.begin(), action_matches.end(),
            [](const Match& m){ return m.candidate.action == Action::search_web; });
        std::optional<Match> search_web;
        if (search_it != action_matches.end()) search_web = *search_it;
        bool kept = search_it != action_matches.end() && (search_it - action_matches.begin()) < per_group;
        action_matches.resize(std::max(per_group, 0));
        if (search_web && !kept && per_group > 0) {
            action_matches.back() = *search_web;
        }
    }

    auto best = [](const std::vector<Match>& m){ return m.empty() ? 0 : m.front().score; };
    int best_non_fallback = std::max({best(tab_matches), best(history_matches), best(bookmark_matches)});
    bool actions_lead = !action_matches.empty()
        && action_matches.front().candidate.action != Action::search_web
        && action_matches.front().candidate.action != Action::new_tab_in_space
        && action_matches.front().score >= best_non_fallback;

    std::vector<GroupResult> groups{
        {Kind::tab, std::move(tab_matches)},
        {Kind::history, std::move(history_matches)},
        {Kind::bookmark, std::move(bookmark_matches)},
        {Kind::action, std::move(action_matches)},
    };
    std::erase_if(groups, [](const GroupResult& g){ return g.matches.empty(); });

    auto order = [actions_lead](Kind kind) {
        if (actions_lead && kind == Kind::action) return -1;
        return static_cast<int>(std::find(canonical_order.begin(), canonical_order.end(), kind) - canonical_order.begin());
    };
    std::stable_sort(groups.begin(), groups.end(),
        [&](const GroupResult& a, const GroupResult& b){ return order(a.kind) < order(b.kind); });
    return groups;
}

} // namespace


std::string
relative_time(int64_t then, int64_t now)
{
    int64_t ago = now - then;
    if (ago < 60) return _("just now");
    if (ago < 60 * 60) {
        gchar* text = g_strdup_printf(_("%d min ago"), static_cast<int>(ago / 60));
        std::string result = text;
        g_free(text);
        return result;
    }

    GDateTime* then_dt = g_date_time_new_from_unix_local(then);
    GDateTime* now_dt = g_date_time_new_from_unix_local(now);
    if (!then_dt || !now_dt) {
        if (then_dt) g_date_time_unref(then_dt);
        if (now_dt) g_date_time_unref(now_dt);
        return "";
    }
    auto same_day = [](GDateTime* a, GDateTime* b) {
        return g_date_time_get_year(a) == g_date_time_get_year(b)
            && g_date_time_get_day_of_year(a) == g_date_time_get_day_of_year(b);
    };
    GDateTime* yesterday = g_date_time_add_days(now_dt, -1);

    std::string result;
    if (ago < 24 * 60 * 60 && same_day(then_dt, now_dt)) {
        gchar* text = g_strdup_printf(_("%d h ago"), static_cast<int>(ago / (60 * 60)));
        result = text;
        g_free(text);
    } else if (yesterday && same_day(then_dt, yesterday)) {
        result = _("yesterday");
    } else {
        gchar* text = g_date_time_format(then_dt, ago < 7 * 24 * 60 * 60 ? "%A" : "%-d %b");
        result = text ? text : "";
        g_free(text);
    }

    if (yesterday) g_date_time_unref(yesterday);
    g_date_time_unref(then_dt);
    g_date_time_unref(now_dt);
    return result;
}

std::vector<Candidate>
prepare_history(const std::vector<HistoryVisit>& visits)
{
    std::vector<Candidate> result;
    std::map<std::string, size_t> index_by_key;
    for (const HistoryVisit& visit : visits) {
        if (is_blank_page(visit.url)) continue;
        std::string key = url_key(visit.url);
        auto it = index_by_key.find(key);
        if (it != index_by_key.end()) {
            result[it->second].visits++;
            continue;
        }
        index_by_key[key] = result.size();

        std::string host = orion::design::host_of(visit.url);
        std::string base = host.empty() ? display_url(visit.url) : host;
        Candidate candidate;
        candidate.kind = Kind::history;
        candidate.title = trim(visit.title).empty() ? display_url(visit.url) : visit.title;
        candidate.url = visit.url;
        candidate.subtitle = visit.when.empty() ? base : base + " · " + visit.when;
        result.push_back(std::move(candidate));
    }
    return result;
}

std::vector<GroupResult>
rank(const std::string& query,
    const std::vector<Candidate>& tabs,
    const std::vector<Candidate>& history,
    const std::vector<Candidate>& bookmarks,
    const std::vector<Candidate>& actions,
    const RankOptions& options)
{
    std::string trimmed = trim(query);
    int per_group = options.scope ? options.max_total : options.per_group;

    std::vector<GroupResult> groups = trimmed.empty()
        ? rank_empty(tabs, history, actions, options, per_group)
        : rank_query(trimmed, tabs, history, bookmarks, actions, options, per_group);

    if (options.scope) {
        std::erase_if(groups, [&](const GroupResult& g){ return g.kind != *options.scope; });
    }

    // Cap the total, trimming the lowest-ranked groups first
    std::vector<GroupResult> capped;
    int remaining = options.max_total;
    for (GroupResult& group : groups) {
        if (remaining <= 0) break;
        if (group.matches.empty()) continue;
        if (static_cast<int>(group.matches.size()) > remaining) group.matches.resize(remaining);
        remaining -= static_cast<int>(group.matches.size());
        capped.push_back(std::move(group));
    }
    return capped;
}

int
score(const Candidate& candidate, const std::string& query)
{
    std::string trimmed = trim(query);
    return trimmed.empty() ? 0 : score_tokens(candidate, trimmed, split_tokens(lower(trimmed)));
}

std::string
group_name(Kind kind)
{
    switch (kind) {
        case Kind::tab: return _("Open tabs");
        case Kind::history: return _("History");
        case Kind::bookmark: return _("Bookmarks");
        case Kind::action: break;
    }
    return _("Actions");
}

} // namespace orion::command_bar
