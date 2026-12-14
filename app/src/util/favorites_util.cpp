#include "favorites_util.h"

#include <common/src/log.h>

#include "global_core_api.h"
#include "util/design_util.h"

namespace orion::favorites {

void
load(ProfileId profile_id, std::function<void(BookmarkFolderId, std::vector<BookmarkDto>)> cb)
{
    global_core_api->get_bookmark_folder_id_by_type(profile_id, BookmarkFolderType::bookmarks_bar,
        [profile_id, cb](GetBookmarkFolderIdByTypeReply reply) {
            // Not VERIFY_LOG: it returns early, and cb must run exactly once
            if (reply.err) LOG_ERROR(reply.err);
            if (reply.err || reply.folder_id == BookmarkFolderId(0)) {
                cb(BookmarkFolderId(0), {});
                return;
            }

            BookmarkFolderId folder_id = reply.folder_id;
            GetBookmarksByQuery query{};
            query.profile_id = profile_id;
            query.parent_folder_id = folder_id;
            global_core_api->get_bookmarks_by_query(query, [folder_id, cb](GetBookmarksReply reply) {
                if (reply.err) {
                    LOG_ERROR(reply.err);
                    // A failed read is not an empty bar: report no folder, so add() and seeding stop
                    cb(BookmarkFolderId(0), {});
                    return;
                }
                cb(folder_id, std::move(reply.bookmarks));
            });
        });
}

std::vector<BookmarkId>
covering(const std::vector<BookmarkDto>& bookmarks, const std::string& url)
{
    std::vector<BookmarkId> ids;
    for (const BookmarkDto& bookmark : bookmarks) {
        if (design::is_web_url(bookmark.address) && design::favorite_covers(bookmark.address, url)) {
            ids.push_back(bookmark.id);
        }
    }
    return ids;
}

void
add(ProfileId profile_id, const std::string& title, const std::string& url)
{
    if (!design::is_web_url(url)) return;

    load(profile_id, [profile_id, title, url](BookmarkFolderId folder_id, std::vector<BookmarkDto> bookmarks) {
        if (folder_id == BookmarkFolderId(0) || !covering(bookmarks, url).empty()) return;

        CreateBookmarkQuery query{};
        query.profile_id = profile_id;
        query.name = title.empty() ? design::short_site_name(design::host_of(url)) : title;
        query.address = url;
        query.parent_folder_id = folder_id; // no seq_num: appended after the current favourites
        global_core_api->create_bookmark(query, [](CreateBookmarkReply reply) { VERIFY_LOG(reply.err); });
    });
}

void
remove(ProfileId profile_id, const std::string& url)
{
    load(profile_id, [url](BookmarkFolderId folder_id, std::vector<BookmarkDto> bookmarks) {
        std::vector<BookmarkId> ids = covering(bookmarks, url);
        if (ids.empty()) return;
        global_core_api->delete_bookmarks(ids, [](Error err) { VERIFY_LOG(err); });
    });
}

} // namespace orion::favorites
