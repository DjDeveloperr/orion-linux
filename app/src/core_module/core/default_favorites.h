#pragma once

#include <array>

namespace orion {

// Sites a new profile starts with in its Bookmarks Bar, which the sidebar
// layout shows as favourite tiles (StarterSites.cs on Windows). Used by
// profile creation and the one-time seeding of existing profiles, so both
// stay in step.
struct DefaultFavorite {
    const char* title;
    const char* url;
};

inline constexpr std::array<DefaultFavorite, 3> default_favorites{{
    {"Kagi Search", "https://kagi.com/"},
    {"DoublOne", "https://doubl.one/"},
    {"Orion for Linux", "https://github.com/DoublOne-Studios/orion-linux"},
}};

} // namespace orion
