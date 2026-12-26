#include <core/webextensions/private/tabs_v2.h>
#include <core/webextensions/package_inspector.h>
#include <core/webextensions/repository.h>
#include <core/webextensions/runtime_impl.h>

#include <rfl/json.hpp>

#include <algorithm>
#include <functional>
#include <sstream>
#include <string_view>

namespace WebExtensions {

namespace {

bool
wildcard_match_str(std::string_view pattern, std::string_view text)
{
    size_t p = 0;
    size_t t = 0;
    size_t star_idx = std::string_view::npos;
    size_t match_idx = 0;
    while(t < text.size()) {
        if(p < pattern.size() && pattern[p] == text[t]) {
            ++p;
            ++t;
        } else if(p < pattern.size() && pattern[p] == '*') {
            star_idx = p++;
            match_idx = t;
        } else if(star_idx != std::string_view::npos) {
            p = star_idx + 1;
            t = ++match_idx;
        } else {
            return false;
        }
    }
    while(p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

bool
url_matches_pattern(std::string_view pattern, std::string_view url)
{
    if(pattern == "<all_urls>" || pattern == "*") {
        return true;
    }
    return wildcard_match_str(pattern, url);
}

bool
matches_url_filter(const rfl::Generic& filter, std::string_view url)
{
    if(const auto* single = std::get_if<std::string>(&filter.variant())) {
        return url_matches_pattern(*single, url);
    }
    if(const auto* arr = std::get_if<rfl::Generic::Array>(&filter.variant())) {
        for(const auto& item : *arr) {
            if(const auto* pattern = std::get_if<std::string>(&item.variant())) {
                if(url_matches_pattern(*pattern, url)) {
                    return true;
                }
            }
        }
        return false;
    }
    return true;
}

bool
tab_matches_query(
    const orion::TabDto& tab,
    bool active,
    const v2::TabsQueryInfoStorage& query)
{
    if(query.active && *query.active != active) {
        return false;
    }
    if(query.highlighted && *query.highlighted != active) {
        return false;
    }
    if(query.pinned && *query.pinned != tab.is_pinned) {
        return false;
    }
    if(query.discarded && *query.discarded != tab.is_suspended) {
        return false;
    }
    if(query.windowId && *query.windowId != tab.window_id.value) {
        return false;
    }
    if(query.index && *query.index != tab.index) {
        return false;
    }
    if(query.title && !wildcard_match_str(*query.title, tab.name)) {
        return false;
    }
    if(query.url && !query.url->is_null() && !matches_url_filter(*query.url, tab.uri)) {
        return false;
    }
    return true;
}

std::vector<int64_t>
extract_tab_ids(const rfl::Generic& tab_ids)
{
    std::vector<int64_t> result;
    if(const auto* single_i = std::get_if<int64_t>(&tab_ids.variant())) {
        result.push_back(*single_i);
    } else if(const auto* single_d = std::get_if<double>(&tab_ids.variant())) {
        result.push_back(static_cast<int64_t>(*single_d));
    } else if(const auto* arr = std::get_if<rfl::Generic::Array>(&tab_ids.variant())) {
        for(const auto& item : *arr) {
            if(const auto* v_i = std::get_if<int64_t>(&item.variant())) {
                result.push_back(*v_i);
            } else if(const auto* v_d = std::get_if<double>(&item.variant())) {
                result.push_back(static_cast<int64_t>(*v_d));
            }
        }
    }
    return result;
}

std::optional<std::string>
load_extension_text_resource(
    const WebExtension& extension,
    const std::string& path)
{
    auto data = extension.resources().data_for_path(path);
    if(!data) {
        return std::nullopt;
    }
    return strip_utf8_bom(std::string_view(
        reinterpret_cast<const char*>(data->data), data->datalen));
}

} // namespace

std::string
TabsV2Impl::script_source_for_extension(WebExtension*)
{
    return R"v2tabs(
(function(){
    const implementations = window.__webextensions_v2_implementations__ =
        window.__webextensions_v2_implementations__ || {};
    implementations["Tabs.TAB_ID_NONE"] = () => -1;
    implementations["Tabs.SPLIT_VIEW_ID_NONE"] = () => -1;
    implementations["Tabs.TAB_INDEX_NONE"] = () => -1;
    implementations["Tabs.MAX_CAPTURE_VISIBLE_TAB_CALLS_PER_SECOND"] = () => 2;
})();
)v2tabs";
}

std::string
TabsV2Impl::resolve_extension_url(
    const WebExtension* extension,
    const std::string& raw_url)
{
    if(raw_url.empty()) {
        return "about:blank";
    }
    if(raw_url.find("://") != std::string::npos
        || raw_url.starts_with("about:")
        || raw_url.starts_with("data:")
        || raw_url.starts_with("javascript:")
        || raw_url.starts_with("blob:")
        || raw_url.starts_with("file:")) {
        return raw_url;
    }
    if(!extension) {
        return raw_url;
    }
    std::string prefix = extension->resources().scheme() + "://" + extension->extension_id().value;
    if(raw_url.front() != '/') {
        prefix += '/';
    }
    return prefix + raw_url;
}

std::string
TabsV2Impl::make_css_style_id(
    const std::string& extension_id,
    const std::optional<std::string>& file,
    const std::optional<std::string>& code)
{
    if(file && !file->empty()) {
        std::string normalized = *file;
        while(!normalized.empty() && normalized.front() == '/') {
            normalized.erase(normalized.begin());
        }
        return extension_id + ":file:" + normalized;
    }
    const size_t h = std::hash<std::string>{}(code.value_or(""));
    return extension_id + ":code:" + std::to_string(h);
}

rfl::Generic
TabsV2Impl::make_tab_object(
    const orion::TabDto& source,
    bool active,
    bool incognito,
    const std::string& status)
{
    rfl::Generic::Object tab;
    tab.insert(std::make_pair(std::string("id"), rfl::Generic(source.id.value)));
    tab.insert(std::make_pair(std::string("windowId"), rfl::Generic(source.window_id.value)));
    tab.insert(std::make_pair(std::string("url"), rfl::Generic(source.uri)));
    tab.insert(std::make_pair(std::string("title"), rfl::Generic(source.name)));
    tab.insert(std::make_pair(std::string("index"), rfl::Generic(source.index)));
    tab.insert(std::make_pair(std::string("active"), rfl::Generic(active)));
    tab.insert(std::make_pair(std::string("highlighted"), rfl::Generic(active)));
    tab.insert(std::make_pair(std::string("selected"), rfl::Generic(active)));
    tab.insert(std::make_pair(std::string("pinned"), rfl::Generic(source.is_pinned)));
    tab.insert(std::make_pair(std::string("discarded"), rfl::Generic(source.is_suspended)));
    tab.insert(std::make_pair(std::string("incognito"), rfl::Generic(incognito)));
    tab.insert(std::make_pair(std::string("status"), rfl::Generic(status)));
    return rfl::Generic(std::move(tab));
}

void
TabsV2Impl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = profile_world;
}

void
TabsV2Impl::initialize_observers()
{
    auto world = m_profile_world.lock();
    if(!world) return;
    auto& api = world->core_api();

    if(!m_tabs_change_observer) {
        m_tabs_change_observer = api.tabs_change().add_observer(
            [profile_world = m_profile_world](const orion::TabsChange& change) {
                auto locked = profile_world.lock();
                auto* runtime = locked
                    ? static_cast<WebExtensionsRuntimeImpl*>(locked->runtime())
                    : nullptr;
                if(!runtime) return;
                static_cast<TabsV2Impl*>(runtime)->on_core_tabs_change(change);
            });
    }

    if(!m_windows_change_observer) {
        m_windows_change_observer = api.windows_change().add_observer(
            [profile_world = m_profile_world](const orion::WindowsChange& change) {
                auto locked = profile_world.lock();
                auto* runtime = locked
                    ? static_cast<WebExtensionsRuntimeImpl*>(locked->runtime())
                    : nullptr;
                if(!runtime) return;
                static_cast<TabsV2Impl*>(runtime)->on_core_windows_change(change);
            });
    }
}

void
TabsV2Impl::cleanup()
{
    auto world = m_profile_world.lock();
    if(world) {
        auto& api = world->core_api();
        if(m_tabs_change_observer) {
            api.tabs_change().remove_observer(*m_tabs_change_observer);
            m_tabs_change_observer.reset();
        }
        if(m_windows_change_observer) {
            api.windows_change().remove_observer(*m_windows_change_observer);
            m_windows_change_observer.reset();
        }
    }
    m_tab_window_map.clear();
    m_window_active_tab_map.clear();
    m_tab_status_map.clear();
}

void
TabsV2Impl::on_core_tabs_change(const orion::TabsChange& change)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) return;
    const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;

    for(const auto& tab : change.created) {
        m_tab_window_map[tab.id.value] = tab.window_id.value;
        const auto active_it = m_window_active_tab_map.find(tab.window_id.value);
        const bool is_active = active_it != m_window_active_tab_map.end()
            && active_it->second == tab.id.value;
        onCreated.notify(make_tab_object(tab, is_active, incognito, "loading"));
    }

    if(change.updated_uri || change.updated_name || change.updated_is_pinned || change.updated_is_suspended) {
        for(const auto& tab : change.updated) {
            m_tab_window_map[tab.id.value] = tab.window_id.value;
            v2::TabsUpdatedChangeInfoStorage info;
            if(change.updated_uri) info.url = tab.uri;
            if(change.updated_name) info.title = tab.name;
            if(change.updated_is_pinned) info.pinned = tab.is_pinned;
            if(change.updated_is_suspended) info.discarded = tab.is_suspended;
            const auto status_it = m_tab_status_map.find(tab.id.value);
            const std::string status = status_it != m_tab_status_map.end()
                ? status_it->second : std::string("complete");
            const auto active_it = m_window_active_tab_map.find(tab.window_id.value);
            const bool is_active = active_it != m_window_active_tab_map.end()
                && active_it->second == tab.id.value;
            const int tab_id_int = static_cast<int>(tab.id.value);
            onUpdated.notify(
                tab_id_int,
                v2::from_storage(info),
                make_tab_object(tab, is_active, incognito, status));
        }
    }

    for(const auto& deleted_id : change.deleted) {
        int window_id = 0;
        if(auto it = m_tab_window_map.find(deleted_id.value); it != m_tab_window_map.end()) {
            window_id = static_cast<int>(it->second);
            m_tab_window_map.erase(it);
        }
        m_tab_status_map.erase(deleted_id.value);
        v2::TabsRemovedInfoStorage removed_info;
        removed_info.windowId = window_id;
        removed_info.isWindowClosing = false;
        const int tab_id_int = static_cast<int>(deleted_id.value);
        onRemoved.notify(tab_id_int, v2::from_storage(removed_info));
    }
}

