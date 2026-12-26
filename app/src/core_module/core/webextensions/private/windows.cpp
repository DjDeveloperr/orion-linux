#include <core/webextensions/private/windows.h>
#include <core/webextensions/private/tabs_v2.h>
#include <core/webextensions/runtime_impl.h>

#include <algorithm>

namespace WebExtensions {

namespace {

constexpr int kWindowIdCurrent = -2;

v2::WindowsWindowStorage
build_window_storage(
    const orion::WindowDto& dto,
    bool focused_fallback,
    bool incognito,
    const WebExtensionWindowGeometry* geom,
    std::optional<std::vector<rfl::Generic>> tabs)
{
    v2::WindowsWindowStorage w;
    w.id = static_cast<int>(dto.id.value);
    w.focused = (geom && geom->exists) ? geom->focused : focused_fallback;
    w.top = geom ? geom->top : std::nullopt;
    w.left = geom ? geom->left : std::nullopt;
    w.width = geom ? geom->width : std::nullopt;
    w.height = geom ? geom->height : std::nullopt;
    w.tabs = std::move(tabs);
    w.incognito = dto.is_private || incognito;
    w.type = "normal";
    w.state = (geom && geom->exists && !geom->state.empty()) ? geom->state : std::string("normal");
    w.alwaysOnTop = false;
    w.sessionId = std::nullopt;
    w.title = dto.name.empty() ? std::nullopt : std::optional<std::string>(dto.name);
    return w;
}

std::vector<std::string>
extract_urls_from_create_data(
    const WebExtension* extension,
    const std::optional<rfl::Generic>& url_field)
{
    std::vector<std::string> urls;
    if(!url_field || url_field->is_null()) {
        return urls;
    }
    if(const auto* single = std::get_if<std::string>(&url_field->variant())) {
        urls.push_back(TabsV2Impl::resolve_extension_url(extension, *single));
    } else if(const auto* arr = std::get_if<rfl::Generic::Array>(&url_field->variant())) {
        for(const auto& item : *arr) {
            if(const auto* s = std::get_if<std::string>(&item.variant())) {
                urls.push_back(TabsV2Impl::resolve_extension_url(extension, *s));
            }
        }
    }
    return urls;
}

} // namespace

std::string
WindowsImpl::script_source_for_extension(WebExtension*)
{
    return R"v2windows(
(function(){
    const implementations = window.__webextensions_v2_implementations__ =
        window.__webextensions_v2_implementations__ || {};

    implementations["Windows.WINDOW_ID_NONE"] = () => -1;
    implementations["Windows.WINDOW_ID_CURRENT"] = () => -2;
})();
)v2windows";
}

void
WindowsImpl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = profile_world;
}

void
WindowsImpl::initialize_observers()
{
    auto world = m_profile_world.lock();
    if(!world) return;
    if(!m_windows_change_observer) {
        m_windows_change_observer = world->core_api().windows_change().add_observer(
            [profile_world = m_profile_world](const orion::WindowsChange& change) {
                auto locked = profile_world.lock();
                auto* runtime = locked
                    ? static_cast<WebExtensionsRuntimeImpl*>(locked->runtime())
                    : nullptr;
                if(!runtime) return;
                static_cast<WindowsImpl*>(runtime)->on_core_windows_change(change);
            });
    }
}

void
WindowsImpl::cleanup()
{
    auto world = m_profile_world.lock();
    if(world && m_windows_change_observer) {
        world->core_api().windows_change().remove_observer(*m_windows_change_observer);
        m_windows_change_observer.reset();
    }
}

void
WindowsImpl::on_core_windows_change(const orion::WindowsChange& change)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) return;
    const orion::ProfileId pid = world->runtime()->profile_id();
    const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;

    for(const auto& win : change.created) {
        if(win.profile_id != pid) continue;
        WebExtensionWindowGeometry geom;
        if(world->runtime()->platform_bridge().get_window_geometry) {
            geom = world->runtime()->platform_bridge().get_window_geometry(win.id.value);
        }
        auto storage = build_window_storage(win, true, incognito, &geom, std::nullopt);
        onCreated.notify(v2::from_storage(storage));
    }

    for(const auto& deleted : change.deleted) {
        if(deleted.profile_id != pid) continue;
        const int deleted_id = static_cast<int>(deleted.id.value);
        onRemoved.notify(deleted_id);
    }
}

