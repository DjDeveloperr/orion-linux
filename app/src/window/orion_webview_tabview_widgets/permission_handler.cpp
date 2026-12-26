#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include "permission_handler.h"
#include <memory>
#include <unordered_map>
#include <utility>
#include "../util/text_util.h"
#include <common/src/log.h>
#include "../main_window/main_window.h"
#include <core/settings.h>

namespace {

enum class ResolvedPermissionAction {
    allow,
    deny,
    ask,
};

template <typename EnumT, typename GlobalSettingT>
void resolve_website_permission_setting(
    orion::ProfileId profile_id,
    const std::string& website,
    const char* key_name,
    const GlobalSettingT& global_setting,
    EnumT allow_val,
    EnumT deny_val,
    std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
    std::function<void(bool)> callback)
{
    auto finish_with_enum = [request_ultra_ptr, callback, allow_val, deny_val](EnumT val) {
        WebKitPermissionRequest* request = WEBKIT_PERMISSION_REQUEST(request_ultra_ptr->get());
        if (val == allow_val) {
            webkit_permission_request_allow(request);
            callback(true);
        } else if (val == deny_val) {
            webkit_permission_request_deny(request);
            callback(true);
        } else {
            callback(false);
        }
    };

    orion::GetSettingForWebsiteOrDefaultQuery query{
        .profile_id = profile_id,
        .website = website,
        .key_name = key_name,
    };

    global_core_api->get_setting_for_website_or_default(
        query,
        [profile_id, global_setting, finish_with_enum, callback](orion::GetSettingForWebsiteOrDefaultReply reply) {
            if (reply.err) {
                VERIFY_LOG(reply.err);
                callback(false);
                return;
            }

            int64_t raw_value = 0;
            if (orion::Error err = orion::settings::unmarshal_value(reply.value, &raw_value); err) {
                VERIFY_LOG(err);
                callback(false);
                return;
            }

            EnumT resolved = static_cast<EnumT>(raw_value);
            if (resolved == EnumT::not_set) {
                // Explicit per-site row stored as not_set: fall back to global default for all websites.
                global_core_api->get_setting(
                    profile_id,
                    global_setting,
                    [finish_with_enum, callback](orion::GetSettingReply<EnumT> all_reply) {
                        if (all_reply.err) {
                            VERIFY_LOG(all_reply.err);
                            callback(false);
                            return;
                        }
                        finish_with_enum(all_reply.value);
                    });
                return;
            }

            finish_with_enum(resolved);
        });
}

template <typename EnumT>
void persist_website_permission_setting(
    orion::ProfileId profile_id,
    const std::string& website,
    const char* key_name,
    EnumT value,
    const char* log_label)
{
    global_core_api->set_setting_raw(
        global_core_api->create_set_setting_query_for_website_integer({
            .profile_id = profile_id,
            .key_name = key_name,
            .value = static_cast<int64_t>(value),
            .default_value = static_cast<int64_t>(EnumT::not_set),
            .website = website,
        }),
        [website, value, log_label](orion::SetSettingReply<std::string> reply) {
            VERIFY_LOG(reply.err);
            orion::log_debug(
                "%s permission persistently set to %lld for website '%s'",
                log_label,
                static_cast<long long>(value),
                website.c_str()
            );
        });
}

template <typename HandlerT>
PermissionHandler* get_or_create_handler_for_profile(
    std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>>& cache,
    orion::ProfileId profile_id)
{
    auto it = cache.find(profile_id.value);
    if (it != cache.end()) {
        return it->second.get();
    }
    auto handler = HandlerT::create(profile_id);
    PermissionHandler* raw = handler.get();
    cache.emplace(profile_id.value, std::move(handler));
    return raw;
}

class ClipboardPermissionHandler : public PermissionHandler {
public:
    explicit ClipboardPermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<ClipboardPermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef("Allow “%s” to access your clipboard?", website.c_str());
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return false;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "clipboard_default_setting",
            orion::settings::ClipboardWebsiteSetting::allow,
            "clipboard"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "clipboard_default_setting",
            orion::settings::ClipboardWebsiteSetting::dont_allow,
            "clipboard"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        using orion::settings::ClipboardWebsiteSetting;
        resolve_website_permission_setting(
            m_profile_id,
            website,
            "clipboard_default_setting",
            orion::settings::websites::clipboard_default_setting_for_all_websites,
            ClipboardWebsiteSetting::allow,
            ClipboardWebsiteSetting::dont_allow,
            std::move(request_ultra_ptr),
            std::move(callback)
        );
    }

private:
    orion::ProfileId m_profile_id{};
};