void
TabsV2Impl::on_core_windows_change(const orion::WindowsChange& change)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) return;
    const orion::ProfileId pid = world->runtime()->profile_id();

    if(change.updated_selected_tab_id) {
        for(const auto& win : change.updated) {
            if(win.profile_id != pid) continue;
            if(win.selected_tab_id.value == 0) continue;
            auto prev_it = m_window_active_tab_map.find(win.id.value);
            std::optional<int> previous_tab_id;
            if(prev_it != m_window_active_tab_map.end()) {
                if(prev_it->second == win.selected_tab_id.value) {
                    continue;
                }
                previous_tab_id = static_cast<int>(prev_it->second);
            }
            m_window_active_tab_map[win.id.value] = win.selected_tab_id.value;
            v2::TabsActivatedInfoStorage info;
            info.tabId = static_cast<int>(win.selected_tab_id.value);
            info.windowId = static_cast<int>(win.id.value);
            info.previousTabId = previous_tab_id;
            onActivated.notify(v2::from_storage(info));
        }
    }

    for(const auto& deleted_win : change.deleted) {
        m_window_active_tab_map.erase(deleted_win.id.value);
    }
}

void
TabsV2Impl::notify_tab_updated(
    int64_t tab_id,
    const std::optional<std::string>& status,
    const std::optional<std::string>& url,
    const std::optional<std::string>& title)
{
    if(tab_id <= 0) return;
    if(status) {
        m_tab_status_map[tab_id] = *status;
    }
    notify_tab_updated_async(m_profile_world, tab_id, status, url, title);
}

