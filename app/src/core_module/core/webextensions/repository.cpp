#include <common/src/dispatch.h>
#include <core/webextensions/package_inspector.h>
#include <core/webextensions/repository.h>
#include <common/src/memory.h>
#include <common/src/string_util.h>

#include <common/src/zipper.h>

#include <algorithm>
#include <cctype>

using namespace orion;

namespace WebExtensions {

class WebExtensionResourcesImpl : public WebExtensionResources {
public:
    WebExtensionResourcesImpl(const ExtensionSku& sku, const ExtensionType& type, const std::string& filename);
    ~WebExtensionResourcesImpl();
    const Manifest& manifest() const override { return m_manifest; }
    const std::string& scheme() const override { return m_scheme; }
    std::optional<std::string> background_page_path() const override;
    bool background_page_is_service_worker() const override { return m_background_page_is_service_worker; }
    std::optional<WebExtensionResourceData> data_for_path(const std::string& path) const override;
    bool is_web_accessible_resource(const std::string& path, const std::string& origin_host) const override;
    std::string localize_string(const std::string& text) const override;
private:
    void load_background_page();
    std::vector<std::string> background_script_paths() const;

    Manifest m_manifest;
    std::string m_scheme;
    ExtensionSku m_sku;
    Zipper::Node m_data_root;
    std::optional<std::string> m_background_page_path;
    bool m_background_page_is_service_worker = false;
    std::string m_sanitized_manifest_json;
    std::string m_generated_background_page_content;
    std::map<std::string, std::string> m_locale_messages;
    std::map<std::string, WebExtensionResourceData> m_data;
public:
    static std::shared_ptr<WebExtensionResources> create(const ExtensionSku& sku, const ExtensionType& type, const std::string& filename);
};

static std::map<std::string, WebExtensionResourceData>
flatten_node(const std::string& path, const Zipper::Node* node)
{
    std::map<std::string, WebExtensionResourceData> result;
    if(!node) {
        return result;
    }
    for(const auto& [child_path, child_node] : node->children) {
        if(!child_node->is_dir) {
            result[path + "/" + child_path] = {
                const_cast<uint8_t*>(child_node->file_data.data()),
                child_node->file_data.size()
            };
            continue;
        }
        for(const auto& [full_path, data] : flatten_node(path + "/" + child_path, child_node.get())) {
            result[full_path] = data;
        }
    }
    return result;
}

static bool
wildcard_match(std::string_view pattern, std::string_view text)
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

static std::string
to_lower_ascii(std::string_view input)
{
    std::string result(input);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return result;
}

static bool
match_pattern_matches_host(std::string_view pattern, std::string_view origin_host)
{
    if(pattern == "<all_urls>" || pattern == "*") {
        return true;
    }
    const size_t scheme_pos = pattern.find("://");
    if(scheme_pos == std::string_view::npos) {
        return false;
    }
    std::string_view rest = pattern.substr(scheme_pos + 3);
    const size_t slash_pos = rest.find('/');
    std::string_view host_pattern = (slash_pos == std::string_view::npos)
        ? rest
        : rest.substr(0, slash_pos);
    const size_t port_pos = host_pattern.find(':');
    if(port_pos != std::string_view::npos) {
        host_pattern = host_pattern.substr(0, port_pos);
    }
    if(host_pattern.empty()) {
        return false;
    }
    if(host_pattern == "*") {
        return true;
    }
    if(origin_host.empty()) {
        return false;
    }

    const std::string lower_pattern = to_lower_ascii(host_pattern);
    const std::string lower_host = to_lower_ascii(origin_host);
    if(lower_pattern.size() > 2 && lower_pattern.rfind("*.", 0) == 0) {
        const std::string suffix = lower_pattern.substr(2);
        if(lower_host == suffix) {
            return true;
        }
        const std::string dot_suffix = "." + suffix;
        return lower_host.size() > dot_suffix.size()
            && lower_host.compare(lower_host.size() - dot_suffix.size(), dot_suffix.size(), dot_suffix) == 0;
    }
    return wildcard_match(lower_pattern, lower_host);
}

static bool
resource_pattern_matches_path(std::string_view raw_pattern, std::string_view normalized_path)
{
    std::string_view rel_path = normalized_path;
    while(!rel_path.empty() && rel_path.front() == '/') {
        rel_path.remove_prefix(1);
    }
    std::string_view pattern = raw_pattern;
    while(!pattern.empty() && pattern.front() == '/') {
        pattern.remove_prefix(1);
    }
    if(pattern.empty()) {
        return false;
    }
    return wildcard_match(pattern, rel_path);
}

static std::optional<std::string>
sanitize_path(const std::string& raw_path)
{
    auto percent_decode = [](std::string_view input) -> std::optional<std::string> {
        std::string output;
        output.reserve(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (input[i] == '%') {
                if (i + 2 >= input.size()
                    || !std::isxdigit(static_cast<unsigned char>(input[i + 1]))
                    || !std::isxdigit(static_cast<unsigned char>(input[i + 2]))) {
                    return std::nullopt; // malformed escape
                }
                const auto hex = [](unsigned char c) {
                    c = std::toupper(c);
                    return c <= '9' ? c - '0' : c - 'A' + 10;
                };
                output.push_back(static_cast<char>((hex(input[i + 1]) << 4) | hex(input[i + 2])));
                i += 2;
            } else {
                output.push_back(input[i]);
            }
        }
        return output;
    };

    auto decoded = percent_decode(raw_path);
    if (!decoded) {
        return std::nullopt;
    }

    std::vector<std::string> segments;
    std::size_t start = 0;
    while (start <= decoded->size()) {
        const auto end = decoded->find('/', start);
        const auto length = (end == std::string::npos ? decoded->size() : end) - start;
        std::string segment = decoded->substr(start, length);
        if (segment == "..") {
            if (segments.empty()) {
                return std::nullopt; // path escapes root
            }
            segments.pop_back();
        } else if (!segment.empty() && segment != ".") {
            segments.emplace_back(segment);
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }

    std::string normalized = "/";
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (i) normalized.push_back('/');
        normalized.append(segments[i]);
    }
    return normalized;
}

static constexpr const char* generated_background_page_path = "/_orion_generated_background_page.html";

static constexpr const char* service_worker_emulation_bootstrap = R"html(
<script>
(() => {
    const global = globalThis;
    Object.defineProperty(global, "__orionServiceWorkerEmulation", {
        configurable: false,
        enumerable: false,
        value: true,
        writable: false
    });

    const workerScriptURL = () => {
        const script = document.getElementById("__orion_service_worker");
        return script && script.src ? script.src : location.href;
    };

    const markAsEmulatedScope = (constructor) => {
        if(typeof constructor !== "function") return false;
        try {
            Object.defineProperty(constructor, Symbol.hasInstance, {
                configurable: true,
                value: (candidate) => candidate === global
            });
            return global instanceof constructor;
        } catch(error) {
            return false;
        }
    };

    const defineScopeConstructor = (name) => {
        if(markAsEmulatedScope(global[name])) return;
        const constructor = function() {};
        Object.defineProperty(constructor, "name", {value: name});
        Object.defineProperty(constructor, Symbol.hasInstance, {
            value: (candidate) => candidate === global
        });
        try {
            Object.defineProperty(global, name, {
                configurable: true,
                value: constructor
            });
        } catch(error) {
            console.debug(`Unable to emulate ${name}`, error);
        }
    };

    defineScopeConstructor("WorkerGlobalScope");
    defineScopeConstructor("ServiceWorkerGlobalScope");

    if(typeof global.importScripts !== "function") {
        global.importScripts = (...urls) => {
            for(const url of urls) {
                const resolved = new URL(String(url), workerScriptURL()).href;
                const request = new XMLHttpRequest();
                request.open("GET", resolved, false);
                request.send();
                if(request.status !== 0 && (request.status < 200 || request.status >= 300)) {
                    throw new DOMException(
                        `Unable to import service-worker script ${resolved}`,
                        "NetworkError"
                    );
                }
                (0, eval)(`${request.responseText}\n//# sourceURL=${resolved}`);
            }
        };
    }

    if(!global.clients) {
        global.clients = Object.freeze({
            claim: () => Promise.resolve(),
            get: () => Promise.resolve(undefined),
            matchAll: () => Promise.resolve([]),
            openWindow: () => Promise.resolve(null)
        });
    }
    if(!global.registration) {
        global.registration = Object.freeze({
            get active() {
                return Object.freeze({scriptURL: workerScriptURL(), state: "activated"});
            },
            get scope() {
                return new URL(".", workerScriptURL()).href;
            },
            unregister: () => Promise.resolve(false),
            update: () => Promise.resolve()
        });
    }
    if(!("serviceWorker" in global)) {
        Object.defineProperty(global, "serviceWorker", {
            configurable: true,
            enumerable: false,
            get: () => global.registration.active
        });
    }
    if(typeof global.skipWaiting !== "function") {
        global.skipWaiting = () => Promise.resolve();
    }
})();
</script>
)html";

