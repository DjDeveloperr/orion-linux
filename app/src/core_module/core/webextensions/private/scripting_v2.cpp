#include <core/webextensions/private/scripting_v2.h>
#include <core/webextensions/package_inspector.h>
#include <core/webextensions/private/tabs_v2.h>
#include <core/webextensions/repository.h>
#include <core/webextensions/runtime_impl.h>

#include <rfl/json.hpp>

#include <algorithm>
#include <set>
#include <sstream>

namespace WebExtensions {

namespace {

std::vector<std::string>
expand_match_patterns(const std::vector<std::string>& matches)
{
    std::vector<std::string> result;
    for(const auto& m : matches) {
        if(m == "<all_urls>") {
            result.push_back("*://*/*");
            result.push_back("file://*/*");
            result.push_back("ftp://*/*");
        } else {
            result.push_back(m);
        }
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

std::optional<std::string>
load_resource_text(const WebExtension& extension, const std::string& path)
{
    auto data = extension.resources().data_for_path(path);
    if(!data) return std::nullopt;
    return strip_utf8_bom(std::string_view(
        reinterpret_cast<const char*>(data->data), data->datalen));
}

std::string
wrap_css_as_script(const std::string& css)
{
    return "(function(){const s=document.createElement(\"style\");"
        "s.textContent=" + rfl::json::write(css) + ";"
        "const ins=()=>{const t=document.head||document.documentElement;"
        "if(t){t.appendChild(s);return true;}return false;};"
        "if(!ins()){document.addEventListener(\"DOMContentLoaded\",ins,{once:true});}"
        "})();";
}

} // namespace

void
ScriptingV2Impl::set_profile_world(
    std::weak_ptr<orion::bridge::ProfileWorld> profile_world)
{
    m_profile_world = profile_world;
}

void
ScriptingV2Impl::executeScript(
    v2::Promise<std::vector<v2::ScriptingInjectionResult>> promise,
    const v2::ScriptingScriptInjection& injection)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        return;
    }
    auto* runtime = world->runtime();
    const auto& bridge = runtime->platform_bridge();
    if(!bridge.evaluate_script) {
        promise.reject("Script execution is unavailable in this host");
        return;
    }
    auto extension = runtime->extension_for_id(orion::ExtensionId(promise.extension_id()));
    if(!extension) {
        promise.reject("Extension is not loaded");
        return;
    }

    const int tab_id = injection.target.tabId;
    const bool all_frames = injection.target.allFrames && *injection.target.allFrames;
    const bool main_world = injection.world && *injection.world == "MAIN";
    const std::string script_world = main_world
        ? std::string()
        : ("WebExtensionContentScript:" + promise.extension_id());

    std::string code;
    std::string source_uri = extension->resources().scheme() + "://"
        + extension->extension_id().value + "/scripting_execute.js";

    if(injection.files && !injection.files->empty()) {
        std::ostringstream oss;
        for(const auto& file : *injection.files) {
            auto text = load_resource_text(*extension, file);
            if(!text) {
                promise.reject("Could not load file: " + file);
                return;
            }
            oss << *text << "\n//# sourceURL="
                << TabsV2Impl::resolve_extension_url(extension.get(), file) << "\n";
        }
        code = oss.str();
        source_uri = TabsV2Impl::resolve_extension_url(extension.get(), injection.files->front());
    } else if(injection.func && !injection.func->is_null()) {
        const auto* func_str = std::get_if<std::string>(&injection.func->variant());
        if(!func_str || func_str->empty()) {
            promise.reject("scripting.executeScript: func must be a function");
            return;
        }
        std::string args_json = "[]";
        if(injection.args && !injection.args->empty()) {
            args_json = rfl::json::write(*injection.args);
        }
        code = "((function(){ const __fn = (" + *func_str
            + "); return __fn.apply(null, " + args_json + "); })())";
    } else {
        promise.reject("scripting.executeScript requires either files or func");
        return;
    }

    // If allFrames is requested, also evaluate in accessible child frames and
    // return an array of {frameId, result} entries; otherwise evaluate top frame.
    if(all_frames && injection.func && !injection.func->is_null()) {
        const auto* func_str = std::get_if<std::string>(&injection.func->variant());
        std::string args_json = (injection.args && !injection.args->empty())
            ? rfl::json::write(*injection.args)
            : std::string("[]");
        std::ostringstream wrapped;
        wrapped << "((function(){\n"
                << "const __fn_src = " << rfl::json::write(*func_str) << ";\n"
                << "const __args_json = " << rfl::json::write(args_json) << ";\n"
                << "const __out = [];\n"
                << "const __run = (win, fid) => {\n"
                << "  try {\n"
                << "    const fn = win.eval('(' + __fn_src + ')');\n"
                << "    const res = fn.apply(null, JSON.parse(__args_json));\n"
                << "    __out.push({frameId: fid, result: res === undefined ? null : res});\n"
                << "  } catch(e) {\n"
                << "    __out.push({frameId: fid, error: String(e)});\n"
                << "  }\n"
                << "};\n"
                << "__run(window, 0);\n"
                << "for(let i = 0; i < window.frames.length; ++i) {\n"
                << "  try { if(window.frames[i].document) __run(window.frames[i], i + 1); } catch(_) {}\n"
                << "}\n"
                << "return { __orionFrameResults: __out };\n"
                << "})())\n";
        code = wrapped.str();
    }

