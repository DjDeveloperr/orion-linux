#include <common/src/uri.h>
#include <common/src/zipper.h>
#include <core/webextensions/extension.h>
#include <core/webextensions/package_inspector.h>
#include <core/webextensions/private/context_menus_v2.h>
#include <core/webextensions/private/extension_api.h>
#include <core/webextensions/private/i18n.h>
#include <core/webextensions/private/runtime.h>
#include <core/webextensions/private/storage.h>
#include <core/webextensions/private/tabs_v2.h>
#include <core/webextensions/private/test.h>
#include <core/webextensions/private/windows.h>
#include <core/webextensions/repository.h>
#include <core/webextensions/runtime.h>
#include <core/webextensions/web_view.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if(!(expr)) {                                                               \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #expr     \
                      << std::endl;                                                 \
            ++g_failures;                                                           \
        }                                                                           \
    } while(0)

#define CHECK_EQ(a, b)                                                              \
    do {                                                                            \
        const auto _a = (a);                                                        \
        const auto _b = (b);                                                        \
        if(_a != _b) {                                                              \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #a        \
                      << " != " #b << " ('" << _a << "' vs '" << _b << "')"         \
                      << std::endl;                                                 \
            ++g_failures;                                                           \
        }                                                                           \
    } while(0)

uint32_t
crc32_ieee(const uint8_t* data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for(size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for(int bit = 0; bit < 8; ++bit) {
            const uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

void
append_le16(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void
append_le32(std::vector<uint8_t>& out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

struct ZipEntryInput {
    std::string name;
    std::string content;
};

std::vector<uint8_t>
build_stored_zip(const std::vector<ZipEntryInput>& entries)
{
    std::vector<uint8_t> archive;
    std::vector<uint8_t> central_dir;
    std::vector<uint32_t> offsets;

    for(const auto& entry : entries) {
        const uint32_t offset = static_cast<uint32_t>(archive.size());
        offsets.push_back(offset);
        const uint32_t crc = crc32_ieee(
            reinterpret_cast<const uint8_t*>(entry.content.data()),
            entry.content.size());
        const uint32_t size = static_cast<uint32_t>(entry.content.size());
        const uint16_t name_len = static_cast<uint16_t>(entry.name.size());

        // Local file header
        append_le32(archive, 0x04034B50u);
        append_le16(archive, 20);
        append_le16(archive, 0);
        append_le16(archive, 0); // stored
        append_le16(archive, 0);
        append_le16(archive, 0);
        append_le32(archive, crc);
        append_le32(archive, size);
        append_le32(archive, size);
        append_le16(archive, name_len);
        append_le16(archive, 0);
        archive.insert(archive.end(), entry.name.begin(), entry.name.end());
        archive.insert(archive.end(), entry.content.begin(), entry.content.end());

        // Central directory header
        append_le32(central_dir, 0x02014B50u);
        append_le16(central_dir, 20);
        append_le16(central_dir, 20);
        append_le16(central_dir, 0);
        append_le16(central_dir, 0);
        append_le16(central_dir, 0);
        append_le16(central_dir, 0);
        append_le32(central_dir, crc);
        append_le32(central_dir, size);
        append_le32(central_dir, size);
        append_le16(central_dir, name_len);
        append_le16(central_dir, 0);
        append_le16(central_dir, 0);
        append_le16(central_dir, 0);
        append_le16(central_dir, 0);
        append_le32(central_dir, 0);
        append_le32(central_dir, offset);
        central_dir.insert(central_dir.end(), entry.name.begin(), entry.name.end());
    }

    const uint32_t cd_offset = static_cast<uint32_t>(archive.size());
    const uint32_t cd_size = static_cast<uint32_t>(central_dir.size());
    archive.insert(archive.end(), central_dir.begin(), central_dir.end());

    // End of central directory
    append_le32(archive, 0x06054B50u);
    append_le16(archive, 0);
    append_le16(archive, 0);
    append_le16(archive, static_cast<uint16_t>(entries.size()));
    append_le16(archive, static_cast<uint16_t>(entries.size()));
    append_le32(archive, cd_size);
    append_le32(archive, cd_offset);
    append_le16(archive, 0);
    return archive;
}

std::vector<uint8_t>
wrap_crx2(const std::vector<uint8_t>& zip_bytes)
{
    std::vector<uint8_t> out = {'C', 'r', '2', '4'};
    append_le32(out, 2);
    append_le32(out, 8);  // pubkey len
    append_le32(out, 12); // sig len
    out.insert(out.end(), 20, 0xAA);
    out.insert(out.end(), zip_bytes.begin(), zip_bytes.end());
    return out;
}

std::vector<uint8_t>
wrap_crx3(const std::vector<uint8_t>& zip_bytes)
{
    std::vector<uint8_t> out = {'C', 'r', '2', '4'};
    append_le32(out, 3);
    append_le32(out, 24); // protobuf header len
    out.insert(out.end(), 24, 0x55);
    out.insert(out.end(), zip_bytes.begin(), zip_bytes.end());
    return out;
}

void
write_bytes(const std::filesystem::path& path, const std::vector<uint8_t>& data)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

void
write_text(const std::filesystem::path& path, const std::string& text)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

struct TestExtensionFactory : WebExtensions::WebExtensionsRuntime {
    static std::shared_ptr<WebExtensions::WebExtension> create(
        const std::string& id,
        std::shared_ptr<WebExtensions::WebExtensionResources> resources)
    {
        return make_extension(orion::ExtensionId(id), std::move(resources), false);
    }
};

void
maybe_dump_bridge_scripts(const std::string& label, WebExtensions::WebExtension* ext)
{
    const char* dump_dir = std::getenv("ORION_DUMP_JS_DIR");
    if(!dump_dir || !*dump_dir) {
        return;
    }
    const std::filesystem::path out_file = std::filesystem::path(dump_dir) / (label + "_bridge.js");
    std::string combined;
    combined += "window.__extern__ = {};\n";
    WebExtensions::ExtensionImpl extension_impl;
    combined += extension_impl.script_source_for_extension(ext) + "\n";
    combined += WebExtensions::RuntimeImpl::script_source_for_extension(ext) + "\n";
    combined += WebExtensions::I18nImpl::script_source_for_extension(ext) + "\n";
    combined += WebExtensions::TabsV2Impl::script_source_for_extension(ext) + "\n";
    combined += WebExtensions::StorageV2Impl::script_source_for_extension(ext) + "\n";
    combined += WebExtensions::ContextMenusV2Impl::script_source_for_extension(ext) + "\n";
    combined += WebExtensions::WindowsImpl::script_source_for_extension(ext) + "\n";
    combined += WebExtensions::TestImpl::script_source_for_extension(ext) + "\n";
    combined += WebExtensions::native_bridge_script();
    combined += "\n";
    combined += WebExtensions::v2::native_bridge_script({
        .security_profile = WebExtensions::v2::SecurityProfile::BackgroundScript,
        .permissions = ext->permissions(),
    }) + "\n";
    combined += R"compat(
(function(){
    window.chrome = window.chrome || {};
    window.browser = window.browser || {};
    if(window.chrome.action) window.chrome.browserAction = window.chrome.action;
    if(window.browser.action) window.browser.browserAction = window.browser.action;
    for(const key of Object.keys(window.chrome)) {
        if(window.browser[key] === undefined) window.browser[key] = window.chrome[key];
    }
    for(const key of Object.keys(window.browser)) {
        if(window.chrome[key] === undefined) window.chrome[key] = window.browser[key];
    }
})();
)compat";
    combined += "\n";
    combined += WebExtensions::extension_proxy_script_source();
    write_text(out_file, combined);
}

void
test_crx2_crx3_and_malformed_archives(const std::filesystem::path& tmp_dir)
{
    const std::string bom = "\xEF\xBB\xBF";
    const std::string mv3_manifest = bom + R"json({
        "manifest_version": 3,
        "name": "__MSG_extName__",
        "version": "2.4.1",
        "default_locale": "en",
        "description": "__MSG_extDesc__",
        "background": {
            "service_worker": "bg/sw.js",
            "type": "module"
        },
        "action": {
            "default_title": "__MSG_actionTitle__",
            "default_popup": "popup.html",
            "default_icon": {
                "16": "icons/16.png",
                "128": "icons/128.png",
                "48": "icons/48.png"
            }
        },
        "options_ui": {
            "page": "options.html",
            "open_in_tab": true
        },
        "permissions": ["storage", "tabs"],
        "host_permissions": ["https://*.example.com/*"],
        "web_accessible_resources": [
            {
                "resources": ["assets/*.woff2", "injected/script.js"],
                "matches": ["https://*.example.com/*", "*://test.org/*"]
            }
        ]
    })json";

    const std::string locale_json = bom + R"json({
        "extName": { "message": "Orion Chrome MV3 Test" },
        "extDesc": { "message": "Localized MV3 description" },
        "actionTitle": { "message": "Open MV3 Test" }
    })json";

    const std::vector<ZipEntryInput> entries {
        {"manifest.json", mv3_manifest},
        {"_locales/en/messages.json", locale_json},
        {"bg/sw.js", "console.log('sw loaded');"},
        {"popup.html", "<!doctype html><title>Popup</title>"},
        {"options.html", "<!doctype html><title>Options</title>"},
        {"icons/16.png", "PNG16"},
        {"icons/48.png", "PNG48"},
        {"icons/128.png", "PNG128"},
        {"assets/font.woff2", "WOFF2"},
        {"injected/script.js", "console.log('injected');"},
        {"__MACOSX/._manifest.json", "mac garbage"},
        {".DS_Store", "ds store"},
        {"_CodeSignature/CodeResources", "plist"},
        {"../escape.txt", "should not extract"},
    };

    const auto zip_bytes = build_stored_zip(entries);
    const auto crx2_path = tmp_dir / "mv3_v2.crx";
    const auto crx3_path = tmp_dir / "mv3_v3.crx";
    write_bytes(crx2_path, wrap_crx2(zip_bytes));
    write_bytes(crx3_path, wrap_crx3(zip_bytes));

    // CRX2 extraction
    {
        orion::Zipper::Node root;
        auto err = orion::Zipper::create()->extract_to_memory(crx2_path.string(), &root);
        CHECK(!err);
        CHECK(root.children.contains("manifest.json"));
        CHECK(!root.children.contains("__MACOSX"));
        CHECK(!root.children.contains(".DS_Store"));
        CHECK(!root.children.contains("_CodeSignature"));
        CHECK(!root.children.contains(".."));
    }

    // CRX3 inspection + WebExtensionResources loading
    {
        auto inspection = WebExtensions::inspect_extension_package(crx3_path.string());
        CHECK(inspection.ok());
        CHECK(inspection.detected_type == orion::ExtensionType::chrome);
        CHECK_EQ(inspection.name, std::string("Orion Chrome MV3 Test"));
        CHECK_EQ(inspection.description, std::string("Localized MV3 description"));
        CHECK_EQ(inspection.version, std::string("2.4.1"));
        CHECK_EQ(inspection.manifest_version, 3);
        CHECK(inspection.has_options);
        CHECK(inspection.permissions.size() == 3);

        auto resources = WebExtensions::WebExtensionResources::create_from_file(
            orion::ExtensionSku("test-mv3"), orion::ExtensionType::chrome, crx3_path.string());
        CHECK_EQ(resources->scheme(), std::string("chrome-extension"));
        CHECK(resources->background_page_is_service_worker());
        CHECK(resources->background_page_path().has_value());

        auto bg_html_data = resources->data_for_path(*resources->background_page_path());
        CHECK(bg_html_data.has_value());
        std::string bg_html(reinterpret_cast<const char*>(bg_html_data->data), bg_html_data->datalen);
        CHECK(bg_html.find("ServiceWorkerGlobalScope") != std::string::npos);
        CHECK(bg_html.find("type=\"module\"") != std::string::npos);
        CHECK(bg_html.find("src=\"/bg/sw.js\"") != std::string::npos);

        // BOM stripped from /manifest.json resource
        auto manifest_data = resources->data_for_path("/manifest.json");
        CHECK(manifest_data.has_value());
        CHECK(manifest_data->datalen > 0);
        CHECK(manifest_data->data[0] == '{');

        // Web accessible resources checks (MV3)
        CHECK(resources->is_web_accessible_resource("/assets/font.woff2", "sub.example.com"));
        CHECK(resources->is_web_accessible_resource("/assets/font.woff2", "example.com"));
        CHECK(resources->is_web_accessible_resource("/injected/script.js", "test.org"));
        CHECK(!resources->is_web_accessible_resource("/assets/font.woff2", "evil.example.net"));
        CHECK(!resources->is_web_accessible_resource("/bg/sw.js", "example.com"));
        CHECK(!resources->is_web_accessible_resource("/manifest.json", "example.com"));

        // Localization helper
        CHECK_EQ(resources->localize_string("__MSG_actionTitle__"), std::string("Open MV3 Test"));

        // WebExtension object checks: localized title, largest numeric icon (128 > 48 > 16), popup URI
        auto ext = TestExtensionFactory::create("mv3-ext-id", resources);
        CHECK_EQ(ext->default_title().value_or(""), std::string("Open MV3 Test"));
        CHECK_EQ(ext->default_popup_uri().value_or(""), std::string("chrome-extension://mv3-ext-id/popup.html"));
        auto icon = ext->default_icon_data();
        CHECK(icon.has_value());
        CHECK_EQ(std::string(reinterpret_cast<const char*>(icon->data), icon->datalen), std::string("PNG128"));
        maybe_dump_bridge_scripts("chrome_mv3", ext.get());
    }

    // Malformed CRX3 overflow & truncation checks
    {
        std::vector<uint8_t> overflow_crx = {'C', 'r', '2', '4'};
        append_le32(overflow_crx, 3);
        append_le32(overflow_crx, 0xFFFFFFF8u); // 12 + header_len would overflow uint32_t!
        overflow_crx.insert(overflow_crx.end(), 64, 0x00);
        const auto bad_path = tmp_dir / "overflow.crx";
        write_bytes(bad_path, overflow_crx);

        orion::Zipper::Node root;
        auto err = orion::Zipper::create()->extract_to_memory(bad_path.string(), &root);
        CHECK(static_cast<bool>(err));
    }
    {
        std::vector<uint8_t> truncated_crx = {'C', 'r', '2', '4', 3, 0, 0};
        const auto bad_path = tmp_dir / "truncated.crx";
        write_bytes(bad_path, truncated_crx);

        orion::Zipper::Node root;
        auto err = orion::Zipper::create()->extract_to_memory(bad_path.string(), &root);
        CHECK(static_cast<bool>(err));
    }
}

