#include <core/webextensions/private/tabs_v2.h>
#include <core/webextensions/runtime_impl.h>

#include <algorithm>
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

rfl::Generic
TabsV2Impl::make_tab_object(
    const orion::TabDto& source,
    bool active,
    bool incognito)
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
    tab.insert(std::make_pair(std::string("status"), rfl::Generic(std::string("complete"))));
    return rfl::Generic(std::move(tab));
}

void
TabsV2Impl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = profile_world;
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
    profile_world->core_api().get_tabs(
        {orion::TabId(tab_id)},
        [promise, tab_id, incognito, active_tab_id](orion::GetTabsReply reply) {
            if(reply.tabs.empty()) {
                promise.reject("No tab with id: " + std::to_string(tab_id));
                return;
            }
            const auto& tab = reply.tabs.front();
            const bool active = active_tab_id && *active_tab_id == tab.id.value;
            promise.resolve(make_tab_object(tab, active, incognito));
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
