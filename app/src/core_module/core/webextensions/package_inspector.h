#pragma once

#include <common/src/zipper.h>
#include <core/dto/extension_dto.h>

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace WebExtensions {

enum class PackageInspectionStatus {
    ok = 0,
    not_found,
    invalid_archive,
    missing_manifest,
    invalid_manifest,
    legacy_native_safari_extension,
};

struct ExtensionPackageInspection {
    PackageInspectionStatus status = PackageInspectionStatus::invalid_archive;
    orion::ExtensionType detected_type = orion::ExtensionType::not_set;
    std::string name;
    std::string description;
    std::string version;
    int manifest_version = 0;
    bool has_options = false;
    bool from_safari_bundle = false;
    std::vector<std::string> permissions;
    std::string error_title;
    std::string error_message;

    bool ok() const { return status == PackageInspectionStatus::ok; }
};

std::string strip_utf8_bom(std::string_view input);

const orion::Zipper::Node* locate_manifest_root(
    const orion::Zipper::Node& root,
    bool* out_from_safari_bundle = nullptr);

std::map<std::string, std::string> load_locale_messages(
    const orion::Zipper::Node& manifest_root,
    const std::optional<std::string>& default_locale);

std::string localize_manifest_string(
    const std::string& value,
    const std::map<std::string, std::string>& messages);

std::optional<std::string> extract_chrome_webstore_extension_id(
    const std::string& url_or_id);

std::string chrome_webstore_crx_url(const std::string& extension_id);

ExtensionPackageInspection inspect_extension_package(const std::string& path);

} // namespace WebExtensions
