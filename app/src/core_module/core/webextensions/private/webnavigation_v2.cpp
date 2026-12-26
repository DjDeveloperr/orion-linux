#include <core/webextensions/private/webnavigation_v2.h>
#include <core/webextensions/runtime.h>

#include <common/src/uri.h>
#include <rfl/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>

namespace WebExtensions {

namespace {

double
now_timestamp_ms()
{
    using namespace std::chrono;
    return static_cast<double>(
        duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

std::string
to_lower_ascii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

bool
starts_with(const std::string& str, const std::string& prefix)
{
    return str.size() >= prefix.size() && str.compare(0, prefix.size(), prefix) == 0;
}

bool
ends_with(const std::string& str, const std::string& suffix)
{
    return str.size() >= suffix.size()
        && str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
}

const rfl::Generic*
find_prop(const rfl::Generic::Object& obj, const std::string& key)
{
    auto it = std::find_if(obj.begin(), obj.end(), [&](const auto& kv) {
        return kv.first == key;
    });
    return it == obj.end() ? nullptr : &it->second;
}

bool
matches_single_url_filter(const rfl::Generic::Object& filter, const std::string& url)
{
    const orion::Uri parsed = orion::Uri::parse_strict(url.c_str());
    const std::string scheme = to_lower_ascii(parsed.scheme());
    std::string auth = parsed.authority();
    if(const auto at = auth.rfind('@'); at != std::string::npos) {
        auth.erase(0, at + 1);
    }
    if(!auth.empty() && auth.front() == '[') {
        if(const auto close = auth.find(']'); close != std::string::npos) {
            auth = auth.substr(1, close - 1);
        }
    } else if(const auto colon = auth.rfind(':'); colon != std::string::npos) {
        auth.erase(colon);
    }
    const std::string host = to_lower_ascii(auth);
    const std::string path = parsed.path();

    if(const auto* v = find_prop(filter, "urlEquals")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(url != *s) return false;
        }
    }
    if(const auto* v = find_prop(filter, "urlContains")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(url.find(*s) == std::string::npos) return false;
        }
    }
    if(const auto* v = find_prop(filter, "urlPrefix")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(!starts_with(url, *s)) return false;
        }
    }
    if(const auto* v = find_prop(filter, "urlSuffix")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(!ends_with(url, *s)) return false;
        }
    }
    if(const auto* v = find_prop(filter, "hostEquals")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(host != to_lower_ascii(*s)) return false;
        }
    }
    if(const auto* v = find_prop(filter, "hostContains")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(host.find(to_lower_ascii(*s)) == std::string::npos) return false;
        }
    }
    if(const auto* v = find_prop(filter, "hostPrefix")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(!starts_with(host, to_lower_ascii(*s))) return false;
        }
    }
    if(const auto* v = find_prop(filter, "hostSuffix")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(!ends_with(host, to_lower_ascii(*s))) return false;
        }
    }
    if(const auto* v = find_prop(filter, "pathEquals")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(path != *s) return false;
        }
    }
    if(const auto* v = find_prop(filter, "pathContains")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(path.find(*s) == std::string::npos) return false;
        }
    }
    if(const auto* v = find_prop(filter, "pathPrefix")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(!starts_with(path, *s)) return false;
        }
    }
    if(const auto* v = find_prop(filter, "pathSuffix")) {
        if(const auto* s = std::get_if<std::string>(&v->get())) {
            if(!ends_with(path, *s)) return false;
        }
    }
    if(const auto* v = find_prop(filter, "schemes")) {
        if(const auto* arr = std::get_if<rfl::Generic::Array>(&v->get())) {
            bool any_scheme = false;
            for(const auto& item : *arr) {
                if(const auto* s = std::get_if<std::string>(&item.get())) {
                    if(scheme == to_lower_ascii(*s)) {
                        any_scheme = true;
                        break;
                    }
                }
            }
            if(!any_scheme) return false;
        }
    }
    return true;
}

bool
matches_event_registration_filter(const std::string& arguments_json, const std::string& url)
{
    if(arguments_json.empty() || arguments_json == "{}") {
        return true;
    }
    auto parsed = rfl::json::read<rfl::Generic>(arguments_json);
    if(!parsed) return true;
    const auto* root = std::get_if<rfl::Generic::Object>(&parsed->get());
    if(!root) return true;

    const rfl::Generic* filter_val = find_prop(*root, "filters");
    if(!filter_val) filter_val = find_prop(*root, "filter");
    if(!filter_val) return true;
    const auto* filter_obj = std::get_if<rfl::Generic::Object>(&filter_val->get());
    if(!filter_obj) return true;
    const rfl::Generic* url_arr_val = find_prop(*filter_obj, "url");
    if(!url_arr_val) return true;
    const auto* url_arr = std::get_if<rfl::Generic::Array>(&url_arr_val->get());
    if(!url_arr || url_arr->empty()) return true;

    for(const auto& entry : *url_arr) {
        if(const auto* obj = std::get_if<rfl::Generic::Object>(&entry.get())) {
            if(matches_single_url_filter(*obj, url)) {
                return true;
            }
        }
    }
    return false;
}