class DeviceInfoPermissionHandler : public PermissionHandler {
public:
    explicit DeviceInfoPermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<DeviceInfoPermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef("Allow “%s” to access information about your media devices?", website.c_str());
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return true;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "device_info_default_setting",
            orion::settings::DeviceInfoWebsiteSetting::allow,
            "device_info"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "device_info_default_setting",
            orion::settings::DeviceInfoWebsiteSetting::dont_allow,
            "device_info"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        using orion::settings::DeviceInfoWebsiteSetting;
        resolve_website_permission_setting(
            m_profile_id,
            website,
            "device_info_default_setting",
            orion::settings::websites::device_info_default_setting_for_all_websites,
            DeviceInfoWebsiteSetting::allow,
            DeviceInfoWebsiteSetting::dont_allow,
            std::move(request_ultra_ptr),
            std::move(callback)
        );
    }

private:
    orion::ProfileId m_profile_id{};
};

// Test website: https://mylocation.org/
class GeolocationPermissionHandler : public PermissionHandler {
public:
    explicit GeolocationPermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<GeolocationPermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef("The website “%s” would like to use your current location.", website.c_str());
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return true;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "location_default_setting",
            orion::settings::LocationWebsiteSetting::allow,
            "location"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "location_default_setting",
            orion::settings::LocationWebsiteSetting::deny,
            "location"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        using orion::settings::LocationWebsiteSetting;
        resolve_website_permission_setting(
            m_profile_id,
            website,
            "location_default_setting",
            orion::settings::websites::location_default_setting_for_all_websites,
            LocationWebsiteSetting::allow,
            LocationWebsiteSetting::deny,
            std::move(request_ultra_ptr),
            std::move(callback)
        );
    }

private:
    orion::ProfileId m_profile_id{};
};

class MediaKeySystemPermissionHandler : public PermissionHandler {
public:
    explicit MediaKeySystemPermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<MediaKeySystemPermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef(
            "Allow “%s” to play protected media content?",
            website.c_str()
        );
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return true;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "media_key_system_default_setting",
            orion::settings::MediaKeySystemWebsiteSetting::allow,
            "media_key_system"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "media_key_system_default_setting",
            orion::settings::MediaKeySystemWebsiteSetting::dont_allow,
            "media_key_system"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        using orion::settings::MediaKeySystemWebsiteSetting;
        resolve_website_permission_setting(
            m_profile_id,
            website,
            "media_key_system_default_setting",
            orion::settings::websites::media_key_system_default_setting_for_all_websites,
            MediaKeySystemWebsiteSetting::allow,
            MediaKeySystemWebsiteSetting::dont_allow,
            std::move(request_ultra_ptr),
            std::move(callback)
        );
    }

private:
    orion::ProfileId m_profile_id{};
};

