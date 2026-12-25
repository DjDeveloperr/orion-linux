#include <core/webextensions/private/action_v2.h>
#include <core/webextensions/runtime_impl.h>

namespace WebExtensions {

void
ActionV2Impl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = profile_world;
}

void
ActionV2Impl::setTitle(
    v2::Promise<void> promise,
    const v2::ActionTitleDetails& details)
{
    auto& state = m_states[promise.extension_id()];
    if(details.tabId) {
        state.tab_titles[*details.tabId] = details.title;
    } else {
        state.title = details.title;
    }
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
    auto& state = m_states[promise.extension_id()];
    if(details.tabId) {
        state.tab_popups[*details.tabId] = details.popup;
    } else {
        state.popup = details.popup;
    }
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
    auto& state = m_states[promise.extension_id()];
    if(details.tabId) {
        state.tab_badge_colors[*details.tabId] = details.color;
    } else {
        state.badge_color = details.color;
    }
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
    auto& state = m_states[promise.extension_id()];
    if(details.tabId) {
        state.tab_badge_texts[*details.tabId] = details.text;
    } else {
        state.badge_text = details.text;
    }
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
    const v2::ActionSetIconDetails&)
{
    promise.resolve();
}

void
ActionV2Impl::enable(
    v2::Promise<void> promise,
    const int* tab_id)
{
    auto& state = m_states[promise.extension_id()];
    if(tab_id) {
        state.tab_enabled[*tab_id] = true;
    } else {
        state.enabled = true;
    }
    promise.resolve();
}

void
ActionV2Impl::disable(
    v2::Promise<void> promise,
    const int* tab_id)
{
    auto& state = m_states[promise.extension_id()];
    if(tab_id) {
        state.tab_enabled[*tab_id] = false;
    } else {
        state.enabled = false;
    }
    promise.resolve();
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
