#pragma once

// Helpers for the 0.6 sidebar layout design, ported from orion-windows
// (Orion/Utilities/SpaceColors.cs, SiteBadges.cs and StarterSites.cs).
// Colours themselves live in data/themes.css as CSS classes; this file only
// picks which class applies.

#include <cstdint>
#include <string>

namespace orion::design {

// Number of space colours (.orion-space-0 ... .orion-space-5 in themes.css).
inline constexpr int space_color_count = 6;
// Number of site badge colours (.orion-badge-0 ... .orion-badge-7 in themes.css).
inline constexpr int badge_color_count = 8;

// Space ("tab group" / saved window) colour index: stable across launches,
// distinct for neighbouring ids. Matches SpaceColors.For on Windows.
int space_color_index(int64_t window_id);
// "orion-space-N" for the given window id.
std::string space_css_class(int64_t window_id);

bool is_new_tab_url(const std::string& url);
// http(s) URLs only: the pages that can be favourites.
bool is_web_url(const std::string& url);

// Lower-case host without a leading "www.", or "" when the URL has no host.
std::string host_of(const std::string& url);
// "https://host[:port]/" for a web URL, or "" when it cannot be parsed.
std::string site_root_of(const std::string& url);
// "example" -> "Example" for "www.example.com".
std::string short_site_name(const std::string& host);

// Letter shown on a site badge when there is no favicon.
std::string badge_initial(const std::string& title, const std::string& url);
// "orion-badge-N", "orion-badge-newtab" or "orion-badge-internal".
std::string badge_css_class(const std::string& url, const std::string& title);

// "Same page" key: no scheme, no www., no fragment, no trailing slash, host in lower case
// (path and query keep their case).
std::string page_key(const std::string& url);
// A URL as shown to people: no scheme, no www., no trailing slash.
std::string display_url(const std::string& url);

// Whether a favourite (a Bookmarks Bar address) stands for the page at url: the same page
// or one below it. "youtube.com/" covers every YouTube page; a GitHub repository
// favourite covers that repository only, not all of github.com.
bool favorite_covers(const std::string& favorite_url, const std::string& url);

// Number of favourite tiles in the sidebar (4 x 2 grid).
inline constexpr int max_favorite_tiles = 8;
inline constexpr int favorite_tile_columns = 4;

} // namespace orion::design