void
test_chrome_mv2_and_webstore_urls(const std::filesystem::path& tmp_dir)
{
    const std::string mv2_manifest = R"json({
        "manifest_version": 2,
        "name": "Chrome MV2 Classic",
        "version": "1.0.5",
        "browser_action": {
            "default_title": "Classic Action",
            "default_icon": {}
        },
        "icons": {
            "16": "icon16.png",
            "64": "icon64.png"
        },
        "background": {
            "scripts": ["bg1.js", "bg2.js"],
            "persistent": false
        },
        "web_accessible_resources": ["styles/*.css", "/shared/helper.js"]
    })json";

    const auto mv2_dir = tmp_dir / "mv2_unpacked";
    write_text(mv2_dir / "manifest.json", mv2_manifest);
    write_text(mv2_dir / "bg1.js", "console.log(1);");
    write_text(mv2_dir / "bg2.js", "console.log(2);");
    write_text(mv2_dir / "icon16.png", "PNG16");
    write_text(mv2_dir / "icon64.png", "PNG64");
    write_text(mv2_dir / "styles" / "theme.css", "body{}");
    write_text(mv2_dir / "shared" / "helper.js", "export {};");

    auto inspection = WebExtensions::inspect_extension_package(mv2_dir.string());
    CHECK(inspection.ok());
    CHECK_EQ(inspection.name, std::string("Chrome MV2 Classic"));
    CHECK_EQ(inspection.manifest_version, 2);

    auto resources = WebExtensions::WebExtensionResources::create_from_file(
        orion::ExtensionSku("test-mv2"), orion::ExtensionType::chrome, mv2_dir.string());
    CHECK(!resources->background_page_is_service_worker());
    CHECK(resources->background_page_path().has_value());
    CHECK(resources->is_web_accessible_resource("/styles/theme.css", "anything.com"));
    CHECK(resources->is_web_accessible_resource("/shared/helper.js", "anything.com"));
    CHECK(!resources->is_web_accessible_resource("/bg1.js", "anything.com"));

    // Empty action.default_icon {} must safely fall back to manifest.icons (64 > 16)
    auto mv2_ext = TestExtensionFactory::create("mv2-ext-id", resources);
    auto mv2_icon = mv2_ext->default_icon_data();
    CHECK(mv2_icon.has_value());
    CHECK_EQ(std::string(reinterpret_cast<const char*>(mv2_icon->data), mv2_icon->datalen), std::string("PNG64"));
    maybe_dump_bridge_scripts("chrome_mv2", mv2_ext.get());

    // Chrome Web Store URL extraction
    auto id1 = WebExtensions::extract_chrome_webstore_extension_id(
        "https://chromewebstore.google.com/detail/dark-reader/eimadpbcbfnmbkopoojfekhnkhdbieeh");
    CHECK(id1.has_value());
    CHECK_EQ(*id1, std::string("eimadpbcbfnmbkopoojfekhnkhdbieeh"));

    auto id2 = WebExtensions::extract_chrome_webstore_extension_id(
        "https://chrome.google.com/webstore/detail/ublock-origin-lite/ddkjiahejlhfcafbddmgiahcphecmpfh?hl=en");
    CHECK(id2.has_value());
    CHECK_EQ(*id2, std::string("ddkjiahejlhfcafbddmgiahcphecmpfh"));

    auto crx_url = WebExtensions::chrome_webstore_crx_url(*id1);
    CHECK(crx_url.find("clients2.google.com/service/update2/crx") != std::string::npos);
    CHECK(crx_url.find("acceptformat=crx2,crx3") != std::string::npos);
    CHECK(crx_url.find("id%3Deimadpbcbfnmbkopoojfekhnkhdbieeh") != std::string::npos);
}