    bridge.evaluate_script(
        tab_id,
        code,
        script_world,
        source_uri,
        [promise, tab_id](std::optional<std::string> result_json, std::optional<std::string> error) {
            if(error && !error->empty()) {
                promise.reject(*error);
                return;
            }
            std::vector<v2::ScriptingInjectionResultStorage> storages;
            if(result_json && !result_json->empty()) {
                if(auto parsed = rfl::json::read<rfl::Generic>(*result_json)) {
                    bool unpacked_frames = false;
                    if(const auto* obj = std::get_if<rfl::Generic::Object>(&parsed->variant())) {
                        for(const auto& [k, v] : *obj) {
                            if(k == "__orionFrameResults") {
                                if(const auto* arr = std::get_if<rfl::Generic::Array>(&v.variant())) {
                                    for(const auto& item : *arr) {
                                        v2::ScriptingInjectionResultStorage entry;
                                        entry.frameId = 0;
                                        if(const auto* fobj = std::get_if<rfl::Generic::Object>(&item.variant())) {
                                            for(const auto& [fk, fv] : *fobj) {
                                                if(fk == "frameId") {
                                                    if(const auto* fi = std::get_if<int64_t>(&fv.variant())) {
                                                        entry.frameId = static_cast<int>(*fi);
                                                    }
                                                } else if(fk == "result") {
                                                    entry.result = fv;
                                                } else if(fk == "error") {
                                                    entry.error = fv;
                                                }
                                            }
                                        }
                                        entry.documentId = "doc-" + std::to_string(tab_id) + "-" + std::to_string(entry.frameId);
                                        storages.push_back(std::move(entry));
                                    }
                                    unpacked_frames = true;
                                }
                            }
                        }
                    }
                    if(!unpacked_frames) {
                        v2::ScriptingInjectionResultStorage entry;
                        entry.documentId = "doc-" + std::to_string(tab_id) + "-0";
                        entry.frameId = 0;
                        entry.result = std::move(*parsed);
                        storages.push_back(std::move(entry));
                    }
                }
            }
            if(storages.empty()) {
                v2::ScriptingInjectionResultStorage entry;
                entry.documentId = "doc-" + std::to_string(tab_id) + "-0";
                entry.frameId = 0;
                storages.push_back(std::move(entry));
            }
            std::vector<v2::ScriptingInjectionResult> views;
            views.reserve(storages.size());
            for(const auto& s : storages) {
                views.push_back(v2::from_storage(s));
            }
            promise.resolve(views);
        });
}

void
ScriptingV2Impl::insertCSS(
    v2::Promise<void> promise,
    const v2::ScriptingCSSInjection& injection)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        return;
    }
    auto* runtime = world->runtime();
    const auto& bridge = runtime->platform_bridge();
    auto extension = runtime->extension_for_id(orion::ExtensionId(promise.extension_id()));
    if(!extension) {
        promise.reject("Extension is not loaded");
        return;
    }

    const int tab_id = injection.target.tabId;
    const bool user_origin = injection.origin && *injection.origin == "USER";

    struct CssItem {
        std::string style_id;
        std::string css;
    };
    std::vector<CssItem> items;

    if(injection.files && !injection.files->empty()) {
        for(const auto& file : *injection.files) {
            auto text = load_resource_text(*extension, file);
            if(!text) {
                promise.reject("Could not load CSS file: " + file);
                return;
            }
            items.push_back({
                TabsV2Impl::make_css_style_id(promise.extension_id(), file, std::nullopt),
                std::move(*text)
            });
        }
    } else if(injection.css) {
        items.push_back({
            TabsV2Impl::make_css_style_id(promise.extension_id(), std::nullopt, *injection.css),
            *injection.css
        });
    } else {
        promise.reject("scripting.insertCSS requires either css or files");
        return;
    }

    if(!bridge.insert_css || items.empty()) {
        promise.resolve();
        return;
    }

    struct State {
        size_t remaining;
        bool settled = false;
        v2::Promise<void> promise;
    };
    auto state = std::make_shared<State>(State{items.size(), false, promise});
    for(const auto& item : items) {
        bridge.insert_css(
            tab_id, item.style_id, item.css, user_origin,
            [state](std::optional<std::string> error) {
                if(state->settled) return;
                if(error && !error->empty()) {
                    state->settled = true;
                    state->promise.reject(*error);
                    return;
                }
                if(--state->remaining == 0) {
                    state->settled = true;
                    state->promise.resolve();
                }
            });
    }
}