detached_task
TabsV2Impl::notify_tab_updated_async(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    int64_t tab_id,
    std::optional<std::string> status,
    std::optional<std::string> url,
    std::optional<std::string> title)
{
    auto world = profile_world.lock();
    if(!world || !world->runtime()) co_return;
    auto* api = &world->core_api();
    const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
    world.reset();

    const auto tabs_reply = co_await async(
        invoke(api, &orion::CoreApi::get_tabs),
        std::vector<orion::TabId>{orion::TabId(tab_id)});
    world = profile_world.lock();
    auto* runtime = world
        ? static_cast<WebExtensionsRuntimeImpl*>(world->runtime())
        : nullptr;
    if(!runtime) co_return;

    auto* self = static_cast<TabsV2Impl*>(runtime);
    orion::TabDto dto;
    if(!tabs_reply.tabs.empty()) {
        dto = tabs_reply.tabs.front();
        self->m_tab_window_map[dto.id.value] = dto.window_id.value;
    } else {
        dto.id = orion::TabId(tab_id);
        if(auto it = self->m_tab_window_map.find(tab_id); it != self->m_tab_window_map.end()) {
            dto.window_id = orion::WindowId(it->second);
        }
    }
    if(url && !url->empty()) dto.uri = *url;
    if(title && !title->empty()) dto.name = *title;

    v2::TabsUpdatedChangeInfoStorage info;
    info.status = status;
    info.url = url;
    info.title = title;

    const auto active_it = self->m_window_active_tab_map.find(dto.window_id.value);
    const bool is_active = active_it != self->m_window_active_tab_map.end()
        && active_it->second == dto.id.value;
    const std::string effective_status = status.value_or(
        self->m_tab_status_map.contains(tab_id) ? self->m_tab_status_map[tab_id] : std::string("complete"));
    const int tab_id_int = static_cast<int>(tab_id);
    self->onUpdated.notify(
        tab_id_int,
        v2::from_storage(info),
        make_tab_object(dto, is_active, incognito, effective_status));
    co_return;
}

detached_task
TabsV2Impl::resolve_target_tab_and_run(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    std::optional<int> requested_tab_id,
    std::optional<int64_t> fallback_active_tab_id,
    std::function<void(std::optional<int64_t> tab_id)> callback)
{
    if(requested_tab_id && *requested_tab_id > 0) {
        callback(static_cast<int64_t>(*requested_tab_id));
        co_return;
    }
    if(fallback_active_tab_id && *fallback_active_tab_id > 0) {
        callback(*fallback_active_tab_id);
        co_return;
    }
    auto world = profile_world.lock();
    if(!world || !world->runtime()) {
        callback(std::nullopt);
        co_return;
    }
    auto* api = &world->core_api();
    const orion::ProfileId pid = world->runtime()->profile_id();
    world.reset();

    const auto selected_reply = co_await async(
        invoke(api, &orion::CoreApi::get_selected_window_id), pid);
    if(!selected_reply.window_exists) {
        callback(std::nullopt);
        co_return;
    }
    const auto windows_reply = co_await async(
        invoke(api, &orion::CoreApi::get_windows),
        std::vector<orion::WindowId>{selected_reply.window_id});
    if(windows_reply.windows.empty() || windows_reply.windows.front().selected_tab_id.value == 0) {
        callback(std::nullopt);
        co_return;
    }
    callback(windows_reply.windows.front().selected_tab_id.value);
    co_return;
}

void
TabsV2Impl::get(v2::Promise<rfl::Generic> promise, const int& tab_id)
{
    auto profile_world = m_profile_world.lock();
    if(!profile_world) {
        promise.reject("Profile world is unavailable");
        return;
    }
    auto* runtime = profile_world->runtime();
    const bool incognito = runtime && runtime->private_mode() == orion::PrivateMode::yes;
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    const std::string status = m_tab_status_map.contains(tab_id)
        ? m_tab_status_map[tab_id] : std::string("complete");
    profile_world->core_api().get_tabs(
        {orion::TabId(tab_id)},
        [promise, tab_id, incognito, active_tab_id, status](orion::GetTabsReply reply) {
            if(reply.tabs.empty()) {
                promise.reject("No tab with id: " + std::to_string(tab_id));
                return;
            }
            const auto& tab = reply.tabs.front();
            const bool active = active_tab_id && *active_tab_id == tab.id.value;
            promise.resolve(make_tab_object(tab, active, incognito, status));
        });
}

void
TabsV2Impl::getCurrent(v2::Promise<rfl::Generic> promise)
{
    auto profile_world = m_profile_world.lock();
    if(!profile_world) {
        promise.resolve();
        return;
    }
    auto web_view_bridge = promise.webview().lock();
    if(!web_view_bridge) {
        promise.resolve();
        return;
    }
    const std::optional<int64_t> tab_id =
        web_view_bridge->web_view_tab_id();
    if(!tab_id) {
        promise.resolve();
        return;
    }

    auto* runtime = profile_world->runtime();
    const bool incognito = runtime && runtime->private_mode() == orion::PrivateMode::yes;
    rfl::Generic::Object tab;
    tab.insert(std::make_pair(std::string("id"), rfl::Generic(*tab_id)));
    if(auto win_id = web_view_bridge->web_view_window_id()) {
        tab.insert(std::make_pair(std::string("windowId"), rfl::Generic(*win_id)));
    }
    tab.insert(std::make_pair(
        std::string("url"),
        rfl::Generic(web_view_bridge->web_view_uri())));
    tab.insert(std::make_pair(std::string("incognito"), rfl::Generic(incognito)));
    promise.resolve(rfl::Generic(std::move(tab)));
}

