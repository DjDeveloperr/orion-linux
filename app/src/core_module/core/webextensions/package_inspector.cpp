#include <core/webextensions/package_inspector.h>

#include <common/src/string_util.h>
#include <core/webkit_bridge.h>
#include <rfl/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <set>

namespace WebExtensions {

namespace {

bool
ends_with_ci(std::string_view value, std::string_view suffix)
{
    if (value.size() < suffix.size()) {
        return false;
    }
    const size_t offset = value.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(value[offset + i]))
            != std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

std::string
to_lower_ascii(std::string_view value)
{
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

const orion::Zipper::Node*
find_child(const orion::Zipper::Node& node, const std::string& name)
{
    auto it = node.children.find(name);
    return it == node.children.end() ? nullptr : it->second.get();
}

const orion::Zipper::Node*
find_child_ci(const orion::Zipper::Node& node, const std::string& name)
{
    if (const auto* exact = find_child(node, name)) {
        return exact;
    }
    const std::string target = to_lower_ascii(name);
    for (const auto& [child_name, child_node] : node.children) {
        if (to_lower_ascii(child_name) == target) {
            return child_node.get();
        }
    }
    return nullptr;
}

bool
has_manifest_file(const orion::Zipper::Node& node)
{
    const auto* manifest = find_child(node, "manifest.json");
    return manifest && !manifest->is_dir;
}

const orion::Zipper::Node*
find_safari_appex_resources(const orion::Zipper::Node& bundle_node)
{
    // *.appex/Contents/Resources/manifest.json
    const auto* contents = find_child(bundle_node, "Contents");
    if (!contents || !contents->is_dir) {
        return nullptr;
    }
    const auto* resources = find_child(*contents, "Resources");
    if (resources && resources->is_dir && has_manifest_file(*resources)) {
        return resources;
    }
    // *.app/Contents/PlugIns/*.appex/Contents/Resources/manifest.json
    const auto* plugins = find_child(*contents, "PlugIns");
    if (plugins && plugins->is_dir) {
        for (const auto& [plugin_name, plugin_node] : plugins->children) {
            if (!plugin_node || !plugin_node->is_dir) {
                continue;
            }
            if (!ends_with_ci(plugin_name, ".appex")) {
                continue;
            }
            const auto* plugin_contents = find_child(*plugin_node, "Contents");
            if (!plugin_contents || !plugin_contents->is_dir) {
                continue;
            }
            const auto* plugin_resources = find_child(*plugin_contents, "Resources");
            if (plugin_resources && plugin_resources->is_dir && has_manifest_file(*plugin_resources)) {
                return plugin_resources;
            }
        }
    }
    return nullptr;
}

bool
is_macho_binary(const std::vector<uint8_t>& data)
{
    if (data.size() < 4) {
        return false;
    }
    const uint32_t magic =
        (static_cast<uint32_t>(data[0]) << 24)
        | (static_cast<uint32_t>(data[1]) << 16)
        | (static_cast<uint32_t>(data[2]) << 8)
        | static_cast<uint32_t>(data[3]);
    return magic == 0xFEEDFACEu
        || magic == 0xFEEDFACFu
        || magic == 0xCEFAEDFEu
        || magic == 0xCFFAEDFEu
        || magic == 0xCAFEBABEu
        || magic == 0xBEBAFECAu;
}

bool
node_looks_like_native_safari_extension(const orion::Zipper::Node& node, const std::string& node_name = "")
{
    bool saw_safari_plist = false;
    bool saw_macho = false;
    bool saw_appex_or_app_layout =
        ends_with_ci(node_name, ".appex") || ends_with_ci(node_name, ".app");

    if (const auto* contents = find_child(node, "Contents"); contents && contents->is_dir) {
        if (const auto* plist = find_child(*contents, "Info.plist"); plist && !plist->is_dir) {
            std::string plist_str(
                reinterpret_cast<const char*>(plist->file_data.data()),
                plist->file_data.size());
            if (plist_str.find("com.apple.Safari.extension") != std::string::npos
                || plist_str.find("SFSafariExtensionHandler") != std::string::npos
                || plist_str.find("com.apple.Safari.content-blocker") != std::string::npos
                || plist_str.find("SFSafariToolbarItem") != std::string::npos
                || plist_str.find("NSExtensionPointIdentifier") != std::string::npos) {
                saw_safari_plist = true;
            }
        }
        if (const auto* macos = find_child(*contents, "MacOS"); macos && macos->is_dir) {
            for (const auto& [bin_name, bin_node] : macos->children) {
                if (bin_node && !bin_node->is_dir && is_macho_binary(bin_node->file_data)) {
                    saw_macho = true;
                    break;
                }
            }
        }
        if (const auto* plugins = find_child(*contents, "PlugIns"); plugins && plugins->is_dir) {
            for (const auto& [plugin_name, plugin_node] : plugins->children) {
                if (plugin_node && plugin_node->is_dir
                    && node_looks_like_native_safari_extension(*plugin_node, plugin_name)) {
                    return true;
                }
            }
        }
    }

    if (saw_safari_plist || (saw_appex_or_app_layout && saw_macho)) {
        return true;
    }

    for (const auto& [child_name, child_node] : node.children) {
        if (!child_node || !child_node->is_dir) {
            continue;
        }
        if (ends_with_ci(child_name, ".appex") || ends_with_ci(child_name, ".app")) {
            if (node_looks_like_native_safari_extension(*child_node, child_name)) {
                return true;
            }
        }
    }

    // Also inspect single wrapper folder containing a .app or .appex
    if (node.children.size() == 1) {
        const auto& [only_name, only_node] = *node.children.begin();
        if (only_node && only_node->is_dir
            && node_looks_like_native_safari_extension(*only_node, only_name)) {
            return true;
        }
    }

    return false;
}

bool
generic_object_has_key(const std::optional<rfl::Generic>& generic, const std::string& key)
{
    if (!generic || generic->is_null()) {
        return false;
    }
    if (const auto* obj = std::get_if<rfl::Object<rfl::Generic>>(&generic->variant())) {
        for (const auto& [k, _] : *obj) {
            if (k == key) {
                return true;
            }
        }
    }
    return false;
}

bool
is_valid_chrome_extension_id(std::string_view candidate)
{
    if (candidate.size() != 32) {
        return false;
    }
    for (unsigned char c : candidate) {
        const char lc = static_cast<char>(std::tolower(c));
        if (lc < 'a' || lc > 'p') {
            return false;
        }
    }
    return true;
}

} // namespace

std::string
strip_utf8_bom(std::string_view input)
{
    if (input.size() >= 3
        && static_cast<unsigned char>(input[0]) == 0xEF
        && static_cast<unsigned char>(input[1]) == 0xBB
        && static_cast<unsigned char>(input[2]) == 0xBF) {
        input.remove_prefix(3);
    }
    return std::string(input);
}

const orion::Zipper::Node*
locate_manifest_root(const orion::Zipper::Node& root, bool* out_from_safari_bundle)
{
    if (out_from_safari_bundle) {
        *out_from_safari_bundle = false;
    }

    // 1. Standard unpacked/zipped extension root: /manifest.json
    if (has_manifest_file(root)) {
        return &root;
    }

    // 2. Direct Safari .appex or .app root
    if (const auto* safari_res = find_safari_appex_resources(root)) {
        if (out_from_safari_bundle) {
            *out_from_safari_bundle = true;
        }
        return safari_res;
    }

    // 3. Direct child .app or .appex bundle inside archive/folder
    for (const auto& [child_name, child_node] : root.children) {
        if (!child_node || !child_node->is_dir) {
            continue;
        }
        if (ends_with_ci(child_name, ".appex") || ends_with_ci(child_name, ".app")) {
            if (const auto* safari_res = find_safari_appex_resources(*child_node)) {
                if (out_from_safari_bundle) {
                    *out_from_safari_bundle = true;
                }
                return safari_res;
            }
        }
    }

    // 4. Single wrapper folder (common in GitHub / macOS "Compress" zips)
    if (root.children.size() == 1) {
        const auto& [only_name, only_node] = *root.children.begin();
        if (only_node && only_node->is_dir) {
            if (has_manifest_file(*only_node)) {
                return only_node.get();
            }
            if (const auto* safari_res = find_safari_appex_resources(*only_node)) {
                if (out_from_safari_bundle) {
                    *out_from_safari_bundle = true;
                }
                return safari_res;
            }
            for (const auto& [nested_name, nested_node] : only_node->children) {
                if (!nested_node || !nested_node->is_dir) {
                    continue;
                }
                if (ends_with_ci(nested_name, ".appex") || ends_with_ci(nested_name, ".app")) {
                    if (const auto* safari_res = find_safari_appex_resources(*nested_node)) {
                        if (out_from_safari_bundle) {
                            *out_from_safari_bundle = true;
                        }
                        return safari_res;
                    }
                }
            }
        }
    }

    return nullptr;
}

std::map<std::string, std::string>
load_locale_messages(
    const orion::Zipper::Node& manifest_root,
    const std::optional<std::string>& default_locale)
{
    std::map<std::string, std::string> result;
    const auto* locales_dir = find_child(manifest_root, "_locales");
    if (!locales_dir || !locales_dir->is_dir) {
        return result;
    }

    std::vector<std::string> candidates;
    if (default_locale && !default_locale->empty()) {
        candidates.push_back(*default_locale);
        std::string underscored = *default_locale;
        std::replace(underscored.begin(), underscored.end(), '-', '_');
        if (underscored != *default_locale) {
            candidates.push_back(underscored);
        }
        const size_t sep = underscored.find('_');
        if (sep != std::string::npos) {
            candidates.push_back(underscored.substr(0, sep));
        }
    }
    candidates.push_back("en");
    candidates.push_back("en_US");

    const orion::Zipper::Node* messages_node = nullptr;
    for (const auto& locale : candidates) {
        const auto* locale_dir = find_child_ci(*locales_dir, locale);
        if (!locale_dir || !locale_dir->is_dir) {
            continue;
        }
        const auto* msg = find_child(*locale_dir, "messages.json");
        if (msg && !msg->is_dir) {
            messages_node = msg;
            break;
        }
    }

    if (!messages_node) {
        return result;
    }

    const std::string raw_json = strip_utf8_bom(std::string_view(
        reinterpret_cast<const char*>(messages_node->file_data.data()),
        messages_node->file_data.size()));
    auto parsed = rfl::json::read<rfl::Generic>(raw_json);
    if (!parsed) {
        return result;
    }

    const auto* root_obj = std::get_if<rfl::Object<rfl::Generic>>(&parsed->variant());
    if (!root_obj) {
        return result;
    }

    for (const auto& [key, entry] : *root_obj) {
        const auto* entry_obj = std::get_if<rfl::Object<rfl::Generic>>(&entry.variant());
        if (!entry_obj) {
            continue;
        }
        for (const auto& [field_name, field_val] : *entry_obj) {
            if (field_name == "message") {
                if (const auto* msg_str = std::get_if<std::string>(&field_val.variant())) {
                    result[to_lower_ascii(key)] = *msg_str;
                }
                break;
            }
        }
    }

    return result;
}

std::string
localize_manifest_string(
    const std::string& value,
    const std::map<std::string, std::string>& messages)
{
    if (value.find("__MSG_") == std::string::npos || messages.empty()) {
        return value;
    }

    std::string out;
    out.reserve(value.size());
    size_t pos = 0;
    while (pos < value.size()) {
        const size_t start = value.find("__MSG_", pos);
        if (start == std::string::npos) {
            out.append(value, pos, std::string::npos);
            break;
        }
        out.append(value, pos, start - pos);
        const size_t key_start = start + 6;
        const size_t end = value.find("__", key_start);
        if (end == std::string::npos) {
            out.append(value, start, std::string::npos);
            break;
        }
        const std::string key = to_lower_ascii(std::string_view(value).substr(key_start, end - key_start));
        auto it = messages.find(key);
        if (it != messages.end()) {
            out.append(it->second);
        } else {
            out.append(value, start, (end + 2) - start);
        }
        pos = end + 2;
    }
    return out;
}

std::optional<std::string>
extract_chrome_webstore_extension_id(const std::string& url_or_id)
{
    if (is_valid_chrome_extension_id(url_or_id)) {
        return to_lower_ascii(url_or_id);
    }

    const std::string lowered = to_lower_ascii(url_or_id);
    const bool is_cws =
        lowered.find("chromewebstore.google.com/") != std::string::npos
        || lowered.find("chrome.google.com/webstore/") != std::string::npos;
    if (!is_cws) {
        return std::nullopt;
    }

    std::string stripped = url_or_id;
    const size_t cut = stripped.find_first_of("?#");
    if (cut != std::string::npos) {
        stripped.erase(cut);
    }
    while (!stripped.empty() && stripped.back() == '/') {
        stripped.pop_back();
    }

    size_t pos = stripped.size();
    while (pos > 0) {
        const size_t slash = stripped.rfind('/', pos - 1);
        const size_t start = (slash == std::string::npos) ? 0 : (slash + 1);
        const std::string_view segment(stripped.data() + start, pos - start);
        if (is_valid_chrome_extension_id(segment)) {
            return to_lower_ascii(segment);
        }
        if (slash == std::string::npos) {
            break;
        }
        pos = slash;
    }
    return std::nullopt;
}

std::string
chrome_webstore_crx_url(const std::string& extension_id)
{
    return "https://clients2.google.com/service/update2/crx"
        "?response=redirect&acceptformat=crx2,crx3&x=id%3D"
        + to_lower_ascii(extension_id)
        + "%26uc&prodversion=146.0.0.0";
}

ExtensionPackageInspection
inspect_extension_package(const std::string& path_str)
{
    ExtensionPackageInspection result;
    std::filesystem::path fs_path(path_str);
    std::error_code ec;

    if (!std::filesystem::exists(fs_path, ec)) {
        result.status = PackageInspectionStatus::not_found;
        result.error_title = "Extension Not Found";
        result.error_message = "The selected extension file or folder does not exist: " + path_str;
        return result;
    }

    std::string ext = to_lower_ascii(fs_path.extension().string());
    if (ext == ".safariextz") {
        result.status = PackageInspectionStatus::legacy_native_safari_extension;
        result.error_title = "Legacy Safari Extension Format Not Supported";
        result.error_message =
            "Legacy .safariextz packages were discontinued by Apple and do not use the standard WebExtension manifest.json format. "
            "On Linux, Orion supports Chrome (.crx/.zip), Firefox (.xpi), and modern Safari WebExtensions (folders, .app, .appex, or .zip bundles containing Contents/Resources/manifest.json).";
        return result;
    }

    orion::Zipper::Node root;
    auto zipper = orion::Zipper::create();
    orion::Error err = zipper->extract_to_memory(path_str, &root);
    if (err) {
        result.status = PackageInspectionStatus::invalid_archive;
        result.error_title = "Unable to Open Extension Package";
        result.error_message = "Could not read extension package '" + fs_path.filename().string() + "': " + err.message();
        return result;
    }

    bool from_safari_bundle = false;
    const orion::Zipper::Node* manifest_root = locate_manifest_root(root, &from_safari_bundle);
    if (!manifest_root) {
        if (node_looks_like_native_safari_extension(root, fs_path.filename().string())) {
            result.status = PackageInspectionStatus::legacy_native_safari_extension;
            result.error_title = "Native macOS Safari App Extension Cannot Run on Linux";
            result.error_message =
                "This bundle is a native macOS Safari App Extension (compiled Swift/Objective-C SFSafariExtensionHandler Mach-O binary without a WebExtension manifest.json). "
                "Native macOS binaries cannot execute on Linux. Modern Safari WebExtensions that bundle JavaScript/HTML/CSS and a manifest.json inside *.appex/Contents/Resources/ are supported.";
            return result;
        }
        result.status = PackageInspectionStatus::missing_manifest;
        result.error_title = "Missing manifest.json";
        result.error_message =
            "No WebExtension manifest.json was found in '" + fs_path.filename().string() + "'. "
            "Make sure you selected a valid Chrome (.crx/.zip), Firefox (.xpi), unpacked extension folder, or Safari WebExtension (.app/.appex/.zip).";
        return result;
    }

    const auto* manifest_node = find_child(*manifest_root, "manifest.json");
    if (!manifest_node || manifest_node->is_dir) {
        result.status = PackageInspectionStatus::missing_manifest;
        result.error_title = "Missing manifest.json";
        result.error_message = "manifest.json could not be read from the extension package.";
        return result;
    }

    const std::string manifest_str = strip_utf8_bom(std::string_view(
        reinterpret_cast<const char*>(manifest_node->file_data.data()),
        manifest_node->file_data.size()));
    std::string parse_error;
    auto parsed = deserialize_json<Manifest>(manifest_str, &parse_error);
    if (!parsed) {
        result.status = PackageInspectionStatus::invalid_manifest;
        result.error_title = "Invalid manifest.json";
        result.error_message = "Failed to parse manifest.json: " + parse_error;
        return result;
    }

    const Manifest& manifest = *parsed;
    const int mv = manifest.manifest_version.value_or(0);
    if (mv != 2 && mv != 3) {
        result.status = PackageInspectionStatus::invalid_manifest;
        result.error_title = "Unsupported Manifest Version";
        result.error_message =
            "manifest.json declares manifest_version " + std::to_string(mv)
            + ". Orion supports WebExtensions with manifest_version 2 or 3.";
        return result;
    }

    const auto messages = load_locale_messages(*manifest_root, manifest.default_locale);

    result.from_safari_bundle = from_safari_bundle;
    result.manifest_version = mv;
    result.name = localize_manifest_string(
        manifest.name.value_or(fs_path.stem().string()), messages);
    if (result.name.empty()) {
        result.name = fs_path.stem().string();
    }
    result.description = localize_manifest_string(
        manifest.description.value_or(""), messages);
    result.version = manifest.version.value_or("");
    result.has_options =
        (manifest.options_page && !manifest.options_page->empty())
        || (manifest.options_ui && manifest.options_ui->page && !manifest.options_ui->page->empty());

    const bool has_safari_manifest =
        from_safari_bundle
        || (manifest.safari_web_extension && !manifest.safari_web_extension->is_null())
        || generic_object_has_key(manifest.browser_specific_settings, "safari")
        || ext == ".app"
        || ext == ".appex";
    const bool has_gecko_manifest =
        generic_object_has_key(manifest.browser_specific_settings, "gecko");

    if (has_safari_manifest) {
        result.detected_type = orion::ExtensionType::safari;
    } else if (ext == ".xpi" || (ext != ".crx" && has_gecko_manifest)) {
        result.detected_type = orion::ExtensionType::firefox;
    } else {
        result.detected_type = orion::ExtensionType::chrome;
    }

    std::set<std::string> unique_permissions;
    for (const auto& perm : manifest.permissions.value_or(std::vector<std::string>())) {
        if (unique_permissions.insert(perm).second) {
            result.permissions.push_back(perm);
        }
    }
    for (const auto& host : manifest.host_permissions.value_or(std::vector<std::string>())) {
        if (unique_permissions.insert(host).second) {
            result.permissions.push_back(host);
        }
    }

    result.status = PackageInspectionStatus::ok;
    return result;
}

} // namespace WebExtensions
