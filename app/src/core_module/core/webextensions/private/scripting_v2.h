#pragma once

#include <core/core_api.h>
#include <core/webextensions/extension.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace WebExtensions {

class ScriptingV2Impl : public v2::ScriptingV2 {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);

    void executeScript(
        v2::Promise<std::vector<v2::ScriptingInjectionResult>> promise,
        const v2::ScriptingScriptInjection& injection) override;
    void insertCSS(
        v2::Promise<void> promise,
        const v2::ScriptingCSSInjection& injection) override;
    void removeCSS(
        v2::Promise<void> promise,
        const v2::ScriptingCSSInjection& injection) override;
    void registerContentScripts(
        v2::Promise<void> promise,
        const std::vector<v2::ScriptingRegisteredContentScript>& scripts) override;
    void getRegisteredContentScripts(
        v2::Promise<std::vector<v2::ScriptingRegisteredContentScript>> promise,
        const v2::ScriptingContentScriptFilter* filter) override;
    void unregisterContentScripts(
        v2::Promise<void> promise,
        const v2::ScriptingContentScriptFilter* filter) override;
    void updateContentScripts(
        v2::Promise<void> promise,
        const std::vector<v2::ScriptingRegisteredContentScript>& scripts) override;

    std::vector<WebExtensionContentScript> dynamic_content_scripts_for_extension(
        const std::string& extension_id) const;

    void clear_extension(const std::string& extension_id);
    void clear_all();

private:
    void apply_registered_script_to_live_views(
        const WebExtension& extension,
        const v2::ScriptingRegisteredContentScriptStorage& script);

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<std::string, std::vector<v2::ScriptingRegisteredContentScriptStorage>> m_registered_scripts;
};

} // namespace WebExtensions