static std::string
escape_html_attribute(const std::string& value)
{
    std::string result;
    result.reserve(value.size());
    for(char c : value) {
        switch(c) {
            case '&': result += "&amp;"; break;
            case '"': result += "&quot;"; break;
            case '<': result += "&lt;"; break;
            case '>': result += "&gt;"; break;
            default: result += c; break;
        }
    }
    return result;
}

std::shared_ptr<WebExtensionResources>
WebExtensionResources::create_from_file(
    const ExtensionSku& sku,
    ExtensionType type,
    const std::string& filename)
{
    return WebExtensionResourcesImpl::create(sku, type, filename);
}

std::shared_ptr<WebExtensionResources>
WebExtensionResourcesImpl::create(const ExtensionSku& sku, const ExtensionType& type, const std::string& filename)
{
    return std::make_shared<WebExtensionResourcesImpl>(sku, type, filename);
}

WebExtensionResourcesImpl::WebExtensionResourcesImpl(
    const ExtensionSku& sku, const ExtensionType& type, const std::string& filename
) : m_sku(sku)
{
    switch(type) {
        case ExtensionType::chrome: m_scheme = "chrome-extension"; break;
        case ExtensionType::firefox: m_scheme = "moz-extension"; break;
        case ExtensionType::safari: m_scheme = "safari-web-extension"; break;
        default: m_scheme = "unsupported-extension"; break;
    }

    log_debug("WebExtensionResources> Loading sku {%s}", m_sku.value.c_str());
    std::shared_ptr<Zipper> zipper = Zipper::create();
    Error err = zipper->extract_to_memory(filename, &m_data_root);
    if(err) {
        log_warning("WebExtensionResources> Failed to extract {%s} from %s: %s",
            m_sku.value.c_str(), filename.c_str(), err.message().c_str());
        return;
    }

    const Zipper::Node* manifest_root = locate_manifest_root(m_data_root);
    if(!manifest_root) {
        manifest_root = &m_data_root;
    }
    m_data = flatten_node("", manifest_root);
    log_debug("WebExtensionResources> Loaded {%s} <- %s", m_sku.value.c_str(), filename.c_str());

    auto manifest_data = data_for_path("/manifest.json");
    if(manifest_data) {
        std::string_view raw_manifest(
            reinterpret_cast<const char*>(manifest_data->data),
            manifest_data->datalen);
        m_sanitized_manifest_json = strip_utf8_bom(raw_manifest);
        m_data["/manifest.json"] = WebExtensionResourceData {
            reinterpret_cast<uint8_t*>(m_sanitized_manifest_json.data()),
            m_sanitized_manifest_json.size(),
        };

        std::string error;
        auto parsed = deserialize_json<Manifest>(m_sanitized_manifest_json, &error);
        if(!parsed) {
            log_warning("WebExtensionResources> Failed to parse manifest.json for {%s}: %s",
                m_sku.value.c_str(), error.c_str());
            m_manifest = Manifest();
        } else {
            m_manifest = std::move(*parsed);
        }
    }

    m_locale_messages = load_locale_messages(*manifest_root, m_manifest.default_locale);
    load_background_page();
}