v2::WebNavigationFrameDetailsStorage
make_frame_details(
    int64_t tab_id,
    int frame_id,
    int parent_frame_id,
    const std::string& url,
    bool error_occurred,
    const std::string& document_id)
{
    v2::WebNavigationFrameDetailsStorage storage;
    storage.errorOccurred = error_occurred;
    storage.url = url;
    storage.parentFrameId = parent_frame_id;
    storage.frameId = frame_id;
    storage.tabId = static_cast<int>(tab_id);
    storage.processId = 0;
    if(!document_id.empty()) {
        storage.documentId = document_id;
    }
    storage.documentLifecycle = "active";
    storage.frameType = frame_id == 0 ? "outermost_frame" : "sub_frame";
    return storage;
}

template<typename ListenerT, typename DetailsT>
void
notify_webnavigation_listener(
    WebExtensionsRuntime* runtime,
    ListenerT& listener,
    const std::string& url,
    const DetailsT& details)
{
    if(!runtime) {
        listener.notify(details);
        return;
    }
    auto pred = [&url](orion::bridge::WebViewBridge&, const auto& registration) {
        return matches_event_registration_filter(registration.arguments_json, url);
    };
    for(const auto& weak_ext : runtime->get_extensions().value_or(WebExtensionList{})) {
        auto ext = weak_ext.lock();
        if(!ext) continue;
        listener.notify_extension_if(ext->extension_id().value, pred, details);
    }
}

} // namespace

void
WebNavigationV2Impl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = std::move(profile_world);
}

void
WebNavigationV2Impl::getFrame(
    v2::Promise<v2::WebNavigationFrameDetails> promise,
    const v2::WebNavigationGetFrameDetails& details)
{
    auto tab_it = m_frames.find(details.tabId);
    if(tab_it != m_frames.end()) {
        auto frame_it = tab_it->second.find(details.frameId);
        if(frame_it != tab_it->second.end()) {
            const FrameState& fs = frame_it->second;
            auto storage = make_frame_details(
                details.tabId, fs.frame_id, fs.parent_frame_id,
                fs.url, fs.error_occurred, fs.document_id);
            promise.resolve(v2::from_storage(storage));
            return;
        }
    }

    if(details.frameId == 0) {
        get_frame_fallback(m_profile_world, std::move(promise), details.tabId, details.frameId);
        return;
    }
    promise.resolve();
}

void
WebNavigationV2Impl::getAllFrames(
    v2::Promise<std::vector<v2::WebNavigationFrameDetails>> promise,
    const v2::WebNavigationGetAllFramesDetails& details)
{
    auto tab_it = m_frames.find(details.tabId);
    if(tab_it != m_frames.end() && !tab_it->second.empty()) {
        std::vector<v2::WebNavigationFrameDetailsStorage> storages;
        storages.reserve(tab_it->second.size());
        for(const auto& [fid, fs] : tab_it->second) {
            storages.push_back(make_frame_details(
                details.tabId, fs.frame_id, fs.parent_frame_id,
                fs.url, fs.error_occurred, fs.document_id));
        }
        std::vector<v2::WebNavigationFrameDetails> result;
        result.reserve(storages.size());
        for(const auto& s : storages) {
            result.push_back(v2::from_storage(s));
        }
        promise.resolve(result);
        return;
    }

    get_all_frames_fallback(m_profile_world, std::move(promise), details.tabId);
}

detached_task
WebNavigationV2Impl::get_frame_fallback(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<v2::WebNavigationFrameDetails> promise,
    int tab_id,
    int frame_id)
{
    auto world = profile_world.lock();
    if(!world) {
        promise.resolve();
        co_return;
    }
    auto* api = &world->core_api();
    world.reset();

    const auto reply = co_await async(
        invoke(api, &orion::CoreApi::get_tabs),
        std::vector<orion::TabId>{orion::TabId(tab_id)});
    if(reply.tabs.empty()) {
        promise.resolve();
        co_return;
    }
    const std::string& url = reply.tabs.front().uri;
    auto storage = make_frame_details(tab_id, frame_id, -1, url, false, "doc-0");
    promise.resolve(v2::from_storage(storage));
    co_return;
}

detached_task
WebNavigationV2Impl::get_all_frames_fallback(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
    v2::Promise<std::vector<v2::WebNavigationFrameDetails>> promise,
    int tab_id)
{
    auto world = profile_world.lock();
    if(!world) {
        promise.resolve(std::vector<v2::WebNavigationFrameDetails>{});
        co_return;
    }
    auto* api = &world->core_api();
    world.reset();

    const auto reply = co_await async(
        invoke(api, &orion::CoreApi::get_tabs),
        std::vector<orion::TabId>{orion::TabId(tab_id)});
    if(reply.tabs.empty()) {
        promise.resolve(std::vector<v2::WebNavigationFrameDetails>{});
        co_return;
    }
    auto storage = make_frame_details(
        tab_id, 0, -1, reply.tabs.front().uri, false, "doc-0");
    std::vector<v2::WebNavigationFrameDetails> result;
    result.push_back(v2::from_storage(storage));
    promise.resolve(result);
    co_return;
}

