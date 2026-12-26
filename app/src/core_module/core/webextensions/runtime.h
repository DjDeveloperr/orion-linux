#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <core/dto/profile_dto.h>
#include <core/dto/extension_dto.h>
#include <core/webextensions/extension.h>
#include <core/webextensions/multicast_delegate.h>
#include <core/private_mode.h>

namespace orion { class CoreApi; }
namespace orion::bridge { class ProfileWorld; class WebViewBridge; }

namespace WebExtensions {

class WebExtensionResources;
class WebExtension;

typedef std::vector<std::weak_ptr<WebExtension>> WebExtensionList;

struct WebExtensionActionState {
    orion::ExtensionId extension_id;
    std::optional<int> tab_id;
    std::optional<std::string> title;
    std::optional<std::string> popup_uri;
    std::string badge_text;
    std::string badge_background_color;
    std::optional<std::vector<uint8_t>> icon_data;
    bool enabled = true;
};

struct WebExtensionCommandInfo {
    std::string name;
    std::string description;
    std::string shortcut;
};

struct WebExtensionCookie {
    std::string name;
    std::string value;
    std::string domain;
    bool host_only = false;
    std::string path = "/";
    bool secure = false;
    bool http_only = false;
    std::string same_site = "no_restriction";
    bool session = true;
    std::optional<double> expiration_date;
    std::string store_id = "0";
};

struct WebExtensionWindowGeometry {
    bool exists = false;
    bool focused = false;
    std::optional<int> left;
    std::optional<int> top;
    std::optional<int> width;
    std::optional<int> height;
    std::string state = "normal";
};

enum class WebExtensionNavigationPhase {
    before_navigate,
    committed,
    dom_content_loaded,
    completed,
    error_occurred,
};

struct WebExtensionPlatformBridge {
    std::function<bool(int64_t tab_id, bool bypass_cache)> reload_tab;
    std::function<bool(int64_t tab_id, const std::string& url)> load_tab_url;
    std::function<bool(int64_t tab_id)> activate_tab;
    std::function<bool(int64_t tab_id, bool muted)> set_tab_muted;
    std::function<bool(int64_t tab_id)> go_back;
    std::function<bool(int64_t tab_id)> go_forward;

    std::function<void(
        int64_t tab_id,
        const std::string& script,
        const std::string& script_world,
        const std::string& source_uri,
        std::function<void(std::optional<std::string> result_json, std::optional<std::string> error)> completion
    )> evaluate_script;

    std::function<void(
        int64_t tab_id,
        const std::string& style_id,
        const std::string& css,
        bool user_origin,
        std::function<void(std::optional<std::string> error)> completion
    )> insert_css;

    std::function<void(
        int64_t tab_id,
        const std::string& style_id,
        std::function<void(std::optional<std::string> error)> completion
    )> remove_css;

    std::function<void(
        std::optional<int64_t> window_id,
        const std::string& format,
        int quality,
        std::function<void(std::optional<std::string> data_url, std::optional<std::string> error)> completion
    )> capture_visible_tab;

    std::function<void(
        const std::vector<std::string>& matches,
        const std::vector<std::string>& exclude_matches,
        const std::string& script,
        const std::string& script_world,
        bool document_start,
        bool all_frames
    )> add_user_script_to_all_views;

    std::function<void(
        int64_t window_id,
        std::optional<int> width,
        std::optional<int> height,
        bool focused,
        const std::string& state
    )> open_window;

    std::function<bool(
        int64_t window_id,
        std::optional<int> width,
        std::optional<int> height,
        std::optional<bool> focused,
        std::optional<std::string> state
    )> update_window;

    std::function<bool(int64_t window_id)> close_window;
    std::function<WebExtensionWindowGeometry(int64_t window_id)> get_window_geometry;

    std::function<void(
        const std::optional<std::string>& url,
        std::function<void(std::vector<WebExtensionCookie> cookies, std::optional<std::string> error)> completion
    )> cookies_get_all;