void
WindowsImpl::get(
    v2::Promise<v2::WindowsWindow> promise,
    const int& window_id,
    const v2::WindowsQueryOptions* query_options)
{
    const bool populate = query_options && query_options->populate && *query_options->populate;
    std::optional<int64_t> target_id;
    if(window_id == kWindowIdCurrent) {
        if(auto wb = promise.webview().lock()) {
            target_id = wb->web_view_window_id();
        }
    } else {
        target_id = window_id;
    }
    get_window_async(m_profile_world, std::move(promise), target_id, populate);
}

void
WindowsImpl::getCurrent(
    v2::Promise<v2::WindowsWindow> promise,
    const v2::WindowsQueryOptions* query_options)
{
    const bool populate = query_options && query_options->populate && *query_options->populate;
    std::optional<int64_t> target_id;
    if(auto wb = promise.webview().lock()) {
        target_id = wb->web_view_window_id();
    }
    get_window_async(m_profile_world, std::move(promise), target_id, populate);
}

void
WindowsImpl::getLastFocused(
    v2::Promise<v2::WindowsWindow> promise,
    const v2::WindowsQueryOptions* query_options)
{
    const bool populate = query_options && query_options->populate && *query_options->populate;
    get_window_async(m_profile_world, std::move(promise), std::nullopt, populate);
}

detached_task
WindowsImpl::get_window_async(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<v2::WindowsWindow> promise,
    std::optional<int64_t> target_window_id,
    bool populate)
{
    auto world = profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Browser window information is unavailable");
        co_return;
    }
    auto* api = &world->core_api();
    const orion::ProfileId profile_id = world->runtime()->profile_id();
    const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
    world.reset();

    orion::WindowId resolved_id(0);
    if(target_window_id && *target_window_id > 0) {
        resolved_id = orion::WindowId(*target_window_id);
    } else {
        const auto selected = co_await async(
            invoke(api, &orion::CoreApi::get_selected_window_id), profile_id);
        if(selected.window_exists) {
            resolved_id = selected.window_id;
        }
    }

    if(resolved_id.value == 0) {
        const auto all_wins = co_await async(
            invoke(api, &orion::CoreApi::get_windows_by_query), profile_id);
        if(!all_wins.windows.empty()) {
            resolved_id = all_wins.windows.front().id;
        }
    }

    if(resolved_id.value == 0) {
        promise.reject("No window found");
        co_return;
    }

    const auto wins_reply = co_await async(
        invoke(api, &orion::CoreApi::get_windows),
        std::vector<orion::WindowId>{resolved_id});
    if(wins_reply.windows.empty()) {
        promise.reject("No window with id: " + std::to_string(resolved_id.value));
        co_return;
    }
    const orion::WindowDto win = wins_reply.windows.front();

    std::optional<std::vector<rfl::Generic>> tabs;
    if(populate) {
        orion::GetTabIdsQuery tab_query;
        tab_query.window_id = win.id;
        const auto tabs_reply = co_await async(
            invoke(api, &orion::CoreApi::get_tabs_by_query), tab_query);
        std::vector<rfl::Generic> list;
        list.reserve(tabs_reply.tabs.size());
        for(const auto& tab : tabs_reply.tabs) {
            list.push_back(TabsV2Impl::make_tab_object(
                tab, win.selected_tab_id == tab.id, incognito));
        }
        tabs = std::move(list);
    }

    WebExtensionWindowGeometry geom;
    if(auto w = profile_world.lock(); w && w->runtime() && w->runtime()->platform_bridge().get_window_geometry) {
        geom = w->runtime()->platform_bridge().get_window_geometry(win.id.value);
    }

    const auto storage = build_window_storage(win, true, incognito, &geom, std::move(tabs));
    promise.resolve(v2::from_storage(storage));
    co_return;
}