void
TabsV2Impl::sendMessage(
    v2::Promise<rfl::Generic> promise,
    const int& tab_id,
    const rfl::Generic& message,
    const v2::TabsSendMessageOptions*)
{
    auto profile_world = m_profile_world.lock();
    auto* runtime = profile_world
        ? static_cast<WebExtensionsRuntimeImpl*>(profile_world->runtime())
        : nullptr;
    if(!runtime) {
        promise.reject("Extension runtime is unavailable");
        return;
    }
    static_cast<RuntimeImpl*>(runtime)->send_message_to_tab(
        std::move(promise), tab_id, message);
}

void
TabsV2Impl::getSelected(
    v2::Promise<rfl::Generic> promise,
    const int* window_id)
{
    v2::TabsQueryInfoStorage query_info;
    query_info.active = true;
    if(window_id && *window_id > 0) {
        query_info.windowId = *window_id;
    } else {
        query_info.currentWindow = true;
    }
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    auto profile_world = m_profile_world;
    [](std::weak_ptr<orion::bridge::ProfileWorld> pw,
       v2::Promise<rfl::Generic> p,
       v2::TabsQueryInfoStorage q,
       std::optional<int64_t> act_id) -> detached_task {
        auto world = pw.lock();
        if(!world || !world->runtime()) {
            p.reject("Profile world is unavailable");
            co_return;
        }
        auto* api = &world->core_api();
        const orion::ProfileId pid = world->runtime()->profile_id();
        const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
        world.reset();

        orion::WindowId target_win(0);
        if(q.windowId) {
            target_win = orion::WindowId(*q.windowId);
        } else {
            const auto sel = co_await async(invoke(api, &orion::CoreApi::get_selected_window_id), pid);
            if(sel.window_exists) target_win = sel.window_id;
        }
        if(target_win.value == 0) {
            p.reject("No active window");
            co_return;
        }
        const auto wins = co_await async(invoke(api, &orion::CoreApi::get_windows), std::vector<orion::WindowId>{target_win});
        if(wins.windows.empty()) {
            p.reject("Window not found");
            co_return;
        }
        orion::TabId sel_tab = wins.windows.front().selected_tab_id;
        if(sel_tab.value == 0 && act_id) sel_tab = orion::TabId(*act_id);
        const auto tabs = co_await async(invoke(api, &orion::CoreApi::get_tabs), std::vector<orion::TabId>{sel_tab});
        if(tabs.tabs.empty()) {
            p.reject("No active tab");
            co_return;
        }
        p.resolve(make_tab_object(tabs.tabs.front(), true, incognito));
        co_return;
    }(profile_world, std::move(promise), std::move(query_info), active_tab_id);
}

void
TabsV2Impl::getAllInWindow(
    v2::Promise<std::vector<rfl::Generic>> promise,
    const int* window_id)
{
    v2::TabsQueryInfoStorage query_info;
    if(window_id && *window_id > 0) {
        query_info.windowId = *window_id;
    } else {
        query_info.currentWindow = true;
    }
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    query_tabs(m_profile_world, std::move(promise), std::move(query_info), active_tab_id);
}

void
TabsV2Impl::create(
    v2::Promise<rfl::Generic> promise,
    const v2::TabsCreateProperties& create_properties)
{
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> caller_window_id = web_view_bridge
        ? web_view_bridge->web_view_window_id()
        : std::nullopt;
    create_tab_async(
        m_profile_world,
        std::move(promise),
        v2::to_storage(create_properties),
        caller_window_id);
}

detached_task
TabsV2Impl::create_tab_async(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<rfl::Generic> promise,
    v2::TabsCreatePropertiesStorage props,
    std::optional<int64_t> caller_window_id)
{
    auto world = profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        co_return;
    }
    auto* api = &world->core_api();
    const orion::ProfileId profile_id = world->runtime()->profile_id();
    const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
    auto extension = world->runtime()->extension_for_id(orion::ExtensionId(promise.extension_id()));
    world.reset();

    orion::WindowId target_window_id(0);
    if(props.windowId && *props.windowId > 0) {
        target_window_id = orion::WindowId(*props.windowId);
    } else if(caller_window_id && *caller_window_id > 0) {
        target_window_id = orion::WindowId(*caller_window_id);
    } else {
        const auto selected = co_await async(
            invoke(api, &orion::CoreApi::get_selected_window_id), profile_id);
        if(selected.window_exists) {
            target_window_id = selected.window_id;
        }
    }

    if(target_window_id.value == 0) {
        const auto windows_reply = co_await async(
            invoke(api, &orion::CoreApi::get_windows_by_query), profile_id);
        if(!windows_reply.windows.empty()) {
            target_window_id = windows_reply.windows.front().id;
        }
    }

    if(target_window_id.value == 0) {
        promise.reject("No browser window available to create tab");
        co_return;
    }

    orion::CreateTabQuery query;
    query.window_id = target_window_id;
    query.uri = props.url
        ? resolve_extension_url(extension.get(), *props.url)
        : std::string("about:blank");
    if(props.title) {
        query.name = *props.title;
    }
    query.is_pinned = props.pinned.value_or(false);
    query.is_suspended = props.discarded.value_or(false);

    const auto create_reply = co_await async(
        invoke(api, &orion::CoreApi::create_tab), query);
    if(create_reply.err) {
        promise.reject(create_reply.err.message());
        co_return;
    }

    const bool make_active = props.active.value_or(props.selected.value_or(true));
    if(make_active) {
        orion::UpdateWindowQuery win_update;
        win_update.id = target_window_id;
        win_update.selected_tab_id = create_reply.id;
        win_update.update_selected_tab_id = true;
        co_await async(invoke(api, &orion::CoreApi::update_window), win_update);

        if(auto w = profile_world.lock()) {
            if(auto* rt = w->runtime(); rt && rt->platform_bridge().activate_tab) {
                rt->platform_bridge().activate_tab(create_reply.id.value);
            }
        }
    }

    if(props.muted && *props.muted) {
        if(auto w = profile_world.lock()) {
            if(auto* rt = w->runtime(); rt && rt->platform_bridge().set_tab_muted) {
                rt->platform_bridge().set_tab_muted(create_reply.id.value, true);
            }
        }
    }

    const auto tabs_reply = co_await async(
        invoke(api, &orion::CoreApi::get_tabs),
        std::vector<orion::TabId>{create_reply.id});
    if(tabs_reply.tabs.empty()) {
        orion::TabDto fallback;
        fallback.id = create_reply.id;
        fallback.window_id = target_window_id;
        fallback.uri = query.uri;
        fallback.name = query.name;
        fallback.is_pinned = query.is_pinned;
        fallback.is_suspended = query.is_suspended;
        promise.resolve(make_tab_object(fallback, make_active, incognito, "loading"));
        co_return;
    }

    promise.resolve(make_tab_object(tabs_reply.tabs.front(), make_active, incognito, "loading"));
    co_return;
}