    std::function<void(
        const WebExtensionCookie& cookie,
        std::function<void(std::optional<WebExtensionCookie> cookie, std::optional<std::string> error)> completion
    )> cookies_set;

    std::function<void(
        const std::string& url,
        const std::string& name,
        std::function<void(std::optional<std::string> error)> completion
    )> cookies_remove;

    std::function<void(
        const std::string& filter_id,
        const std::string& webkit_json_rules,
        std::function<void(std::optional<std::string> error)> completion
    )> apply_dnr_filter;

    std::function<void(const std::string& filter_id)> remove_dnr_filter;
};

class WebExtensionsRuntime {
public:
    virtual ~WebExtensionsRuntime() {}

    virtual orion::ProfileId profile_id() = 0;
    virtual orion::PrivateMode private_mode() = 0;

    typedef std::function<void(WebExtensionList)> GetExtensionsCompletionHandler;
    typedef GetExtensionsCompletionHandler OnExtensionsUpdateDelegate;
    typedef std::function<void(WebExtensionActionState)> OnActionStateChangeDelegate;

    MulticastDelegate<WebExtensionList> on_extensions_update;
    MulticastDelegate<WebExtensionActionState> on_action_state_change;

    virtual std::optional<WebExtensionList> get_extensions() = 0;
    virtual bool is_ready() const = 0;
    virtual void when_ready(std::function<void()> reply) = 0;
    virtual std::shared_ptr<WebExtension> extension_for_id(
        orion::ExtensionId extension_id) const = 0;
    virtual std::optional<std::string> document_uri(
        orion::ExtensionId extension_id,
        WebExtensionDocumentKind kind) const = 0;

    virtual void configure_web_view(orion::bridge::WebViewBridge& web_view) = 0;
    virtual void trigger_action_clicked(orion::ExtensionId extension_id) = 0;

    virtual void set_platform_bridge(WebExtensionPlatformBridge bridge) {}
    virtual const WebExtensionPlatformBridge& platform_bridge() const {
        static const WebExtensionPlatformBridge kEmpty{};
        return kEmpty;
    }

    virtual std::optional<WebExtensionActionState> action_state_for_extension(
        orion::ExtensionId extension_id,
        std::optional<int> tab_id = std::nullopt) const {
        return std::nullopt;
    }

    virtual std::vector<WebExtensionCommandInfo> commands_for_extension(
        orion::ExtensionId extension_id) const {
        return {};
    }

    virtual void trigger_command(
        const std::string& command,
        std::optional<orion::ExtensionId> extension_id = std::nullopt) {}

    virtual void notify_navigation_event(
        WebExtensionNavigationPhase phase,
        int64_t tab_id,
        const std::string& url,
        int frame_id = 0,
        int parent_frame_id = -1,
        const std::string& error = {}) {}

    virtual void notify_tab_updated(
        int64_t tab_id,
        const std::optional<std::string>& status,
        const std::optional<std::string>& url,
        const std::optional<std::string>& title) {}

protected:
    static std::shared_ptr<WebExtension> make_extension(
        orion::ExtensionId extension_id,
        std::shared_ptr<WebExtensionResources> resources,
        bool debug_mode);

private:
    virtual void initialize() = 0;
    static std::unique_ptr<WebExtensionsRuntime> create(
        orion::bridge::ProfileWorld& profile_world);

    friend class orion::bridge::ProfileWorld;
};

} // namespace WebExtensions

using WebExtensions::WebExtensionActionState;
using WebExtensions::WebExtensionCommandInfo;
using WebExtensions::WebExtensionCookie;
using WebExtensions::WebExtensionNavigationPhase;
using WebExtensions::WebExtensionPlatformBridge;
using WebExtensions::WebExtensionWindowGeometry;
using WebExtensions::WebExtensionsRuntime;
using WebExtensions::WebExtensionList;