void
ScriptingV2Impl::removeCSS(
    v2::Promise<void> promise,
    const v2::ScriptingCSSInjection& injection)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) {
        promise.reject("Profile world is unavailable");
        return;
    }
    const auto& bridge = world->runtime()->platform_bridge();
    const int tab_id = injection.target.tabId;

    std::vector<std::string> style_ids;
    if(injection.files && !injection.files->empty()) {
        for(const auto& file : *injection.files) {
            style_ids.push_back(TabsV2Impl::make_css_style_id(promise.extension_id(), file, std::nullopt));
        }
    } else if(injection.css) {
        style_ids.push_back(TabsV2Impl::make_css_style_id(promise.extension_id(), std::nullopt, *injection.css));
    } else {
        promise.reject("scripting.removeCSS requires either css or files");
        return;
    }

    if(!bridge.remove_css || style_ids.empty()) {
        promise.resolve();
        return;
    }

    struct State {
        size_t remaining;
        bool settled = false;
        v2::Promise<void> promise;
    };
    auto state = std::make_shared<State>(State{style_ids.size(), false, promise});
    for(const auto& style_id : style_ids) {
        bridge.remove_css(
            tab_id, style_id,
            [state](std::optional<std::string> error) {
                if(state->settled) return;
                if(error && !error->empty()) {
                    state->settled = true;
                    state->promise.reject(*error);
                    return;
                }
                if(--state->remaining == 0) {
                    state->settled = true;
                    state->promise.resolve();
                }
            });
    }
}

void
ScriptingV2Impl::apply_registered_script_to_live_views(
    const WebExtension& extension,
    const v2::ScriptingRegisteredContentScriptStorage& script)
{
    auto world = m_profile_world.lock();
    if(!world || !world->runtime()) return;
    const auto& bridge = world->runtime()->platform_bridge();
    if(!bridge.add_user_script_to_all_views) return;

    const auto matches = expand_match_patterns(script.matches.value_or(std::vector<std::string>{}));
    if(matches.empty()) return;
    const auto exclude_matches = expand_match_patterns(script.excludeMatches.value_or(std::vector<std::string>{}));
    const bool main_world = script.world.value_or("ISOLATED") == "MAIN";
    const std::string script_world = main_world
        ? std::string()
        : ("WebExtensionContentScript:" + extension.extension_id().value);
    const bool doc_start = script.runAt.value_or("document_idle") == "document_start";
    const bool all_frames = script.allFrames.value_or(false);

    if(script.css) {
        for(const auto& path : *script.css) {
            if(auto text = load_resource_text(extension, path)) {
                bridge.add_user_script_to_all_views(
                    matches, exclude_matches, wrap_css_as_script(*text),
                    script_world, true, all_frames);
            }
        }
    }
    if(script.js) {
        for(const auto& path : *script.js) {
            if(auto text = load_resource_text(extension, path)) {
                const std::string source = *text + "\n//# sourceURL="
                    + TabsV2Impl::resolve_extension_url(&extension, path) + "\n";
                bridge.add_user_script_to_all_views(
                    matches, exclude_matches, source,
                    script_world, doc_start, all_frames);
            }
        }
    }
}

void
ScriptingV2Impl::registerContentScripts(
    v2::Promise<void> promise,
    const std::vector<v2::ScriptingRegisteredContentScript>& scripts)
{
    const std::string ext_id = promise.extension_id();
    auto& list = m_registered_scripts[ext_id];

    std::set<std::string> existing_ids;
    for(const auto& item : list) {
        existing_ids.insert(item.id);
    }
    std::set<std::string> batch_ids;
    for(const auto& script : scripts) {
        if(script.id.empty()) {
            promise.reject("Content script id must be non-empty");
            return;
        }
        if(existing_ids.contains(script.id) || !batch_ids.insert(script.id).second) {
            promise.reject("Duplicate script ID '" + script.id + "'");
            return;
        }
    }

    std::shared_ptr<WebExtension> ext;
    if(auto world = m_profile_world.lock(); world && world->runtime()) {
        ext = world->runtime()->extension_for_id(orion::ExtensionId(ext_id));
    }

    for(const auto& script : scripts) {
        auto stored = v2::to_storage(script);
        if(ext) {
            apply_registered_script_to_live_views(*ext, stored);
        }
        list.push_back(std::move(stored));
    }
    promise.resolve();
}