void
WebNavigationV2Impl::notify_navigation_event(
    WebExtensionNavigationPhase phase,
    int64_t tab_id,
    const std::string& url,
    int frame_id,
    int parent_frame_id,
    const std::string& error)
{
    if(tab_id <= 0) {
        return;
    }
    auto& tab_frames = m_frames[tab_id];
    if(phase == WebExtensionNavigationPhase::before_navigate && frame_id == 0) {
        tab_frames.clear();
    }
    FrameState& fs = tab_frames[frame_id];
    fs.frame_id = frame_id;
    fs.parent_frame_id = parent_frame_id;
    if(!url.empty()) {
        fs.url = url;
    }
    if(fs.document_id.empty() || phase == WebExtensionNavigationPhase::committed) {
        fs.document_id = "doc-" + std::to_string(m_next_document_seq++);
    }
    fs.error_occurred = (phase == WebExtensionNavigationPhase::error_occurred);

    auto world = m_profile_world.lock();
    auto* runtime = world ? world->runtime() : nullptr;
    const double ts = now_timestamp_ms();
    const std::string effective_url = !url.empty() ? url : fs.url;
    const std::string frame_type = frame_id == 0 ? "outermost_frame" : "sub_frame";

    switch(phase) {
    case WebExtensionNavigationPhase::before_navigate: {
        v2::WebNavigationEventDetailsStorage details;
        details.tabId = static_cast<int>(tab_id);
        details.url = effective_url;
        details.frameId = frame_id;
        details.parentFrameId = parent_frame_id;
        details.processId = 0;
        details.timeStamp = ts;
        details.documentId = fs.document_id;
        details.documentLifecycle = "active";
        details.frameType = frame_type;
        notify_webnavigation_listener(runtime, onBeforeNavigate, effective_url, v2::from_storage(details));
        break;
    }
    case WebExtensionNavigationPhase::committed: {
        v2::WebNavigationCommittedDetailsStorage details;
        details.tabId = static_cast<int>(tab_id);
        details.url = effective_url;
        details.frameId = frame_id;
        details.parentFrameId = parent_frame_id;
        details.processId = 0;
        details.timeStamp = ts;
        details.transitionType = "link";
        details.transitionQualifiers = {};
        details.documentId = fs.document_id;
        details.documentLifecycle = "active";
        details.frameType = frame_type;
        notify_webnavigation_listener(runtime, onCommitted, effective_url, v2::from_storage(details));
        break;
    }
    case WebExtensionNavigationPhase::dom_content_loaded: {
        v2::WebNavigationEventDetailsStorage details;
        details.tabId = static_cast<int>(tab_id);
        details.url = effective_url;
        details.frameId = frame_id;
        details.parentFrameId = parent_frame_id;
        details.processId = 0;
        details.timeStamp = ts;
        details.documentId = fs.document_id;
        details.documentLifecycle = "active";
        details.frameType = frame_type;
        notify_webnavigation_listener(runtime, onDOMContentLoaded, effective_url, v2::from_storage(details));
        break;
    }
    case WebExtensionNavigationPhase::completed: {
        v2::WebNavigationEventDetailsStorage details;
        details.tabId = static_cast<int>(tab_id);
        details.url = effective_url;
        details.frameId = frame_id;
        details.parentFrameId = parent_frame_id;
        details.processId = 0;
        details.timeStamp = ts;
        details.documentId = fs.document_id;
        details.documentLifecycle = "active";
        details.frameType = frame_type;
        notify_webnavigation_listener(runtime, onCompleted, effective_url, v2::from_storage(details));
        break;
    }
    case WebExtensionNavigationPhase::error_occurred: {
        v2::WebNavigationErrorDetailsStorage details;
        details.tabId = static_cast<int>(tab_id);
        details.url = effective_url;
        details.frameId = frame_id;
        details.parentFrameId = parent_frame_id;
        details.processId = 0;
        details.timeStamp = ts;
        details.error = error.empty() ? "net::ERR_FAILED" : error;
        details.documentId = fs.document_id;
        details.documentLifecycle = "active";
        details.frameType = frame_type;
        notify_webnavigation_listener(runtime, onErrorOccurred, effective_url, v2::from_storage(details));
        break;
    }
    }
}

void
WebNavigationV2Impl::remove_tab(int64_t tab_id)
{
    m_frames.erase(tab_id);
}

void
WebNavigationV2Impl::clear_all()
{
    m_frames.clear();
}

} // namespace WebExtensions
