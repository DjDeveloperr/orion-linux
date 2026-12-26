#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <common/src/coroutine.h>
#include <core/core_api.h>

namespace WebExtensions {

class WebExtensionsRuntimeImpl;
class WebExtension;

class WindowsImpl : public v2::Windows {
public:
    static std::string script_source_for_extension(WebExtension* extension);
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);
    void initialize_observers();
    void cleanup();

    void get(
        v2::Promise<v2::WindowsWindow> promise,
        const int& window_id,
        const v2::WindowsQueryOptions* query_options) override;
    void getCurrent(
        v2::Promise<v2::WindowsWindow> promise,
        const v2::WindowsQueryOptions* query_options) override;
    void getLastFocused(
        v2::Promise<v2::WindowsWindow> promise,
        const v2::WindowsQueryOptions* query_options) override;
    void getAll(
        v2::Promise<std::vector<v2::WindowsWindow>> promise,
        const v2::WindowsQueryOptions* query_options) override;
    void create(
        v2::Promise<v2::WindowsWindow> promise,
        const v2::WindowsCreateData* create_data) override;
    void update(
        v2::Promise<v2::WindowsWindow> promise,
        const int& window_id,
        const v2::WindowsUpdateInfo& update_info) override;
    void remove(
        v2::Promise<void> promise,
        const int& window_id) override;

private:
    detached_task get_window_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<v2::WindowsWindow> promise,
        std::optional<int64_t> target_window_id,
        bool populate);
    detached_task get_all_windows_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<v2::WindowsWindow>> promise,
        v2::WindowsQueryOptionsStorage options);
    detached_task create_window_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<v2::WindowsWindow> promise,
        std::optional<v2::WindowsCreateDataStorage> create_data);
    detached_task update_window_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<v2::WindowsWindow> promise,
        int requested_window_id,
        v2::WindowsUpdateInfoStorage update_info,
        std::optional<int64_t> caller_window_id);
    detached_task remove_window_async(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<void> promise,
        int requested_window_id,
        std::optional<int64_t> caller_window_id);

    void on_core_windows_change(const orion::WindowsChange& change);

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::optional<orion::ObserverId> m_windows_change_observer;
};

} // namespace WebExtensions