void
test_safari_webextensions_and_native_rejection(const std::filesystem::path& tmp_dir)
{
    const std::string safari_manifest = R"json({
        "manifest_version": 3,
        "name": "Safari WebExt Sample",
        "version": "3.1.0",
        "description": "Cross-platform Safari WebExtension",
        "browser_specific_settings": {
            "safari": {
                "strict_min_version": "16.4"
            }
        },
        "safari_web_extension": {
            "supports_native_messaging": false
        },
        "background": {
            "service_worker": "background.js",
            "persistent": false
        },
        "action": {
            "default_popup": "popup.html",
            "default_icon": {
                "32": "images/icon-32.png",
                "128": "images/icon-128.png"
            }
        },
        "permissions": ["storage", "activeTab"]
    })json";

    // 1) Unpacked .appex bundle
    const auto appex_dir = tmp_dir / "SampleExtension.appex";
    write_text(appex_dir / "Contents" / "Info.plist", "<plist><dict><key>NSExtensionPointIdentifier</key><string>com.apple.Safari.web-extension</string></dict></plist>");
    write_text(appex_dir / "Contents" / "_CodeSignature" / "CodeResources", "sig");
    write_text(appex_dir / "Contents" / "Resources" / ".DS_Store", "ds");
    write_text(appex_dir / "Contents" / "Resources" / "manifest.json", safari_manifest);
    write_text(appex_dir / "Contents" / "Resources" / "background.js", "browser.runtime.onInstalled.addListener(() => {});");
    write_text(appex_dir / "Contents" / "Resources" / "popup.html", "<!doctype html><p>Safari Popup</p>");
    write_text(appex_dir / "Contents" / "Resources" / "images" / "icon-32.png", "PNG32");
    write_text(appex_dir / "Contents" / "Resources" / "images" / "icon-128.png", "PNG128");

    {
        auto inspection = WebExtensions::inspect_extension_package(appex_dir.string());
        CHECK(inspection.ok());
        CHECK(inspection.detected_type == orion::ExtensionType::safari);
        CHECK(inspection.from_safari_bundle);
        CHECK_EQ(inspection.name, std::string("Safari WebExt Sample"));
        CHECK_EQ(inspection.version, std::string("3.1.0"));

        auto resources = WebExtensions::WebExtensionResources::create_from_file(
            orion::ExtensionSku("safari-appex"), orion::ExtensionType::safari, appex_dir.string());
        CHECK_EQ(resources->scheme(), std::string("safari-web-extension"));
        CHECK(resources->data_for_path("/manifest.json").has_value());
        CHECK(resources->data_for_path("/popup.html").has_value());
        CHECK(resources->data_for_path("/images/icon-128.png").has_value());
        CHECK(!resources->data_for_path("/.DS_Store").has_value());

        auto safari_ext = TestExtensionFactory::create("safari-ext-id", resources);
        CHECK_EQ(safari_ext->default_popup_uri().value_or(""), std::string("safari-web-extension://safari-ext-id/popup.html"));
        auto safari_icon = safari_ext->default_icon_data();
        CHECK(safari_icon.has_value());
        CHECK_EQ(std::string(reinterpret_cast<const char*>(safari_icon->data), safari_icon->datalen), std::string("PNG128"));
        maybe_dump_bridge_scripts("safari_webext", safari_ext.get());
    }

    // 2) Unpacked macOS .app bundle containing Contents/PlugIns/*.appex/Contents/Resources/manifest.json
    const auto app_dir = tmp_dir / "SampleSafariHost.app";
    write_text(app_dir / "Contents" / "PlugIns" / "WebExt.appex" / "Contents" / "Resources" / "manifest.json", safari_manifest);
    write_text(app_dir / "Contents" / "PlugIns" / "WebExt.appex" / "Contents" / "Resources" / "background.js", "console.log('safari');");
    write_text(app_dir / "Contents" / "PlugIns" / "WebExt.appex" / "Contents" / "Resources" / "popup.html", "<!doctype html>");

    {
        auto inspection = WebExtensions::inspect_extension_package(app_dir.string());
        CHECK(inspection.ok());
        CHECK(inspection.detected_type == orion::ExtensionType::safari);
        CHECK(inspection.from_safari_bundle);
        CHECK_EQ(inspection.name, std::string("Safari WebExt Sample"));

        auto resources = WebExtensions::WebExtensionResources::create_from_file(
            orion::ExtensionSku("safari-app"), orion::ExtensionType::safari, app_dir.string());
        CHECK_EQ(resources->scheme(), std::string("safari-web-extension"));
        CHECK(resources->data_for_path("/background.js").has_value());
    }

    // 3) Zipped .app bundle with __MACOSX metadata
    const auto zipped_app_path = tmp_dir / "SampleSafariHost.app.zip";
    write_bytes(zipped_app_path, build_stored_zip({
        {"__MACOSX/SampleSafariHost.app/._Contents", "appledouble"},
        {"SampleSafariHost.app/Contents/PlugIns/WebExt.appex/Contents/Resources/manifest.json", safari_manifest},
        {"SampleSafariHost.app/Contents/PlugIns/WebExt.appex/Contents/Resources/background.js", "console.log('zipped');"},
        {"SampleSafariHost.app/Contents/PlugIns/WebExt.appex/Contents/Resources/popup.html", "<!doctype html>"},
    }));
    {
        auto inspection = WebExtensions::inspect_extension_package(zipped_app_path.string());
        CHECK(inspection.ok());
        CHECK(inspection.detected_type == orion::ExtensionType::safari);
        CHECK(inspection.from_safari_bundle);
        CHECK_EQ(inspection.name, std::string("Safari WebExt Sample"));
    }

    // 4) safari-web-extension:// URI scheme parsing
    {
        auto parsed = orion::Uri::parse_strict("safari-web-extension://abc123/popup.html");
        CHECK(parsed.known_scheme() == orion::Uri::Scheme::safari_web_extension);
        CHECK_EQ(parsed.scheme(), std::string("safari-web-extension"));
        CHECK_EQ(parsed.authority(), std::string("abc123"));
        CHECK_EQ(parsed.path(), std::string("/popup.html"));
    }

    // 5) Legacy native-only Safari App Extension (.appex with Mach-O binary & SFSafariExtensionHandler, no manifest.json)
    const auto legacy_appex = tmp_dir / "LegacyNative.appex";
    write_text(
        legacy_appex / "Contents" / "Info.plist",
        "<plist><dict><key>NSExtensionPointIdentifier</key><string>com.apple.Safari.extension</string>"
        "<key>NSExtensionPrincipalClass</key><string>SFSafariExtensionHandler</string></dict></plist>");
    write_bytes(legacy_appex / "Contents" / "MacOS" / "LegacyNative", {0xCF, 0xFA, 0xED, 0xFE, 0, 0, 0, 0});
    {
        auto inspection = WebExtensions::inspect_extension_package(legacy_appex.string());
        CHECK(!inspection.ok());
        CHECK(inspection.status == WebExtensions::PackageInspectionStatus::legacy_native_safari_extension);
        CHECK(!inspection.error_title.empty());
        CHECK(inspection.error_message.find("macOS") != std::string::npos);
        CHECK(inspection.error_message.find("manifest.json") != std::string::npos);
    }

    // 6) Legacy .safariextz archive
    const auto safariextz_path = tmp_dir / "OldLegacy.safariextz";
    write_text(safariextz_path, "xar!");
    {
        auto inspection = WebExtensions::inspect_extension_package(safariextz_path.string());
        CHECK(!inspection.ok());
        CHECK(inspection.status == WebExtensions::PackageInspectionStatus::legacy_native_safari_extension);
        CHECK(inspection.error_message.find("manifest.json") != std::string::npos);
    }
}

