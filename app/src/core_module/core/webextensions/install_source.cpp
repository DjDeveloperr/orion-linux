#include "install_source.h"

#include <common/src/log.h>
#include <common/src/zipper.h>
#include <common/src/dispatch.h>
#include <common/src/coroutine.h>
#include <core/core_api.h>
#include <core/webextensions/package_inspector.h>

using namespace orion;

namespace WebExtensions {

class WebExtensionInstallSourceImpl : public WebExtensionInstallSource {
public:
    WebExtensionInstallSourceImpl(CoreApi* api, const ExtensionInfo& extension, const std::string& filepath);
    void install(orion::ProfileId profile_id, InstallCompletionHandler completion_handler) override;
    std::string file_path() const override { return m_filepath; }

private:
    CoreApi* m_api;
    ExtensionInfo m_extension;
    std::string m_filepath;
};

std::shared_ptr<WebExtensionInstallSource>
WebExtensionInstallSource::create(CoreApi* api, const ExtensionInfo& extension, const std::string& filepath)
{
    return std::make_shared<WebExtensionInstallSourceImpl>(api, extension, filepath);
}

WebExtensionInstallSourceImpl::WebExtensionInstallSourceImpl(
    CoreApi* api, const ExtensionInfo& extension, const std::string& filepath
) : m_api(api), m_extension(extension), m_filepath(filepath)
{
}

void
WebExtensionInstallSourceImpl::install(orion::ProfileId profile_id, InstallCompletionHandler completion_handler)
{
    const ExtensionPackageInspection inspection = inspect_extension_package(m_filepath);
    orion::InstallExtensionQuery query;
    query.profile_id = profile_id;
    query.sku = m_api->internal_store().get_extension_sku(m_extension);
    query.type = m_api->internal_store().get_extension_type(m_extension);
    if(query.type == ExtensionType::not_set && inspection.ok()) {
        query.type = inspection.detected_type;
    }
    query.file_path = m_filepath;
    query.name = m_extension.displayName.value_or("");
    if(query.name.empty() && inspection.ok()) {
        query.name = inspection.name;
    }
    query.description = m_extension.info.value_or("");
    if(query.description.empty() && inspection.ok()) {
        query.description = inspection.description;
    }
    query.version = m_extension.version.value_or("");
    if(query.version.empty() && inspection.ok()) {
        query.version = inspection.version;
    }
    query.has_options = inspection.ok() && inspection.has_options;
    query.icon_ref = m_extension.iconURL.value_or("");
    m_api->install_extension(query, completion_handler);
}

} // namespace WebExtensions