void
TabsV2Impl::duplicate(
    v2::Promise<rfl::Generic> promise,
    const int& tab_id,
    const v2::TabsDuplicateProperties* duplicate_properties)
{
    const bool make_active = duplicate_properties && duplicate_properties->active
        ? *duplicate_properties->active
        : true;
    duplicate_tab_async(m_profile_world, std::move(promise), tab_id, make_active);
}

void
TabsV2Impl::duplicateCallback(
    v2::Promise<rfl::Generic> promise,
    const int& tab_id)
{
    duplicate_tab_async(m_profile_world, std::move(promise), tab_id, true);
}

detached_task
TabsV2Impl::duplicate_tab_async(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<rfl::Generic> promise,
    int tab_id,
    bool make_active)
{
    auto world = profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        co_return;
    }
    auto* api = &world->core_api();
    const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
    world.reset();

    orion::DuplicateTabQuery query;
    query.id = orion::TabId(tab_id);
    const auto reply = co_await async(
        invoke(api, &orion::CoreApi::duplicate_tab), query);
    if(reply.err) {
        promise.reject(reply.err.message());
        co_return;
    }

    if(make_active) {
        orion::UpdateWindowQuery win_update;
        win_update.id = reply.new_tab.window_id;
        win_update.selected_tab_id = reply.new_tab.id;
        win_update.update_selected_tab_id = true;
        co_await async(invoke(api, &orion::CoreApi::update_window), win_update);

        if(auto w = profile_world.lock()) {
            if(auto* rt = w->runtime(); rt && rt->platform_bridge().activate_tab) {
                rt->platform_bridge().activate_tab(reply.new_tab.id.value);
            }
        }
    }

    promise.resolve(make_tab_object(reply.new_tab, make_active, incognito));
    co_return;
}

void
TabsV2Impl::update(
    v2::Promise<rfl::Generic> promise,
    const int* tab_id,
    const v2::TabsUpdateProperties& update_properties)
{
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    std::optional<int> requested_tab_id;
    if(tab_id) requested_tab_id = *tab_id;
    update_tab_async(
        m_profile_world,
        std::move(promise),
        requested_tab_id,
        v2::to_storage(update_properties),
        active_tab_id);
}

detached_task
TabsV2Impl::update_tab_async(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<rfl::Generic> promise,
    std::optional<int> requested_tab_id,
    v2::TabsUpdatePropertiesStorage props,
    std::optional<int64_t> active_tab_id)
{
    auto world = profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        co_return;
    }
    auto* api = &world->core_api();
    const orion::ProfileId profile_id = world->runtime()->profile_id();
    const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
    auto extension = world->runtime()->extension_for_id(orion::ExtensionId(promise.extension_id()));
    world.reset();

    int64_t target_tab_id = 0;
    if(requested_tab_id && *requested_tab_id > 0) {
        target_tab_id = *requested_tab_id;
    } else if(active_tab_id && *active_tab_id > 0) {
        target_tab_id = *active_tab_id;
    } else {
        const auto selected = co_await async(
            invoke(api, &orion::CoreApi::get_selected_window_id), profile_id);
        if(selected.window_exists) {
            const auto wins = co_await async(
                invoke(api, &orion::CoreApi::get_windows),
                std::vector<orion::WindowId>{selected.window_id});
            if(!wins.windows.empty()) {
                target_tab_id = wins.windows.front().selected_tab_id.value;
            }
        }
    }

    if(target_tab_id <= 0) {
        promise.reject("No tab found to update");
        co_return;
    }

    const auto existing_reply = co_await async(
        invoke(api, &orion::CoreApi::get_tabs),
        std::vector<orion::TabId>{orion::TabId(target_tab_id)});
    if(existing_reply.tabs.empty()) {
        promise.reject("No tab with id: " + std::to_string(target_tab_id));
        co_return;
    }

    orion::TabDto tab = existing_reply.tabs.front();
    orion::UpdateTabQuery update_query;
    update_query.id = tab.id;
    bool has_db_update = false;

    std::optional<std::string> resolved_url;
    if(props.url) {
        resolved_url = resolve_extension_url(extension.get(), *props.url);
        update_query.uri = *resolved_url;
        update_query.update_uri = true;
        tab.uri = *resolved_url;
        has_db_update = true;
    }
    if(props.pinned) {
        update_query.window_id = tab.window_id;
        update_query.is_pinned = *props.pinned;
        update_query.update_is_pinned = true;
        tab.is_pinned = *props.pinned;
        has_db_update = true;
    }
    if(has_db_update) {
        const auto err = co_await async(
            invoke(api, &orion::CoreApi::update_tab), update_query);
        if(err) {
            promise.reject(err.message());
            co_return;
        }
    }

    const bool activate = props.active.value_or(false)
        || props.selected.value_or(false)
        || props.highlighted.value_or(false);
    if(activate) {
        orion::UpdateWindowQuery win_update;
        win_update.id = tab.window_id;
        win_update.selected_tab_id = tab.id;
        win_update.update_selected_tab_id = true;
        co_await async(invoke(api, &orion::CoreApi::update_window), win_update);
    }

    if(auto w = profile_world.lock()) {
        if(auto* rt = w->runtime()) {
            const auto& bridge = rt->platform_bridge();
            if(resolved_url && bridge.load_tab_url) {
                bridge.load_tab_url(target_tab_id, *resolved_url);
            }
            if(activate && bridge.activate_tab) {
                bridge.activate_tab(target_tab_id);
            }
            if(props.muted && bridge.set_tab_muted) {
                bridge.set_tab_muted(target_tab_id, *props.muted);
            }
        }
    }

    const bool is_active = activate || (active_tab_id && *active_tab_id == target_tab_id);
    promise.resolve(make_tab_object(tab, is_active, incognito));
    co_return;
}

