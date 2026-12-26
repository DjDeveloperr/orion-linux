#include <core/webextensions/private/action_v2.h>
#include <core/webextensions/repository.h>
#include <core/webextensions/runtime_impl.h>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string_view>

namespace WebExtensions {

namespace {

std::optional<std::vector<uint8_t>>
decode_base64(std::string_view input)
{
    static constexpr int8_t kTable[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-2,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    };

    std::vector<uint8_t> out;
    out.reserve((input.size() * 3) / 4);
    uint32_t val = 0;
    int valb = -8;
    for(unsigned char c : input) {
        if(c == '\r' || c == '\n' || c == ' ' || c == '\t') continue;
        const int8_t d = kTable[c];
        if(d == -2) break; // '=' padding
        if(d < 0) return std::nullopt;
        val = (val << 6) + static_cast<uint32_t>(d);
        valb += 6;
        if(valb >= 0) {
            out.push_back(static_cast<uint8_t>((val >> valb) & 0xFFu));
            valb -= 8;
        }
    }
    return out;
}

std::optional<std::vector<uint8_t>>
decode_data_url(std::string_view uri)
{
    if(!uri.starts_with("data:")) {
        return std::nullopt;
    }
    const size_t comma = uri.find(',');
    if(comma == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view header = uri.substr(0, comma);
    const std::string_view payload = uri.substr(comma + 1);
    if(header.find(";base64") != std::string_view::npos) {
        return decode_base64(payload);
    }
    return std::vector<uint8_t>(payload.begin(), payload.end());
}

std::string
color_generic_to_css(const rfl::Generic& color)
{
    if(const auto* str = std::get_if<std::string>(&color.variant())) {
        return *str;
    }
    if(const auto* arr = std::get_if<rfl::Generic::Array>(&color.variant())) {
        if(arr->size() >= 3) {
            auto to_byte = [](const rfl::Generic& g) -> int {
                if(const auto* i = std::get_if<int64_t>(&g.variant())) {
                    return static_cast<int>(std::clamp<int64_t>(*i, 0, 255));
                }
                if(const auto* d = std::get_if<double>(&g.variant())) {
                    return static_cast<int>(std::clamp<double>(std::round(*d), 0.0, 255.0));
                }
                return 0;
            };
            const int r = to_byte((*arr)[0]);
            const int g = to_byte((*arr)[1]);
            const int b = to_byte((*arr)[2]);
            const int a = arr->size() >= 4 ? to_byte((*arr)[3]) : 255;
            std::ostringstream oss;
            oss << "rgba(" << r << "," << g << "," << b << ","
                << (static_cast<double>(a) / 255.0) << ")";
            return oss.str();
        }
    }
    return {};
}

std::optional<std::vector<uint8_t>>
resolve_icon_path_or_data(
    const WebExtension* extension,
    const rfl::Generic& value)
{
    auto load_single = [extension](const std::string& path) -> std::optional<std::vector<uint8_t>> {
        if(path.empty()) return std::nullopt;
        if(auto decoded = decode_data_url(path)) {
            return decoded;
        }
        if(!extension) return std::nullopt;
        std::string lookup_path = path;
        const std::string prefix = extension->resources().scheme() + "://" + extension->extension_id().value;
        if(lookup_path.starts_with(prefix)) {
            lookup_path = lookup_path.substr(prefix.size());
        }
        if(auto data = extension->resources().data_for_path(lookup_path)) {
            return std::vector<uint8_t>(data->data, data->data + data->datalen);
        }
        return std::nullopt;
    };

    if(const auto* single = std::get_if<std::string>(&value.variant())) {
        return load_single(*single);
    }
    if(const auto* obj = std::get_if<rfl::Generic::Object>(&value.variant())) {
        struct Candidate {
            int size;
            std::string path;
        };
        std::vector<Candidate> candidates;
        for(const auto& [key, val] : *obj) {
            const auto* p = std::get_if<std::string>(&val.variant());
            if(!p || p->empty()) continue;
            int size = 0;
            try {
                size = std::stoi(key);
            } catch(...) {
                size = 0;
            }
            candidates.push_back({size, *p});
        }
        std::stable_sort(candidates.begin(), candidates.end(),
            [](const Candidate& a, const Candidate& b) { return a.size > b.size; });
        for(const auto& candidate : candidates) {
            if(auto bytes = load_single(candidate.path)) {
                return bytes;
            }
        }
    }
    return std::nullopt;
}

std::optional<std::string>
resolve_popup_uri(const WebExtension* extension, const std::string& popup)
{
    if(popup.empty()) {
        return std::nullopt;
    }
    if(popup.find("://") != std::string::npos) {
        return popup;
    }
    if(!extension) {
        return popup;
    }
    std::string prefix = extension->resources().scheme() + "://" + extension->extension_id().value;
    if(popup.front() != '/') {
        prefix += '/';
    }
    return prefix + popup;
}

} // namespace

void
ActionV2Impl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = profile_world;
}

void
ActionV2Impl::notify_state_change(
    const std::string& extension_id,
    std::optional<int> tab_id)
{
    auto world = m_profile_world.lock();
    auto* runtime = world ? world->runtime() : nullptr;
    if(!runtime) return;
    if(auto state = action_state_for_extension(extension_id, tab_id)) {
        runtime->on_action_state_change(*state);
    }
}

void
ActionV2Impl::setTitle(
    v2::Promise<void> promise,
    const v2::ActionTitleDetails& details)
{
    const std::string ext_id = promise.extension_id();
    auto& state = m_states[ext_id];
    std::optional<int> tab_id;
    if(details.tabId) {
        state.tab_titles[*details.tabId] = details.title;
        tab_id = *details.tabId;
    } else {
        state.title = details.title;
    }
    notify_state_change(ext_id, tab_id);
    promise.resolve();
}

void
ActionV2Impl::getTitle(
    v2::Promise<std::string> promise,
    const v2::ActionTabDetails& details)
{
    const auto state_it = m_states.find(promise.extension_id());
    if(state_it != m_states.end()) {
        if(details.tabId) {
            if(const auto tab_it = state_it->second.tab_titles.find(*details.tabId);
               tab_it != state_it->second.tab_titles.end()) {
                promise.resolve(tab_it->second);
                return;
            }
        }
        if(state_it->second.title) {
            promise.resolve(*state_it->second.title);
            return;
        }
    }
    if(auto world = m_profile_world.lock()) {
        if(auto* runtime = world->runtime()) {
            if(auto ext = runtime->extension_for_id(orion::ExtensionId(promise.extension_id()))) {
                promise.resolve(ext->default_title().value_or(""));
                return;
            }
        }
    }
    promise.resolve("");
}

void
ActionV2Impl::setPopup(
    v2::Promise<void> promise,
    const v2::ActionPopupDetails& details)
{
    const std::string ext_id = promise.extension_id();
    auto& state = m_states[ext_id];
    std::optional<int> tab_id;
    if(details.tabId) {
        state.tab_popups[*details.tabId] = details.popup;
        tab_id = *details.tabId;
    } else {
        state.popup = details.popup;
    }
    notify_state_change(ext_id, tab_id);
    promise.resolve();
}

void
ActionV2Impl::getPopup(
    v2::Promise<std::string> promise,
    const v2::ActionTabDetails& details)
{
    const auto state_it = m_states.find(promise.extension_id());
    if(state_it != m_states.end()) {
        if(details.tabId) {
            if(const auto tab_it = state_it->second.tab_popups.find(*details.tabId);
               tab_it != state_it->second.tab_popups.end()) {
                promise.resolve(tab_it->second);
                return;
            }
        }
        if(state_it->second.popup) {
            promise.resolve(*state_it->second.popup);
            return;
        }
    }
    if(auto world = m_profile_world.lock()) {
        if(auto* runtime = world->runtime()) {
            if(auto ext = runtime->extension_for_id(orion::ExtensionId(promise.extension_id()))) {
                promise.resolve(ext->default_popup_uri().value_or(""));
                return;
            }
        }
    }
    promise.resolve("");
}

void
ActionV2Impl::setBadgeBackgroundColor(
    v2::Promise<void> promise,
    const v2::ActionBadgeBackgroundColorDetails& details)
{
    const std::string ext_id = promise.extension_id();
    auto& state = m_states[ext_id];
    const std::string css = color_generic_to_css(details.color);
    std::optional<int> tab_id;
    if(details.tabId) {
        state.tab_badge_colors[*details.tabId] = details.color;
        state.tab_badge_colors_css[*details.tabId] = css;
        tab_id = *details.tabId;
    } else {
        state.badge_color = details.color;
        state.badge_color_css = css;
    }
    notify_state_change(ext_id, tab_id);
    promise.resolve();
}

void
ActionV2Impl::getBadgeBackgroundColor(
    v2::Promise<rfl::Generic> promise,
    const v2::ActionTabDetails& details)
{
    const auto state_it = m_states.find(promise.extension_id());
    if(state_it != m_states.end()) {
        if(details.tabId) {
            if(const auto tab_it = state_it->second.tab_badge_colors.find(*details.tabId);
               tab_it != state_it->second.tab_badge_colors.end()) {
                promise.resolve(tab_it->second);
                return;
            }
        }
        if(!state_it->second.badge_color.is_null()) {
            promise.resolve(state_it->second.badge_color);
            return;
        }
    }
    rfl::Generic::Array default_color {
        rfl::Generic(0), rfl::Generic(0), rfl::Generic(0), rfl::Generic(0)
    };
    promise.resolve(rfl::Generic(std::move(default_color)));
}

void
ActionV2Impl::setBadgeText(
    v2::Promise<void> promise,
    const v2::ActionBadgeTextDetails& details)
{
    const std::string ext_id = promise.extension_id();
    auto& state = m_states[ext_id];
    std::optional<int> tab_id;
    if(details.tabId) {
        state.tab_badge_texts[*details.tabId] = details.text;
        tab_id = *details.tabId;
    } else {
        state.badge_text = details.text;
    }
    notify_state_change(ext_id, tab_id);
    promise.resolve();
}

void
ActionV2Impl::getBadgeText(
    v2::Promise<std::string> promise,
    const v2::ActionTabDetails& details)
{
    const auto state_it = m_states.find(promise.extension_id());
    if(state_it != m_states.end()) {
        if(details.tabId) {
            if(const auto tab_it = state_it->second.tab_badge_texts.find(*details.tabId);
               tab_it != state_it->second.tab_badge_texts.end()) {
                promise.resolve(tab_it->second);
                return;
            }
        }
        promise.resolve(state_it->second.badge_text);
        return;
    }
    promise.resolve("");
}

void
ActionV2Impl::setIcon(
    v2::Promise<void> promise,
    const v2::ActionSetIconDetails& details)
{
    const std::string ext_id = promise.extension_id();
    std::shared_ptr<WebExtension> extension;
    if(auto world = m_profile_world.lock()) {
        if(auto* runtime = world->runtime()) {
            extension = runtime->extension_for_id(orion::ExtensionId(ext_id));
        }
    }

    std::optional<std::vector<uint8_t>> icon_bytes;
    if(details.path && !details.path->is_null()) {
        icon_bytes = resolve_icon_path_or_data(extension.get(), *details.path);
    }
    if(!icon_bytes && details.imageData && !details.imageData->is_null()) {
        icon_bytes = resolve_icon_path_or_data(extension.get(), *details.imageData);
    }

    if(icon_bytes) {
        auto& state = m_states[ext_id];
        std::optional<int> tab_id;
        if(details.tabId) {
            state.tab_icons[*details.tabId] = std::move(*icon_bytes);
            tab_id = *details.tabId;
        } else {
            state.icon_data = std::move(*icon_bytes);
        }
        notify_state_change(ext_id, tab_id);
    }
    promise.resolve();
}

void
ActionV2Impl::enable(
    v2::Promise<void> promise,
    const int* tab_id)
{
    const std::string ext_id = promise.extension_id();
    auto& state = m_states[ext_id];
    std::optional<int> opt_tab;
    if(tab_id) {
        state.tab_enabled[*tab_id] = true;
        opt_tab = *tab_id;
    } else {
        state.enabled = true;
    }
    notify_state_change(ext_id, opt_tab);
    promise.resolve();
}

void
ActionV2Impl::disable(
    v2::Promise<void> promise,
    const int* tab_id)
{
    const std::string ext_id = promise.extension_id();
    auto& state = m_states[ext_id];
    std::optional<int> opt_tab;
    if(tab_id) {
        state.tab_enabled[*tab_id] = false;
        opt_tab = *tab_id;
    } else {
        state.enabled = false;
    }
    notify_state_change(ext_id, opt_tab);
    promise.resolve();
}

std::optional<std::string>
ActionV2Impl::effective_popup_uri(
    const std::string& extension_id,
    std::optional<int> tab_id) const
{
    std::shared_ptr<WebExtension> ext;
    if(auto world = m_profile_world.lock()) {
        if(auto* runtime = world->runtime()) {
            ext = runtime->extension_for_id(orion::ExtensionId(extension_id));
        }
    }
    if(const auto it = m_states.find(extension_id); it != m_states.end()) {
        if(tab_id) {
            if(const auto tab_it = it->second.tab_popups.find(*tab_id);
               tab_it != it->second.tab_popups.end()) {
                return resolve_popup_uri(ext.get(), tab_it->second);
            }
        }
        if(it->second.popup) {
            return resolve_popup_uri(ext.get(), *it->second.popup);
        }
    }
    return ext ? ext->default_popup_uri() : std::nullopt;
}

std::optional<WebExtensionActionState>
ActionV2Impl::action_state_for_extension(
    const std::string& extension_id,
    std::optional<int> tab_id) const
{
    std::shared_ptr<WebExtension> ext;
    if(auto world = m_profile_world.lock()) {
        if(auto* runtime = world->runtime()) {
            ext = runtime->extension_for_id(orion::ExtensionId(extension_id));
        }
    }
    const auto it = m_states.find(extension_id);
    if(!ext && it == m_states.end()) {
        return std::nullopt;
    }

    WebExtensionActionState result;
    result.extension_id = orion::ExtensionId(extension_id);
    result.tab_id = tab_id;
    if(ext) {
        result.title = ext->default_title();
        result.popup_uri = ext->default_popup_uri();
        if(auto icon = ext->default_icon_data()) {
            result.icon_data.emplace(icon->data, icon->data + icon->datalen);
        }
    }

    if(it != m_states.end()) {
        const auto& s = it->second;
        if(s.title) result.title = *s.title;
        if(tab_id) {
            if(const auto tit = s.tab_titles.find(*tab_id); tit != s.tab_titles.end()) {
                result.title = tit->second;
            }
        }
        if(s.popup) result.popup_uri = resolve_popup_uri(ext.get(), *s.popup);
        if(tab_id) {
            if(const auto pit = s.tab_popups.find(*tab_id); pit != s.tab_popups.end()) {
                result.popup_uri = resolve_popup_uri(ext.get(), pit->second);
            }
        }
        result.badge_text = s.badge_text;
        if(tab_id) {
            if(const auto bit = s.tab_badge_texts.find(*tab_id); bit != s.tab_badge_texts.end()) {
                result.badge_text = bit->second;
            }
        }
        result.badge_background_color = s.badge_color_css;
        if(tab_id) {
            if(const auto cit = s.tab_badge_colors_css.find(*tab_id); cit != s.tab_badge_colors_css.end()) {
                result.badge_background_color = cit->second;
            }
        }
        if(s.icon_data) result.icon_data = *s.icon_data;
        if(tab_id) {
            if(const auto iit = s.tab_icons.find(*tab_id); iit != s.tab_icons.end()) {
                result.icon_data = iit->second;
            }
        }
        result.enabled = s.enabled;
        if(tab_id) {
            if(const auto eit = s.tab_enabled.find(*tab_id); eit != s.tab_enabled.end()) {
                result.enabled = eit->second;
            }
        }
    }

    return result;
}

void
ActionV2Impl::dispatch_clicked(
    const std::string& extension_id,
    const rfl::Generic& tab)
{
    onClicked.notify_extension(extension_id, tab);
}

void
ActionV2Impl::clear_extension(const std::string& extension_id)
{
    m_states.erase(extension_id);
}

void
ActionV2Impl::clear_all()
{
    m_states.clear();
}

} // namespace WebExtensions