void
WindowsImpl::getAll(
    v2::Promise<std::vector<v2::WindowsWindow>> promise,
    const v2::WindowsQueryOptions* query_options)
{
    v2::WindowsQueryOptionsStorage options;
    if(query_options) {
        options = v2::to_storage(*query_options);
    }
    get_all_windows_async(m_profile_world, std::move(promise), std::move(options));
}

detached_task
WindowsImpl::get_all_windows_async(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<std::vector<v2::WindowsWindow>> promise,
    v2::WindowsQueryOptionsStorage options)
{
    auto world = profile_world.lock();
    if(!world || !world->runtime()) {
        promise.resolve(std::vector<v2::WindowsWindow>{});
        co_return;
    }
    auto* api = &world->core_api();
    const orion::ProfileId profile_id = world->runtime()->profile_id();
    const bool incognito = world->runtime()->private_mode() == orion::PrivateMode::yes;
    world.reset();

    if(options.windowTypes && !options.windowTypes->empty()) {
        const auto& types = *options.windowTypes;
        if(std::find(types.begin(), types.end(), "normal") == types.end()) {
            promise.resolve(std::vector<v2::WindowsWindow>{});
            co_return;
        }
    }

    const auto selected_reply = co_await async(
        invoke(api, &orion::CoreApi::get_selected_window_id), profile_id);
    const auto windows_reply = co_await async(
        invoke(api, &orion::CoreApi::get_windows_by_query), profile_id);

    const bool populate = options.populate.value_or(false);
    std::vector<v2::WindowsWindowStorage> storages;
    storages.reserve(windows_reply.windows.size());

    for(const auto& win : windows_reply.windows) {
        std::optional<std::vector<rfl::Generic>> tabs;
        if(populate) {
            orion::GetTabIdsQuery tab_query;
            tab_query.window_id = win.id;
            const auto tabs_reply = co_await async(
                invoke(api, &orion::CoreApi::get_tabs_by_query), tab_query);
            std::vector<rfl::Generic> list;
            list.reserve(tabs_reply.tabs.size());
            for(const auto& tab : tabs_reply.tabs) {
                list.push_back(TabsV2Impl::make_tab_object(
                    tab, win.selected_tab_id == tab.id, incognito));
            }
            tabs = std::move(list);
        }

        WebExtensionWindowGeometry geom;
        if(auto w = profile_world.lock(); w && w->runtime() && w->runtime()->platform_bridge().get_window_geometry) {
            geom = w->runtime()->platform_bridge().get_window_geometry(win.id.value);
        }
        const bool is_focused = selected_reply.window_exists && selected_reply.window_id == win.id;
        storages.push_back(build_window_storage(win, is_focused, incognito, &geom, std::move(tabs)));
    }

    std::vector<v2::WindowsWindow> views;
    views.reserve(storages.size());
    for(const auto& s : storages) {
        views.push_back(v2::from_storage(s));
    }
    promise.resolve(views);
    co_return;
}

void
WindowsImpl::create(
    v2::Promise<v2::WindowsWindow> promise,
    const v2::WindowsCreateData* create_data)
{
    std::optional<v2::WindowsCreateDataStorage> stored;
    if(create_data) {
        stored = v2::to_storage(*create_data);
    }
    create_window_async(m_profile_world, std::move(promise), std::move(stored));
}