void
TabsV2Impl::move(
    v2::Promise<rfl::Generic> promise,
    const rfl::Generic& tab_ids_generic,
    const v2::TabsMoveProperties& move_properties)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        return;
    }
    const auto ids = extract_tab_ids(tab_ids_generic);
    if(ids.empty()) {
        promise.reject("No tab ids provided");
        return;
    }
    const bool is_array = std::holds_alternative<rfl::Generic::Array>(tab_ids_generic.variant());
    const std::optional<int> target_win = move_properties.windowId
        ? std::optional<int>(*move_properties.windowId)
        : std::nullopt;
    const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
    auto profile_world = m_profile_world;

    [](std::weak_ptr<orion::bridge::ProfileWorld> pw,
       v2::Promise<rfl::Generic> p,
       std::vector<int64_t> tab_ids,
       std::optional<int> win_id,
       bool return_array,
       bool is_incognito) -> detached_task {
        auto w = pw.lock();
        if(!w) {
            p.reject("Profile world is unavailable");
            co_return;
        }
        auto* api = &w->core_api();
        w.reset();

        std::vector<orion::TabId> query_ids;
        for(int64_t id : tab_ids) query_ids.push_back(orion::TabId(id));
        const auto existing = co_await async(invoke(api, &orion::CoreApi::get_tabs), query_ids);
        if(win_id) {
            for(const auto& tab : existing.tabs) {
                orion::UpdateTabQuery uq;
                uq.id = tab.id;
                uq.window_id = orion::WindowId(*win_id);
                uq.update_window_id = true;
                co_await async(invoke(api, &orion::CoreApi::update_tab), uq);
            }
        }
        const auto updated = co_await async(invoke(api, &orion::CoreApi::get_tabs), query_ids);
        if(return_array) {
            rfl::Generic::Array arr;
            for(const auto& tab : updated.tabs) {
                arr.push_back(make_tab_object(tab, false, is_incognito));
            }
            p.resolve(rfl::Generic(std::move(arr)));
        } else if(!updated.tabs.empty()) {
            p.resolve(make_tab_object(updated.tabs.front(), false, is_incognito));
        } else {
            p.reject("Tab not found");
        }
        co_return;
    }(profile_world, std::move(promise), ids, target_win, is_array, incognito);
}

void
TabsV2Impl::reload(
    v2::Promise<void> promise,
    const int* tab_id,
    const v2::TabsReloadProperties* reload_properties)
{
    const bool bypass_cache = reload_properties && reload_properties->bypassCache
        ? *reload_properties->bypassCache
        : false;
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    std::optional<int> requested;
    if(tab_id) requested = *tab_id;

    resolve_target_tab_and_run(
        m_profile_world,
        requested,
        active_tab_id,
        [profile_world = m_profile_world, promise, bypass_cache](std::optional<int64_t> resolved_tab_id) {
            if(!resolved_tab_id) {
                promise.reject("No active tab to reload");
                return;
            }
            auto world = profile_world.lock();
            if(!world || !world->runtime()) {
                promise.reject("Profile world is unavailable");
                return;
            }
            const auto& bridge = world->runtime()->platform_bridge();
            if(bridge.reload_tab && bridge.reload_tab(*resolved_tab_id, bypass_cache)) {
                promise.resolve();
                return;
            }
            promise.resolve();
        });
}

void
TabsV2Impl::remove(
    v2::Promise<void> promise,
    const rfl::Generic& tab_ids_generic)
{
    auto world = m_profile_world.lock();
    if(!world) {
        promise.reject("Profile world is unavailable");
        return;
    }
    const auto raw_ids = extract_tab_ids(tab_ids_generic);
    if(raw_ids.empty()) {
        promise.resolve();
        return;
    }
    std::vector<orion::TabId> ids;
    ids.reserve(raw_ids.size());
    for(int64_t id : raw_ids) {
        ids.push_back(orion::TabId(id));
    }
    world->core_api().delete_tabs(
        ids,
        [promise](orion::Error err) {
            if(err) {
                promise.reject(err.message());
            } else {
                promise.resolve();
            }
        });
}