std::optional<WebExtensionResourceData>
WebExtensionResourcesImpl::data_for_path(const std::string& raw_path) const
{
    std::optional<std::string> path = sanitize_path(raw_path);
    if(!path) {
        return std::nullopt;
    }
    auto it = m_data.find(path.value());
    if(it == m_data.end()) {
        return std::nullopt;
    }
    return it->second;
}

bool
WebExtensionResourcesImpl::is_web_accessible_resource(
    const std::string& raw_path,
    const std::string& origin_host) const
{
    std::optional<std::string> normalized = sanitize_path(raw_path);
    if(!normalized || *normalized == "/" || *normalized == "/manifest.json") {
        return false;
    }
    if(!m_manifest.web_accessible_resources || m_manifest.web_accessible_resources->is_null()) {
        return false;
    }
    const auto* entries = std::get_if<rfl::Generic::Array>(&m_manifest.web_accessible_resources->variant());
    if(!entries) {
        return false;
    }

    for(const auto& entry : *entries) {
        // MV2 format: array of string patterns
        if(const auto* pattern = std::get_if<std::string>(&entry.variant())) {
            if(resource_pattern_matches_path(*pattern, *normalized)) {
                return true;
            }
            continue;
        }
        // MV3 format: array of { resources: [...], matches: [...] }
        const auto* obj = std::get_if<rfl::Object<rfl::Generic>>(&entry.variant());
        if(!obj) {
            continue;
        }
        const auto resources_res = obj->get("resources");
        if(!resources_res) {
            continue;
        }
        const auto* resources_arr = std::get_if<rfl::Generic::Array>(&resources_res.value().variant());
        if(!resources_arr) {
            continue;
        }
        bool path_matched = false;
        for(const auto& res : *resources_arr) {
            if(const auto* res_pattern = std::get_if<std::string>(&res.variant())) {
                if(resource_pattern_matches_path(*res_pattern, *normalized)) {
                    path_matched = true;
                    break;
                }
            }
        }
        if(!path_matched) {
            continue;
        }

        const auto matches_res = obj->get("matches");
        if(!matches_res) {
            continue;
        }
        const auto* matches_arr = std::get_if<rfl::Generic::Array>(&matches_res.value().variant());
        if(!matches_arr) {
            continue;
        }
        for(const auto& match : *matches_arr) {
            if(const auto* match_pattern = std::get_if<std::string>(&match.variant())) {
                if(match_pattern_matches_host(*match_pattern, origin_host)) {
                    return true;
                }
            }
        }
    }
    return false;
}

