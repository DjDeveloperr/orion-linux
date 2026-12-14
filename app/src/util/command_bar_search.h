#pragma once

// Ranking for the command bar (Ctrl+T / Ctrl+K), ported from orion-windows
// ViewModels/CommandPaletteSearch.cs so both apps order results the same way.
//
// Plain data in, plain data out: no GTK and no core, so it is unit-testable.
// Every query token must match the title (word prefix, or substring for 2+
// chars) or the URL (host prefix, host label, host substring, or path
// substring for 3+ chars); the score is the per-token average plus whole-query
// bonuses and a small per-kind bias. Groups are ordered by their best row, so
// the row Enter picks is always the first one. "Search the web" is always
// offered for a non-empty query, with a baseline score that strong matches beat.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "util/design_util.h"

namespace orion::command_bar {

// Which source a row comes from; also its display group.
enum class Kind {
    tab,
    history,
    bookmark,
    action,
};

// What an action row does. open_address and search_web are built from the query.
enum class Action {
    none,
    open_address,
    search_web,
    new_tab,
    new_tab_in_space,
    new_window,
    reopen_closed_tab,
    settings,
    downloads,
    history,
    toggle_sidebar,
    tab_overview,
    add_bookmark,
    find_in_page,
};

// One searchable thing: an open tab, a history entry, a bookmark or an action.
struct Candidate {
    Kind kind = Kind::action;
    std::string title;
    std::string url;
    Action action = Action::none;
    // Identifies the object behind the row for the host (a tab, a tab group); 0 if none
    uint64_t tag = 0;
    std::string keywords;  // extra words an action matches on ("preferences" for Settings)
    std::string icon_name; // symbolic icon for action rows
    std::string detail;    // dim right-aligned text: a shortcut, another tab group's name
    std::string subtitle;  // overrides the URL under the title ("host · yesterday")
    int dot_color = -1;    // space colour index for new_tab_in_space rows, -1 for none
    int visits = 1;        // history visits folded into this row by prepare_history
};

struct Match {
    Candidate candidate;
    int score = 0;
};

struct GroupResult {
    Kind kind;
    std::vector<Match> matches;
};

struct RankOptions {
    // Ctrl+T: Enter opens in a new tab, and an empty query offers "New tab" first
    bool new_tab_mode = false;
    // The active tab's tag; left out of the empty-query tab list (0: none)
    uint64_t active_tab = 0;
    // Restricts results to one group (Tab key filter); that group may then fill max_total
    std::optional<Kind> scope;
    int per_group = 3;
    int max_total = 12;
    // The URL typed text opens, or nullopt for a search (the address bar's rule)
    std::function<std::optional<std::string>(const std::string&)> resolve_address;
};

constexpr int open_address_score = 100;
constexpr int search_web_score = 8;
constexpr int search_web_score_for_address = 6;
constexpr int space_fallback_action_score = 5;

// "Same page" key: no scheme, no www., no fragment, no trailing slash, lower case
inline std::string url_key(const std::string& url) { return orion::design::page_key(url); }

// A URL as shown under a row's title: no scheme, no www., no trailing slash
inline std::string display_url(const std::string& url) { return orion::design::display_url(url); }

// Short relative time for history rows: "just now", "5 min ago", "3 h ago", "yesterday", a weekday
// within a week, else "4 Mar". Times are unix seconds; the local time zone decides calendar days.
std::string relative_time(int64_t then, int64_t now);

struct HistoryVisit {
    std::string title;
    std::string url;
    std::string when; // relative_time() text, may be empty
};

// Folds raw visits (most recent first) into one candidate per page, keeping the most recent title
// and counting visits. Blank and start pages are skipped.
std::vector<Candidate> prepare_history(const std::vector<HistoryVisit>& visits);

std::vector<GroupResult> rank(
    const std::string& query,
    const std::vector<Candidate>& tabs,
    const std::vector<Candidate>& history,
    const std::vector<Candidate>& bookmarks,
    const std::vector<Candidate>& actions,
    const RankOptions& options);

// Score of one candidate for a query; 0 means no match
int score(const Candidate& candidate, const std::string& query);

// "Open tabs", "History", "Bookmarks" or "Actions" (translated)
std::string group_name(Kind kind);

} // namespace orion::command_bar
