#pragma once

#include <common/src/error.h>
#include <core/dto/password_item_dto.h>
#include <string>
#include <vector>

namespace orion {

class PasswordStorage {
public:
    virtual ~PasswordStorage() = default;

    virtual Error upsert_password_items(const char* app_id, const std::vector<PasswordItemDto>& items) = 0;
    virtual Error get_password_items(const char* app_id, std::vector<PasswordItemDto>* out_items) = 0;

    // Optional fast path for site autofill queries so external keychains can return
    // only credentials matching `authority` without loading the entire vault into browser RAM.
    virtual Error get_password_items_by_authority(
        const char* app_id,
        const std::string& authority,
        std::vector<PasswordItemDto>* out_items)
    {
        (void)authority;
        return get_password_items(app_id, out_items);
    }

    // Optional fast path for fetching a specific set of password IDs (e.g. immediately
    // following an authority query) without reloading all external credentials.
    virtual Error get_password_items_by_ids(
        const char* app_id,
        const std::vector<PasswordItemId>& ids,
        std::vector<PasswordItemDto>* out_items)
    {
        (void)ids;
        return get_password_items(app_id, out_items);
    }
};

} // namespace orion