void
test_real_crx_dir_if_configured()
{
    const char* env_dir = std::getenv("ORION_TEST_REAL_CRX_DIR");
    if(!env_dir || !*env_dir) {
        return;
    }
    const std::filesystem::path dir(env_dir);
    if(!std::filesystem::is_directory(dir)) {
        return;
    }
    int tested = 0;
    for(const auto& entry : std::filesystem::directory_iterator(dir)) {
        if(entry.path().extension() != ".crx") {
            continue;
        }
        auto inspection = WebExtensions::inspect_extension_package(entry.path().string());
        std::cout << "Real CRX [" << entry.path().filename().string() << "]: "
                  << (inspection.ok() ? "OK" : inspection.error_message)
                  << " | name='" << inspection.name << "'"
                  << " | version='" << inspection.version << "'"
                  << " | MV" << inspection.manifest_version
                  << " | perms=" << inspection.permissions.size() << std::endl;
        CHECK(inspection.ok());
        CHECK(!inspection.name.empty());
        CHECK(inspection.manifest_version == 2 || inspection.manifest_version == 3);

        auto resources = WebExtensions::WebExtensionResources::create_from_file(
            orion::ExtensionSku(entry.path().stem().string()),
            inspection.detected_type,
            entry.path().string());
        CHECK(resources->data_for_path("/manifest.json").has_value());
        CHECK(resources->background_page_path().has_value());
        auto real_ext = TestExtensionFactory::create(entry.path().stem().string(), resources);
        CHECK(real_ext->default_icon_data().has_value());
        CHECK(!real_ext->default_title().value_or("").empty());
        maybe_dump_bridge_scripts("real_" + entry.path().stem().string(), real_ext.get());
        ++tested;
    }
    std::cout << "Verified " << tested << " real Chrome Web Store CRX3 packages." << std::endl;
    CHECK(tested > 0);
}

} // namespace

int
main()
{
    const auto tmp_dir = std::filesystem::temp_directory_path() / "orion_webextensions_compat_tests";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
    std::filesystem::create_directories(tmp_dir, ec);

    test_crx2_crx3_and_malformed_archives(tmp_dir);
    test_chrome_mv2_and_webstore_urls(tmp_dir);
    test_safari_webextensions_and_native_rejection(tmp_dir);
    test_real_crx_dir_if_configured();

    std::filesystem::remove_all(tmp_dir, ec);

    if(g_failures != 0) {
        std::cerr << g_failures << " test assertion(s) FAILED." << std::endl;
        return 1;
    }
    std::cout << "All orion_webextensions_tests PASSED." << std::endl;
    return 0;
}