detached_task
WindowsImpl::create_window_async(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<v2::WindowsWindow> promise,
    std::optional<v2::WindowsCreateDataStorage> create_data)
{
    auto world = profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        co_return;
    }
    auto* api = &world->core_api();
    const orion::ProfileId profile_id = world->runtime()->profile_id();
    const bool incognito = (create_data && create_data->incognito.value_or(false))
        || (world->runtime()->private_mode() == orion::PrivateMode::yes);
    auto extension = world->runtime()->extension_for_id(orion::ExtensionId(promise.extension_id()));
    world.reset();

    orion::CreateWindowQuery win_query;
    win_query.profile_id = profile_id;
    win_query.is_tab_group = true;
    win_query.has_ui_window = true;
    win_query.is_private = incognito;

    const auto win_reply = co_await async(
        invoke(api, &orion::CoreApi::create_window), win_query);
    if(win_reply.err) {
        promise.reject(win_reply.err.message());
        co_return;
    }

    const orion::WindowId new_window_id = win_reply.id;
    std::vector<orion::TabId> created_tab_ids;

    if(create_data && create_data->tabId && *create_data->tabId > 0) {
        orion::UpdateTabQuery move_q;
        move_q.id = orion::TabId(*create_data->tabId);
        move_q.window_id = new_window_id;
        move_q.update_window_id = true;
        co_await async(invoke(api, &orion::CoreApi::update_tab), move_q);
        created_tab_ids.push_back(orion::TabId(*create_data->tabId));
    } else {
        auto urls = extract_urls_from_create_data(
            extension.get(),
            create_data ? create_data->url : std::nullopt);
        if(urls.empty()) {
            urls.push_back("about:blank");
        }
        for(const auto& url : urls) {
            orion::CreateTabQuery tab_q;
            tab_q.window_id = new_window_id;
            tab_q.uri = url;
            const auto tab_reply = co_await async(
                invoke(api, &orion::CoreApi::create_tab), tab_q);
            if(!tab_reply.err) {
                created_tab_ids.push_back(tab_reply.id);
            }
        }
    }

    if(!created_tab_ids.empty()) {
        orion::UpdateWindowQuery sel_q;
        sel_q.id = new_window_id;
        sel_q.selected_tab_id = created_tab_ids.front();
        sel_q.update_selected_tab_id = true;
        co_await async(invoke(api, &orion::CoreApi::update_window), sel_q);
    }

    const bool focused = create_data ? create_data->focused.value_or(true) : true;
    const std::string state = (create_data && create_data->state)
        ? *create_data->state
        : std::string("normal");
    const std::optional<int> width = create_data ? create_data->width : std::nullopt;
    const std::optional<int> height = create_data ? create_data->height : std::nullopt;

    if(focused) {
        orion::SetSelectedWindowIdQuery sel_win;
        sel_win.profile_id = profile_id;
        sel_win.window_id = new_window_id;
        co_await async(invoke(api, &orion::CoreApi::set_selected_window_id), sel_win);
    }

    if(auto w = profile_world.lock(); w && w->runtime() && w->runtime()->platform_bridge().open_window) {
        w->runtime()->platform_bridge().open_window(
            new_window_id.value, width, height, focused, state);
    }

    const auto wins_reply = co_await async(
        invoke(api, &orion::CoreApi::get_windows),
        std::vector<orion::WindowId>{new_window_id});
    orion::WindowDto win_dto;
    if(!wins_reply.windows.empty()) {
        win_dto = wins_reply.windows.front();
    } else {
        win_dto.id = new_window_id;
        win_dto.profile_id = profile_id;
        win_dto.is_private = incognito;
    }

    std::vector<rfl::Generic> tab_objs;
    if(!created_tab_ids.empty()) {
        const auto tabs_reply = co_await async(
            invoke(api, &orion::CoreApi::get_tabs), created_tab_ids);
        for(size_t i = 0; i < tabs_reply.tabs.size(); ++i) {
            tab_objs.push_back(TabsV2Impl::make_tab_object(
                tabs_reply.tabs[i], i == 0, incognito));
        }
    }

    WebExtensionWindowGeometry geom;
    geom.exists = true;
    geom.focused = focused;
    geom.width = width;
    geom.height = height;
    geom.state = state;

    const auto storage = build_window_storage(win_dto, focused, incognito, &geom, std::move(tab_objs));
    promise.resolve(v2::from_storage(storage));
    co_return;
}