void
TabsV2Impl::captureVisibleTab(
    v2::Promise<std::string> promise,
    const int* window_id,
    const v2::TabsImageDetails* options)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        return;
    }
    const auto& bridge = world->runtime()->platform_bridge();
    if(!bridge.capture_visible_tab) {
        promise.reject("captureVisibleTab is not supported in this host");
        return;
    }

    std::optional<int64_t> target_window_id;
    if(window_id && *window_id > 0) {
        target_window_id = *window_id;
    } else if(auto wb = promise.webview().lock()) {
        target_window_id = wb->web_view_window_id();
    }

    const std::string format = (options && options->format && !options->format->empty())
        ? *options->format
        : std::string("png");
    const int quality = (options && options->quality)
        ? *options->quality
        : 92;

    bridge.capture_visible_tab(
        target_window_id,
        format,
        quality,
        [promise](std::optional<std::string> data_url, std::optional<std::string> error) {
            if(error && !error->empty()) {
                promise.reject(*error);
            } else if(data_url) {
                promise.resolve(*data_url);
            } else {
                promise.reject("Failed to capture visible tab");
            }
        });
}

void
TabsV2Impl::executeScript(
    v2::Promise<std::vector<rfl::Generic>> promise,
    const int* tab_id,
    const v2::TabsInjectDetails& details)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        return;
    }
    auto extension = world->runtime()->extension_for_id(orion::ExtensionId(promise.extension_id()));
    if(!extension) {
        promise.reject("Extension is not loaded");
        return;
    }

    std::string source;
    std::string source_uri;
    if(details.file && !details.file->empty()) {
        auto loaded = load_extension_text_resource(*extension, *details.file);
        if(!loaded) {
            promise.reject("Could not load file: " + *details.file);
            return;
        }
        source = std::move(*loaded);
        source_uri = resolve_extension_url(extension.get(), *details.file);
    } else if(details.code) {
        source = *details.code;
        source_uri = extension->resources().scheme() + "://" + extension->extension_id().value + "/tabs_execute_script.js";
    } else {
        promise.reject("tabs.executeScript requires either code or file");
        return;
    }

    const std::string script_world = "WebExtensionContentScript:" + promise.extension_id();
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    std::optional<int> requested;
    if(tab_id) requested = *tab_id;

    resolve_target_tab_and_run(
        m_profile_world,
        requested,
        active_tab_id,
        [profile_world = m_profile_world, promise, source = std::move(source),
         script_world, source_uri = std::move(source_uri)](std::optional<int64_t> resolved_tab_id) {
            if(!resolved_tab_id) {
                promise.reject("No active tab for executeScript");
                return;
            }
            auto locked = profile_world.lock();
            if(!locked || !locked->runtime()) {
                promise.reject("Profile world is unavailable");
                return;
            }
            const auto& bridge = locked->runtime()->platform_bridge();
            if(!bridge.evaluate_script) {
                promise.reject("Script execution is unavailable in this host");
                return;
            }
            bridge.evaluate_script(
                *resolved_tab_id,
                source,
                script_world,
                source_uri,
                [promise](std::optional<std::string> result_json, std::optional<std::string> error) {
                    if(error && !error->empty()) {
                        promise.reject(*error);
                        return;
                    }
                    std::vector<rfl::Generic> results;
                    if(result_json && !result_json->empty()) {
                        if(auto parsed = rfl::json::read<rfl::Generic>(*result_json)) {
                            results.push_back(std::move(*parsed));
                        } else {
                            results.push_back(rfl::Generic());
                        }
                    } else {
                        results.push_back(rfl::Generic());
                    }
                    promise.resolve(results);
                });
        });
}

void
TabsV2Impl::insertCSS(
    v2::Promise<void> promise,
    const int* tab_id,
    const v2::TabsInjectDetails& details)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        return;
    }
    auto extension = world->runtime()->extension_for_id(orion::ExtensionId(promise.extension_id()));
    if(!extension) {
        promise.reject("Extension is not loaded");
        return;
    }

    std::string css;
    std::optional<std::string> file_opt;
    std::optional<std::string> code_opt;
    if(details.file && !details.file->empty()) {
        file_opt = *details.file;
        auto loaded = load_extension_text_resource(*extension, *details.file);
        if(!loaded) {
            promise.reject("Could not load CSS file: " + *details.file);
            return;
        }
        css = std::move(*loaded);
    } else if(details.code) {
        code_opt = *details.code;
        css = *details.code;
    } else {
        promise.reject("tabs.insertCSS requires either code or file");
        return;
    }

    const std::string style_id = make_css_style_id(promise.extension_id(), file_opt, code_opt);
    const bool user_origin = details.cssOrigin && *details.cssOrigin == "user";
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    std::optional<int> requested;
    if(tab_id) requested = *tab_id;

    resolve_target_tab_and_run(
        m_profile_world,
        requested,
        active_tab_id,
        [profile_world = m_profile_world, promise, style_id, css = std::move(css), user_origin](
            std::optional<int64_t> resolved_tab_id) {
            if(!resolved_tab_id) {
                promise.reject("No active tab for insertCSS");
                return;
            }
            auto locked = profile_world.lock();
            if(!locked || !locked->runtime()) {
                promise.reject("Profile world is unavailable");
                return;
            }
            const auto& bridge = locked->runtime()->platform_bridge();
            if(!bridge.insert_css) {
                promise.resolve();
                return;
            }
            bridge.insert_css(
                *resolved_tab_id,
                style_id,
                css,
                user_origin,
                [promise](std::optional<std::string> error) {
                    if(error && !error->empty()) {
                        promise.reject(*error);
                    } else {
                        promise.resolve();
                    }
                });
        });
}

