#pragma once

#include <core/core_api.h>

#include <map>
#include <optional>
#include <string>

namespace WebExtensions {

class ActionV2Impl : public v2::Action {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);

    void setTitle(
        v2::Promise<void> promise,
        const v2::ActionTitleDetails& details) override;
    void getTitle(
        v2::Promise<std::string> promise,
        const v2::ActionTabDetails& details) override;
    void setPopup(
        v2::Promise<void> promise,
        const v2::ActionPopupDetails& details) override;
    void getPopup(
        v2::Promise<std::string> promise,
        const v2::ActionTabDetails& details) override;
    void setBadgeBackgroundColor(
        v2::Promise<void> promise,
        const v2::ActionBadgeBackgroundColorDetails& details) override;
    void getBadgeBackgroundColor(
        v2::Promise<rfl::Generic> promise,
        const v2::ActionTabDetails& details) override;
    void setBadgeText(
        v2::Promise<void> promise,
        const v2::ActionBadgeTextDetails& details) override;
    void getBadgeText(
        v2::Promise<std::string> promise,
        const v2::ActionTabDetails& details) override;
    void setIcon(
        v2::Promise<void> promise,
        const v2::ActionSetIconDetails& details) override;
    void enable(
        v2::Promise<void> promise,
        const int* tab_id) override;
    void disable(
        v2::Promise<void> promise,
        const int* tab_id) override;

    void dispatch_clicked(const std::string& extension_id, const rfl::Generic& tab);
    void clear_extension(const std::string& extension_id);
    void clear_all();

private:
    struct ExtensionActionState {
        std::optional<std::string> title;
        std::map<int, std::string> tab_titles;
        std::optional<std::string> popup;
        std::map<int, std::string> tab_popups;
        std::string badge_text;
        std::map<int, std::string> tab_badge_texts;
        rfl::Generic badge_color;
        std::map<int, rfl::Generic> tab_badge_colors;
        bool enabled = true;
        std::map<int, bool> tab_enabled;
    };

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<std::string, ExtensionActionState> m_states;
};

} // namespace WebExtensions