void
WindowsImpl::update(
    v2::Promise<v2::WindowsWindow> promise,
    const int& window_id,
    const v2::WindowsUpdateInfo& update_info)
{
    std::optional<int64_t> caller_window_id;
    if(auto wb = promise.webview().lock()) {
        caller_window_id = wb->web_view_window_id();
    }
    update_window_async(
        m_profile_world,
        std::move(promise),
        window_id,
        v2::to_storage(update_info),
        caller_window_id);
}

detached_task
WindowsImpl::update_window_async(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<v2::WindowsWindow> promise,
    int requested_window_id,
    v2::WindowsUpdateInfoStorage update_info,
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
    world.reset();

    int64_t target_id = requested_window_id;
    if(target_id == kWindowIdCurrent) {
        if(caller_window_id && *caller_window_id > 0) {
            target_id = *caller_window_id;
        } else {
            const auto selected = co_await async(
                invoke(api, &orion::CoreApi::get_selected_window_id), profile_id);
            if(selected.window_exists) target_id = selected.window_id.value;
        }
    }

    if(target_id <= 0) {
        promise.reject("No window found to update");
        co_return;
    }

    if(update_info.focused && *update_info.focused) {
        orion::SetSelectedWindowIdQuery sel_win;
        sel_win.profile_id = profile_id;
        sel_win.window_id = orion::WindowId(target_id);
        co_await async(invoke(api, &orion::CoreApi::set_selected_window_id), sel_win);
    }

    WebExtensionWindowGeometry geom;
    if(auto w = profile_world.lock(); w && w->runtime()) {
        const auto& bridge = w->runtime()->platform_bridge();
        if(bridge.update_window) {
            bridge.update_window(
                target_id,
                update_info.width,
                update_info.height,
                update_info.focused,
                update_info.state);
        }
        if(bridge.get_window_geometry) {
            geom = bridge.get_window_geometry(target_id);
        }
    }

    const auto wins_reply = co_await async(
        invoke(api, &orion::CoreApi::get_windows),
        std::vector<orion::WindowId>{orion::WindowId(target_id)});
    if(wins_reply.windows.empty()) {
        promise.reject("No window with id: " + std::to_string(target_id));
        co_return;
    }

    const auto storage = build_window_storage(
        wins_reply.windows.front(),
        update_info.focused.value_or(true),
        incognito,
        &geom,
        std::nullopt);
    promise.resolve(v2::from_storage(storage));
    co_return;
}

void
WindowsImpl::remove(
    v2::Promise<void> promise,
    const int& window_id)
{
    std::optional<int64_t> caller_window_id;
    if(auto wb = promise.webview().lock()) {
        caller_window_id = wb->web_view_window_id();
    }
    remove_window_async(m_profile_world, std::move(promise), window_id, caller_window_id);
}

detached_task
WindowsImpl::remove_window_async(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<void> promise,
    int requested_window_id,
    std::optional<int64_t> caller_window_id)
{
    auto world = profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        co_return;
    }
    auto* api = &world->core_api();
    const orion::ProfileId profile_id = world->runtime()->profile_id();
    world.reset();

    int64_t target_id = requested_window_id;
    if(target_id == kWindowIdCurrent) {
        if(caller_window_id && *caller_window_id > 0) {
            target_id = *caller_window_id;
        } else {
            const auto selected = co_await async(
                invoke(api, &orion::CoreApi::get_selected_window_id), profile_id);
            if(selected.window_exists) target_id = selected.window_id.value;
        }
    }

    if(target_id <= 0) {
        promise.reject("No window found to remove");
        co_return;
    }

    if(auto w = profile_world.lock(); w && w->runtime() && w->runtime()->platform_bridge().close_window) {
        w->runtime()->platform_bridge().close_window(target_id);
    }

    const auto err = co_await async(
        invoke(api, &orion::CoreApi::close_window), orion::WindowId(target_id));
    if(err) {
        promise.reject(err.message());
        co_return;
    }
    promise.resolve();
    co_return;
}

} // namespace WebExtensions