class NotificationPermissionHandler : public PermissionHandler {
public:
    explicit NotificationPermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<NotificationPermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef(
            "“%s” is requesting permission to send desktop notifications.",
            website.c_str()
        );
    }

    std::string
    secondary_description() override
    {
        return _("Desktop notification settings can be managed in Settings > Websites > Notifications.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::binary;
    }

    bool
    is_auto_deny_on_http() override
    {
        return true;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "notifications_default_setting",
            orion::settings::NotificationsWebsiteSetting::allow,
            "notifications"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "notifications_default_setting",
            orion::settings::NotificationsWebsiteSetting::dont_allow,
            "notifications"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        using orion::settings::NotificationsWebsiteSetting;
        resolve_website_permission_setting(
            m_profile_id,
            website,
            "notifications_default_setting",
            orion::settings::websites::notifications_default_setting_for_all_websites,
            NotificationsWebsiteSetting::allow,
            NotificationsWebsiteSetting::dont_allow,
            std::move(request_ultra_ptr),
            std::move(callback)
        );
    }

private:
    orion::ProfileId m_profile_id{};
};

class PointerLockPermissionHandler : public PermissionHandler {
public:
    explicit PointerLockPermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<PointerLockPermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef("Allow “%s” to lock your mouse pointer?", website.c_str());
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return false;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "pointer_lock_default_setting",
            orion::settings::PointerLockWebsiteSetting::allow,
            "pointer_lock"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "pointer_lock_default_setting",
            orion::settings::PointerLockWebsiteSetting::dont_allow,
            "pointer_lock"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        using orion::settings::PointerLockWebsiteSetting;
        resolve_website_permission_setting(
            m_profile_id,
            website,
            "pointer_lock_default_setting",
            orion::settings::websites::pointer_lock_default_setting_for_all_websites,
            PointerLockWebsiteSetting::allow,
            PointerLockWebsiteSetting::dont_allow,
            std::move(request_ultra_ptr),
            std::move(callback)
        );
    }

private:
    orion::ProfileId m_profile_id{};
};

class CameraPermissionHandler : public PermissionHandler {
public:
    explicit CameraPermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<CameraPermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef("Allow %s to use your camera?", website.c_str());
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return true;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "camera_default_setting",
            orion::settings::CameraWebsiteSetting::allow,
            "camera"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "camera_default_setting",
            orion::settings::CameraWebsiteSetting::deny,
            "camera"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        using orion::settings::CameraWebsiteSetting;
        resolve_website_permission_setting(
            m_profile_id,
            website,
            "camera_default_setting",
            orion::settings::websites::camera_default_setting_for_all_websites,
            CameraWebsiteSetting::allow,
            CameraWebsiteSetting::deny,
            std::move(request_ultra_ptr),
            std::move(callback)
        );
    }

private:
    orion::ProfileId m_profile_id{};
};

class MicrophonePermissionHandler : public PermissionHandler {
public:
    explicit MicrophonePermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<MicrophonePermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef("Allow %s to use your microphone?", website.c_str());
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return true;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "microphone_default_setting",
            orion::settings::MicrophoneWebsiteSetting::allow,
            "microphone"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "microphone_default_setting",
            orion::settings::MicrophoneWebsiteSetting::deny,
            "microphone"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        using orion::settings::MicrophoneWebsiteSetting;
        resolve_website_permission_setting(
            m_profile_id,
            website,
            "microphone_default_setting",
            orion::settings::websites::microphone_default_setting_for_all_websites,
            MicrophoneWebsiteSetting::allow,
            MicrophoneWebsiteSetting::deny,
            std::move(request_ultra_ptr),
            std::move(callback)
        );
    }

private:
    orion::ProfileId m_profile_id{};
};