std::string
WebExtensionResourcesImpl::localize_string(const std::string& text) const
{
    return localize_manifest_string(text, m_locale_messages);
}

std::vector<std::string>
WebExtensionResourcesImpl::background_script_paths() const
{
    std::vector<std::string> result;
    ManifestBackground background = m_manifest.background.value_or(ManifestBackground());
    for(const std::string& raw_path : background.scripts.value_or(std::vector<std::string>())) {
        std::optional<std::string> path = sanitize_path(raw_path);
        if(path && *path != "/") {
            result.push_back(std::move(*path));
        }
    }
    return result;
}

void
WebExtensionResourcesImpl::load_background_page()
{
    ManifestBackground background = m_manifest.background.value_or(ManifestBackground());
    const bool has_page = background.page && !background.page->empty();
    const bool has_scripts = background.scripts && std::any_of(
        background.scripts->begin(), background.scripts->end(),
        [](const std::string& path) { return !path.empty(); });
    const bool has_service_worker =
        background.service_worker && !background.service_worker->empty();
    const bool use_service_worker = has_service_worker
        && (m_manifest.manifest_version.value_or(2) >= 3 || (!has_page && !has_scripts));

    if(has_page && !use_service_worker) {
        m_background_page_path = sanitize_path(*background.page);
        return;
    }

    std::vector<std::string> script_paths;
    if(use_service_worker) {
        if(auto path = sanitize_path(*background.service_worker); path && *path != "/") {
            script_paths.push_back(std::move(*path));
        }
    } else {
        script_paths = background_script_paths();
    }
    if(script_paths.empty()) {
        return;
    }

    m_background_page_is_service_worker = use_service_worker;
    m_background_page_path = generated_background_page_path;
    m_generated_background_page_content = "<!doctype html><meta charset=\"utf-8\">";
    if(use_service_worker) {
        m_generated_background_page_content += service_worker_emulation_bootstrap;
    }
    const bool use_modules = background.type && *background.type == "module";
    for(const std::string& script_path : script_paths) {
        m_generated_background_page_content +=
            "<script" + std::string(use_modules ? " type=\"module\"" : "")
            + (use_service_worker ? " id=\"__orion_service_worker\"" : "")
            + " src=\"" + escape_html_attribute(script_path) + "\"></script>";
    }
    m_data[generated_background_page_path] = WebExtensionResourceData {
        reinterpret_cast<uint8_t*>(m_generated_background_page_content.data()),
        m_generated_background_page_content.size(),
    };
}

