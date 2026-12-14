#pragma once

// Favourites are the web bookmarks of a profile's Bookmarks Bar: the sidebar
// layout shows them as tiles, and tab and tile menus add or remove them here.

#include <functional>
#include <string>
#include <vector>

#include <core/core_api.h>

namespace orion::favorites {

// The Bookmarks Bar folder and its bookmarks in order. cb always runs once; folder_id is 0 (and the
// list empty) when the profile has no bar or either read failed.
void load(ProfileId profile_id,
    std::function<void(BookmarkFolderId folder_id, std::vector<BookmarkDto> bookmarks)> cb);

// Bookmarks among `bookmarks` that stand for the page at url (see design::favorite_covers).
std::vector<BookmarkId> covering(const std::vector<BookmarkDto>& bookmarks, const std::string& url);

// Appends the page to the Bookmarks Bar unless a favourite already covers it.
void add(ProfileId profile_id, const std::string& title, const std::string& url);

// Removes every Bookmarks Bar bookmark that covers the page at url.
void remove(ProfileId profile_id, const std::string& url);

} // namespace orion::favorites