class CameraAndMicrophonePermissionHandler : public PermissionHandler {
public:
    explicit CameraAndMicrophonePermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<CameraAndMicrophonePermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef("Allow %s to use your camera and microphone?", website.c_str());
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return true;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "camera_default_setting",
            orion::settings::CameraWebsiteSetting::allow,
            "camera"
        );
        persist_website_permission_setting(
            m_profile_id,
            website,
            "microphone_default_setting",
            orion::settings::MicrophoneWebsiteSetting::allow,
            "microphone"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "camera_default_setting",
            orion::settings::CameraWebsiteSetting::deny,
            "camera"
        );
        persist_website_permission_setting(
            m_profile_id,
            website,
            "microphone_default_setting",
            orion::settings::MicrophoneWebsiteSetting::deny,
            "microphone"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        struct State {
            bool camera_done = false;
            bool mic_done = false;
            ResolvedPermissionAction camera = ResolvedPermissionAction::ask;
            ResolvedPermissionAction mic = ResolvedPermissionAction::ask;
            std::shared_ptr<orion::gtk::GObjectPtr> request;
            std::function<void(bool)> callback;
        };

        auto state = std::make_shared<State>();
        state->request = std::move(request_ultra_ptr);
        state->callback = std::move(callback);

        auto try_finish = [state]() {
            if (!state->camera_done || !state->mic_done) {
                return;
            }
            WebKitPermissionRequest* req = WEBKIT_PERMISSION_REQUEST(state->request->get());
            if (state->camera == ResolvedPermissionAction::deny ||
                state->mic == ResolvedPermissionAction::deny) {
                webkit_permission_request_deny(req);
                state->callback(true);
            } else if (state->camera == ResolvedPermissionAction::allow &&
                       state->mic == ResolvedPermissionAction::allow) {
                webkit_permission_request_allow(req);
                state->callback(true);
            } else {
                state->callback(false);
            }
        };

        auto query_one = [profile_id = m_profile_id, website, state, try_finish](
            const char* key_name,
            bool is_camera)
        {
            orion::GetSettingForWebsiteOrDefaultQuery query{
                .profile_id = profile_id,
                .website = website,
                .key_name = key_name,
            };
            global_core_api->get_setting_for_website_or_default(
                query,
                [profile_id, state, try_finish, is_camera](orion::GetSettingForWebsiteOrDefaultReply reply) {
                    auto apply_value = [state, try_finish, is_camera](int64_t raw_val) {
                        // CameraWebsiteSetting and MicrophoneWebsiteSetting share the exact layout:
                        // not_set=0, ask=1, deny=2, allow=3
                        ResolvedPermissionAction action = ResolvedPermissionAction::ask;
                        if (raw_val == static_cast<int64_t>(orion::settings::CameraWebsiteSetting::allow)) {
                            action = ResolvedPermissionAction::allow;
                        } else if (raw_val == static_cast<int64_t>(orion::settings::CameraWebsiteSetting::deny)) {
                            action = ResolvedPermissionAction::deny;
                        }
                        if (is_camera) {
                            state->camera = action;
                            state->camera_done = true;
                        } else {
                            state->mic = action;
                            state->mic_done = true;
                        }
                        try_finish();
                    };

                    if (reply.err) {
                        VERIFY_LOG(reply.err);
                        apply_value(static_cast<int64_t>(orion::settings::CameraWebsiteSetting::ask));
                        return;
                    }

                    int64_t raw_value = 0;
                    if (orion::Error err = orion::settings::unmarshal_value(reply.value, &raw_value); err) {
                        VERIFY_LOG(err);
                        apply_value(static_cast<int64_t>(orion::settings::CameraWebsiteSetting::ask));
                        return;
                    }

                    if (raw_value == 0) {
                        if (is_camera) {
                            global_core_api->get_setting(
                                profile_id,
                                orion::settings::websites::camera_default_setting_for_all_websites,
                                [apply_value](orion::GetSettingReply<orion::settings::CameraWebsiteSetting> all_reply) {
                                    apply_value(all_reply.err ? 1 : static_cast<int64_t>(all_reply.value));
                                });
                        } else {
                            global_core_api->get_setting(
                                profile_id,
                                orion::settings::websites::microphone_default_setting_for_all_websites,
                                [apply_value](orion::GetSettingReply<orion::settings::MicrophoneWebsiteSetting> all_reply) {
                                    apply_value(all_reply.err ? 1 : static_cast<int64_t>(all_reply.value));
                                });
                        }
                        return;
                    }

                    apply_value(raw_value);
                });
        };

        query_one("camera_default_setting", true);
        query_one("microphone_default_setting", false);
    }

