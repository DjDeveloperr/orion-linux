#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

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
        bool incognito,
        const std::string& status = "complete");
    static std::string resolve_extension_url(
        const WebExtension* extension,
        const std::string& raw_url);
    static std::string make_css_style_id(
        const std::string& extension_id,
        const std::optional<std::string>& file,
        const std::optional<std::string>& code);

    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);
    void initialize_observers();
    void cleanup();

    void get(v2::Promise<rfl::Generic> promise, const int& tab_id) override;
    void getCurrent(v2::Promise<rfl::Generic> promise) override;
    void sendMessage(
        v2::Promise<rfl::Generic> promise,
        const int& tab_id,
        const rfl::Generic& message,
        const v2::TabsSendMessageOptions* options) override;
    void getSelected(
        v2::Promise<rfl::Generic> promise,
        const int* window_id) override;
    void getAllInWindow(
        v2::Promise<std::vector<rfl::Generic>> promise,
        const int* window_id) override;
    void create(
        v2::Promise<rfl::Generic> promise,
        const v2::TabsCreateProperties& create_properties) override;
    void duplicate(
        v2::Promise<rfl::Generic> promise,
        const int& tab_id,
        const v2::TabsDuplicateProperties* duplicate_properties) override;
    void duplicateCallback(
        v2::Promise<rfl::Generic> promise,
        const int& tab_id) override;
    void query(
        v2::Promise<std::vector<rfl::Generic>> promise,
        const v2::TabsQueryInfo& query_info) override;
    void update(
        v2::Promise<rfl::Generic> promise,
        const int* tab_id,
        const v2::TabsUpdateProperties& update_properties) override;
    void move(
        v2::Promise<rfl::Generic> promise,
        const rfl::Generic& tab_ids,
        const v2::TabsMoveProperties& move_properties) override;
    void reload(
        v2::Promise<void> promise,
        const int* tab_id,
        const v2::TabsReloadProperties* reload_properties) override;
    void remove(
        v2::Promise<void> promise,
        const rfl::Generic& tab_ids) override;
    void captureVisibleTab(
        v2::Promise<std::string> promise,
        const int* window_id,
        const v2::TabsImageDetails* options) override;
    void executeScript(
        v2::Promise<std::vector<rfl::Generic>> promise,
        const int* tab_id,
        const v2::TabsInjectDetails& details) override;
    void insertCSS(
        v2::Promise<void> promise,
        const int* tab_id,
        const v2::TabsInjectDetails& details) override;
    void removeCSS(
        v2::Promise<void> promise,
        const int* tab_id,
        const v2::TabsRemoveCSSDetails& details) override;
    void goForward(
        v2::Promise<void> promise,
        const int* tab_id) override;
    void goBack(
        v2::Promise<void> promise,
        const int* tab_id) override;

    void notify_tab_updated(
        int64_t tab_id,
        const std::optional<std::string>& status,
        const std::optional<std::string>& url,
        const std::optional<std::string>& title);

private:
    detached_task query_tabs(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<rfl::Generic>> promise,
        v2::TabsQueryInfoStorage query_info,
        std::optional<int64_t> active_tab_id);
    detached_task create_tab_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<rfl::Generic> promise,
        v2::TabsCreatePropertiesStorage props,
        std::optional<int64_t> caller_window_id);
    detached_task update_tab_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<rfl::Generic> promise,
        std::optional<int> requested_tab_id,
        v2::TabsUpdatePropertiesStorage props,
        std::optional<int64_t> active_tab_id);
    detached_task duplicate_tab_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<rfl::Generic> promise,
        int tab_id,
        bool make_active);
    detached_task resolve_target_tab_and_run(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        std::optional<int> requested_tab_id,
        std::optional<int64_t> fallback_active_tab_id,
        std::function<void(std::optional<int64_t> tab_id)> callback);
    detached_task notify_tab_updated_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        int64_t tab_id,
        std::optional<std::string> status,
        std::optional<std::string> url,
        std::optional<std::string> title);

    void on_core_tabs_change(const orion::TabsChange& change);
    void on_core_windows_change(const orion::WindowsChange& change);

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::optional<orion::ObserverId> m_tabs_change_observer;
    std::optional<orion::ObserverId> m_windows_change_observer;
    std::map<int64_t, int64_t> m_tab_window_map;
    std::map<int64_t, int64_t> m_window_active_tab_map;
    std::map<int64_t, std::string> m_tab_status_map;
};

} // namespace WebExtensions