void
ScriptingV2Impl::getRegisteredContentScripts(
    v2::Promise<std::vector<v2::ScriptingRegisteredContentScript>> promise,
    const v2::ScriptingContentScriptFilter* filter)
{
    const std::string ext_id = promise.extension_id();
    std::vector<v2::ScriptingRegisteredContentScript> result;
    const auto it = m_registered_scripts.find(ext_id);
    if(it != m_registered_scripts.end()) {
        std::optional<std::set<std::string>> id_filter;
        if(filter && filter->ids) {
            id_filter.emplace(filter->ids->begin(), filter->ids->end());
        }
        for(const auto& stored : it->second) {
            if(id_filter && !id_filter->contains(stored.id)) {
                continue;
            }
            result.push_back(v2::from_storage(stored));
        }
    }
    promise.resolve(result);
}

void
ScriptingV2Impl::unregisterContentScripts(
    v2::Promise<void> promise,
    const v2::ScriptingContentScriptFilter* filter)
{
    const std::string ext_id = promise.extension_id();
    auto it = m_registered_scripts.find(ext_id);
    if(it == m_registered_scripts.end()) {
        promise.resolve();
        return;
    }
    if(!filter || !filter->ids) {
        it->second.clear();
        promise.resolve();
        return;
    }
    const std::set<std::string> ids(filter->ids->begin(), filter->ids->end());
    std::erase_if(it->second, [&ids](const auto& item) {
        return ids.contains(item.id);
    });
    promise.resolve();
}

void
ScriptingV2Impl::updateContentScripts(
    v2::Promise<void> promise,
    const std::vector<v2::ScriptingRegisteredContentScript>& scripts)
{
    const std::string ext_id = promise.extension_id();
    auto it = m_registered_scripts.find(ext_id);
    if(it == m_registered_scripts.end()) {
        promise.reject("No registered content scripts found for extension");
        return;
    }

    std::shared_ptr<WebExtension> ext;
    if(auto world = m_profile_world.lock(); world && world->runtime()) {
        ext = world->runtime()->extension_for_id(orion::ExtensionId(ext_id));
    }

    for(const auto& update : scripts) {
        auto found = std::find_if(
            it->second.begin(), it->second.end(),
            [&update](const auto& item) { return item.id == update.id; });
        if(found == it->second.end()) {
            promise.reject("Content script with id '" + update.id + "' does not exist");
            return;
        }
        auto incoming = v2::to_storage(update);
        if(incoming.matches) found->matches = std::move(incoming.matches);
        if(incoming.excludeMatches) found->excludeMatches = std::move(incoming.excludeMatches);
        if(incoming.css) found->css = std::move(incoming.css);
        if(incoming.js) found->js = std::move(incoming.js);
        if(incoming.allFrames) found->allFrames = incoming.allFrames;
        if(incoming.matchOriginAsFallback) found->matchOriginAsFallback = incoming.matchOriginAsFallback;
        if(incoming.runAt) found->runAt = std::move(incoming.runAt);
        if(incoming.persistAcrossSessions) found->persistAcrossSessions = incoming.persistAcrossSessions;
        if(incoming.world) found->world = std::move(incoming.world);
        if(incoming.cssOrigin) found->cssOrigin = std::move(incoming.cssOrigin);
        if(ext) {
            apply_registered_script_to_live_views(*ext, *found);
        }
    }
    promise.resolve();
}

std::vector<WebExtensionContentScript>
ScriptingV2Impl::dynamic_content_scripts_for_extension(
    const std::string& extension_id) const
{
    std::vector<WebExtensionContentScript> result;
    const auto it = m_registered_scripts.find(extension_id);
    if(it == m_registered_scripts.end()) {
        return result;
    }
    for(const auto& s : it->second) {
        result.push_back(WebExtensionContentScript {
            .extension_id = orion::ExtensionId(extension_id),
            .matches = s.matches.value_or(std::vector<std::string>{}),
            .exclude_matches = s.excludeMatches.value_or(std::vector<std::string>{}),
            .js = s.js.value_or(std::vector<std::string>{}),
            .css = s.css.value_or(std::vector<std::string>{}),
            .run_at = s.runAt,
            .world = s.world,
            .all_frames = s.allFrames.value_or(false),
        });
    }
    return result;
}

void
ScriptingV2Impl::clear_extension(const std::string& extension_id)
{
    m_registered_scripts.erase(extension_id);
}

void
ScriptingV2Impl::clear_all()
{
    m_registered_scripts.clear();
}

} // namespace WebExtensions