private:
    orion::ProfileId m_profile_id{};
};

class ScreenSharingPermissionHandler : public PermissionHandler {
public:
    explicit ScreenSharingPermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<ScreenSharingPermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef("Allow %s to share your screen?", website.c_str());
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return true;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "screen_sharing_default_setting",
            orion::settings::ScreenSharingWebsiteSetting::allow,
            "screen_sharing"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "screen_sharing_default_setting",
            orion::settings::ScreenSharingWebsiteSetting::deny,
            "screen_sharing"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        using orion::settings::ScreenSharingWebsiteSetting;
        resolve_website_permission_setting(
            m_profile_id,
            website,
            "screen_sharing_default_setting",
            orion::settings::websites::screen_sharing_default_setting_for_all_websites,
            ScreenSharingWebsiteSetting::allow,
            ScreenSharingWebsiteSetting::deny,
            std::move(request_ultra_ptr),
            std::move(callback)
        );
    }

private:
    orion::ProfileId m_profile_id{};
};

class UserMediaPermissionHandler : public PermissionHandler {
public:
    explicit UserMediaPermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<UserMediaPermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef("Allow %s to access your media devices?", website.c_str());
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return true;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "camera_default_setting",
            orion::settings::CameraWebsiteSetting::allow,
            "camera"
        );
        persist_website_permission_setting(
            m_profile_id,
            website,
            "microphone_default_setting",
            orion::settings::MicrophoneWebsiteSetting::allow,
            "microphone"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "camera_default_setting",
            orion::settings::CameraWebsiteSetting::deny,
            "camera"
        );
        persist_website_permission_setting(
            m_profile_id,
            website,
            "microphone_default_setting",
            orion::settings::MicrophoneWebsiteSetting::deny,
            "microphone"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        callback(false);
    }

private:
    orion::ProfileId m_profile_id{};
};

class WebsiteDataAccessPermissionHandler : public PermissionHandler {
public:
    explicit WebsiteDataAccessPermissionHandler(orion::ProfileId profile_id)
        : m_profile_id(profile_id)
    {
    }

    static std::unique_ptr<PermissionHandler>
    create(orion::ProfileId profile_id)
    {
        return std::make_unique<WebsiteDataAccessPermissionHandler>(profile_id);
    }

    std::string
    primary_description(std::string website) override
    {
        return orion::text::translatef(
            "Allow “%s” to access cookies and website data across sites?",
            website.c_str()
        );
    }

    std::string
    secondary_description() override
    {
        return _("You can change this setting in Orion Websites preferences.");
    }

    TypeOfDialog
    get_type_of_dialog() override
    {
        return TypeOfDialog::quadruplet;
    }

    bool
    is_auto_deny_on_http() override
    {
        return true;
    }

    void
    allow_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "website_data_access_default_setting",
            orion::settings::WebsiteDataAccessWebsiteSetting::allow,
            "website_data_access"
        );
    }

    void
    deny_persistently(const std::string& website) override
    {
        persist_website_permission_setting(
            m_profile_id,
            website,
            "website_data_access_default_setting",
            orion::settings::WebsiteDataAccessWebsiteSetting::dont_allow,
            "website_data_access"
        );
    }

    void
    start_request(
        const std::string& website,
        std::shared_ptr<orion::gtk::GObjectPtr> request_ultra_ptr,
        std::function<void(bool)> callback) override
    {
        using orion::settings::WebsiteDataAccessWebsiteSetting;
        resolve_website_permission_setting(
            m_profile_id,
            website,
            "website_data_access_default_setting",
            orion::settings::websites::website_data_access_default_setting_for_all_websites,
            WebsiteDataAccessWebsiteSetting::allow,
            WebsiteDataAccessWebsiteSetting::dont_allow,
            std::move(request_ultra_ptr),
            std::move(callback)
        );
    }

