#pragma once

#include <memory>
#include <string>

#include <common/src/coroutine.h>
#include <core/core_api.h>

namespace WebExtensions {

class WebExtension;
class WebExtensionsRuntimeImpl;

class TabsV2Impl : public v2::Tabs {
public:
    static std::string script_source_for_extension(WebExtension* extension);
    static rfl::Generic make_tab_object(
        const orion::TabDto& source,
        bool active,
        bool incognito);

    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);
    void get(v2::Promise<rfl::Generic> promise, const int& tab_id) override;
    void getCurrent(v2::Promise<rfl::Generic> promise) override;
    void sendMessage(
        v2::Promise<rfl::Generic> promise,
        const int& tab_id,
        const rfl::Generic& message,
        const v2::TabsSendMessageOptions* options) override;
    void query(
        v2::Promise<std::vector<rfl::Generic>> promise,
        const v2::TabsQueryInfo& query_info) override;
private:
    detached_task query_tabs(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        v2::TabsQueryInfoStorage query_info,
        std::optional<int64_t> active_tab_id);

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
};

} // namespace WebExtensions