void
TabsV2Impl::removeCSS(
    v2::Promise<void> promise,
    const int* tab_id,
    const v2::TabsRemoveCSSDetails& details)
{
    std::optional<std::string> file_opt;
    std::optional<std::string> code_opt;
    if(details.file && !details.file->empty()) file_opt = *details.file;
    if(details.code) code_opt = *details.code;
    if(!file_opt && !code_opt) {
        promise.reject("tabs.removeCSS requires either code or file");
        return;
    }
    const std::string style_id = make_css_style_id(promise.extension_id(), file_opt, code_opt);
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    std::optional<int> requested;
    if(tab_id) requested = *tab_id;

    resolve_target_tab_and_run(
        m_profile_world,
        requested,
        active_tab_id,
        [profile_world = m_profile_world, promise, style_id](std::optional<int64_t> resolved_tab_id) {
            if(!resolved_tab_id) {
                promise.reject("No active tab for removeCSS");
                return;
            }
            auto locked = profile_world.lock();
            if(!locked || !locked->runtime()) {
                promise.reject("Profile world is unavailable");
                return;
            }
            const auto& bridge = locked->runtime()->platform_bridge();
            if(!bridge.remove_css) {
                promise.resolve();
                return;
            }
            bridge.remove_css(
                *resolved_tab_id,
                style_id,
                [promise](std::optional<std::string> error) {
                    if(error && !error->empty()) {
                        promise.reject(*error);
                    } else {
                        promise.resolve();
                    }
                });
        });
}

void
TabsV2Impl::goBack(v2::Promise<void> promise, const int* tab_id)
{
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    std::optional<int> requested;
    if(tab_id) requested = *tab_id;
    resolve_target_tab_and_run(
        m_profile_world, requested, active_tab_id,
        [profile_world = m_profile_world, promise](std::optional<int64_t> resolved_tab_id) {
            if(!resolved_tab_id) {
                promise.reject("No active tab");
                return;
            }
            if(auto w = profile_world.lock(); w && w->runtime() && w->runtime()->platform_bridge().go_back) {
                w->runtime()->platform_bridge().go_back(*resolved_tab_id);
            }
            promise.resolve();
        });
}

void
TabsV2Impl::goForward(v2::Promise<void> promise, const int* tab_id)
{
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    std::optional<int> requested;
    if(tab_id) requested = *tab_id;
    resolve_target_tab_and_run(
        m_profile_world, requested, active_tab_id,
        [profile_world = m_profile_world, promise](std::optional<int64_t> resolved_tab_id) {
            if(!resolved_tab_id) {
                promise.reject("No active tab");
                return;
            }
            if(auto w = profile_world.lock(); w && w->runtime() && w->runtime()->platform_bridge().go_forward) {
                w->runtime()->platform_bridge().go_forward(*resolved_tab_id);
            }
            promise.resolve();
        });
}

void
TabsV2Impl::query(
    v2::Promise<std::vector<rfl::Generic>> promise,
    const v2::TabsQueryInfo& query_info)
{
    auto web_view_bridge = promise.webview().lock();
    const std::optional<int64_t> active_tab_id = web_view_bridge
        ? web_view_bridge->web_view_active_tab_id()
        : std::nullopt;
    query_tabs(m_profile_world, std::move(promise), v2::to_storage(query_info), active_tab_id);
}

detached_task
TabsV2Impl::query_tabs(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<std::vector<rfl::Generic>> promise,
    v2::TabsQueryInfoStorage query_info,
    std::optional<int64_t> active_tab_id)
{
    auto world = profile_world.lock();
    if(!world || !world->runtime()) {
        promise.resolve(std::vector<rfl::Generic>{});
        co_return;
    }

    auto* api = &world->core_api();
    const orion::ProfileId profile_id = world->runtime()->profile_id();
    const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
    world.reset();

    const bool only_active_shortcut =
        query_info.active && *query_info.active
        && active_tab_id.has_value()
        && !query_info.windowId.has_value();

    if(only_active_shortcut) {
        const auto tabs_reply = co_await async(
            invoke(api, &orion::CoreApi::get_tabs),
            std::vector<orion::TabId>{orion::TabId(*active_tab_id)});
        std::vector<rfl::Generic> results;
        for(const auto& tab : tabs_reply.tabs) {
            if(tab_matches_query(tab, true, query_info)) {
                results.push_back(make_tab_object(tab, true, incognito));
            }
        }
        promise.resolve(std::move(results));
        co_return;
    }

    const auto windows_reply = co_await async(
        invoke(api, &orion::CoreApi::get_windows_by_query), profile_id);
    if(windows_reply.windows.empty()) {
        promise.resolve(std::vector<rfl::Generic>{});
        co_return;
    }

    orion::WindowId current_window_id(0);
    if(query_info.currentWindow.value_or(false) || query_info.lastFocusedWindow.value_or(false)) {
        const auto selected_reply = co_await async(
            invoke(api, &orion::CoreApi::get_selected_window_id), profile_id);
        if(selected_reply.window_exists) {
            current_window_id = selected_reply.window_id;
        }
    }

    std::vector<rfl::Generic> results;
    for(const auto& window : windows_reply.windows) {
        if(query_info.windowId && *query_info.windowId != window.id.value) {
            continue;
        }
        if((query_info.currentWindow.value_or(false) || query_info.lastFocusedWindow.value_or(false))
            && current_window_id.value != 0
            && window.id != current_window_id) {
            continue;
        }

        orion::GetTabIdsQuery tab_query;
        tab_query.window_id = window.id;
        const auto tabs_reply = co_await async(
            invoke(api, &orion::CoreApi::get_tabs_by_query), tab_query);
        for(const auto& tab : tabs_reply.tabs) {
            const bool is_active = active_tab_id
                ? (*active_tab_id == tab.id.value)
                : (window.selected_tab_id == tab.id);
            if(tab_matches_query(tab, is_active, query_info)) {
                results.push_back(make_tab_object(tab, is_active, incognito));
            }
        }
    }

    promise.resolve(std::move(results));
    co_return;
}

} // namespace WebExtensions