std::optional<std::string>
WebExtensionResourcesImpl::background_page_path() const
{
    return m_background_page_path;
}

WebExtensionResourcesImpl::~WebExtensionResourcesImpl()
{
    log_debug("WebExtensionResources> Unloaded sku {%s}", m_sku.value.c_str());
}

class WebExtensionsRepositoryImpl : public WebExtensionsRepository, public std::enable_shared_from_this<WebExtensionsRepositoryImpl> {
public:
    WebExtensionsRepositoryImpl(CoreApi* api) : m_api(api) {}
    void get_extension_resources(const ExtensionDto& extension, WebExtensionResourcesCompletionHandler completion_handler) override;
private:
    CoreApi* m_api;
    std::map<ExtensionSku, std::weak_ptr<WebExtensionResources>> m_sku_to_repo;
    std::map<ExtensionSku, std::vector<WebExtensionResourcesCompletionHandler>> m_pending_sku_repo;
};

std::shared_ptr<WebExtensionsRepository>
WebExtensionsRepository::create(CoreApi* api) {
    return std::make_shared<WebExtensionsRepositoryImpl>(api);
}

void
WebExtensionsRepositoryImpl::get_extension_resources(
    const ExtensionDto& extension, WebExtensionResourcesCompletionHandler completion_handler)
{
    ExtensionSku sku = extension.sku;
    ExtensionType type = extension.type;
    auto it = m_sku_to_repo.find(sku);
    if(it != m_sku_to_repo.end()) {
        auto repo = it->second.lock();
        if(repo) {
            dispatch(on_main_thread(), [completion_handler=std::move(completion_handler),repo](){
                completion_handler(repo);
            });
            return;
        }
    }
    auto pending = m_pending_sku_repo.find(sku);
    if(pending != m_pending_sku_repo.end()) {
        pending->second.emplace_back(std::move(completion_handler));
        return;
    }
    m_pending_sku_repo[sku].emplace_back(std::move(completion_handler));
    dispatch(on_disk_thread(), [this,guard=shared_from_this(),sku,type,filename=extension.file_path](){
        std::shared_ptr<WebExtensionResources> resources = WebExtensionResourcesImpl::create(sku, type, filename);
        dispatch(on_main_thread(), [this,guard,sku,resources=std::move(resources)](){
            m_sku_to_repo[sku] = resources;
            std::vector<WebExtensionResourcesCompletionHandler> handlers = std::move(m_pending_sku_repo[sku]);
            m_pending_sku_repo.erase(sku);
            for(auto completion_handler : handlers) {
                completion_handler(resources);
            }
        });
    });
}

} // namespace WebExtensions