private:
    orion::ProfileId m_profile_id{};
};

} // namespace

PermissionHandler*
PermissionHandler::get_camera_handler(orion::ProfileId profile_id)
{
    static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
    return get_or_create_handler_for_profile<CameraPermissionHandler>(cache, profile_id);
}

PermissionHandler*
PermissionHandler::get_microphone_handler(orion::ProfileId profile_id)
{
    static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
    return get_or_create_handler_for_profile<MicrophonePermissionHandler>(cache, profile_id);
}

PermissionHandler*
PermissionHandler::get_camera_and_microphone_handler(orion::ProfileId profile_id)
{
    static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
    return get_or_create_handler_for_profile<CameraAndMicrophonePermissionHandler>(cache, profile_id);
}

PermissionHandler*
PermissionHandler::get_screen_sharing_handler(orion::ProfileId profile_id)
{
    static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
    return get_or_create_handler_for_profile<ScreenSharingPermissionHandler>(cache, profile_id);
}

PermissionHandler*
PermissionHandler::get_static_permission_handler_for(WebKitPermissionRequest* request, orion::ProfileId profile_id)
{
    if (WEBKIT_IS_CLIPBOARD_PERMISSION_REQUEST(request)) {
        static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
        return get_or_create_handler_for_profile<ClipboardPermissionHandler>(cache, profile_id);
    } else if (WEBKIT_IS_DEVICE_INFO_PERMISSION_REQUEST(request)) {
        static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
        return get_or_create_handler_for_profile<DeviceInfoPermissionHandler>(cache, profile_id);
    } else if (WEBKIT_IS_GEOLOCATION_PERMISSION_REQUEST(request)) {
        static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
        return get_or_create_handler_for_profile<GeolocationPermissionHandler>(cache, profile_id);
    } else if (WEBKIT_IS_MEDIA_KEY_SYSTEM_PERMISSION_REQUEST(request)) {
        static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
        return get_or_create_handler_for_profile<MediaKeySystemPermissionHandler>(cache, profile_id);
    } else if (WEBKIT_IS_NOTIFICATION_PERMISSION_REQUEST(request)) {
        static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
        return get_or_create_handler_for_profile<NotificationPermissionHandler>(cache, profile_id);
    } else if (WEBKIT_IS_POINTER_LOCK_PERMISSION_REQUEST(request)) {
        static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
        return get_or_create_handler_for_profile<PointerLockPermissionHandler>(cache, profile_id);
    } else if (WEBKIT_IS_USER_MEDIA_PERMISSION_REQUEST(request)) {
        WebKitUserMediaPermissionRequest* user_media_request = WEBKIT_USER_MEDIA_PERMISSION_REQUEST(request);
        gboolean is_video = webkit_user_media_permission_is_for_video_device(user_media_request);
        gboolean is_audio = webkit_user_media_permission_is_for_audio_device(user_media_request);
        gboolean is_display = webkit_user_media_permission_is_for_display_device(user_media_request);

        if (is_display) {
            return get_screen_sharing_handler(profile_id);
        } else if (is_video && is_audio) {
            return get_camera_and_microphone_handler(profile_id);
        } else if (is_video) {
            return get_camera_handler(profile_id);
        } else if (is_audio) {
            return get_microphone_handler(profile_id);
        }
        static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
        return get_or_create_handler_for_profile<UserMediaPermissionHandler>(cache, profile_id);
    } else if (WEBKIT_IS_WEBSITE_DATA_ACCESS_PERMISSION_REQUEST(request)) {
        static std::unordered_map<int64_t, std::unique_ptr<PermissionHandler>> cache;
        return get_or_create_handler_for_profile<WebsiteDataAccessPermissionHandler>(cache, profile_id);
    } else {
        orion::log_warning("get_static_permission_handler_for: unsupported permission request type: %s",
            G_OBJECT_TYPE_NAME(request));
        return nullptr;
    }
}

#endif
