#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include <common/src/coroutine.h>
#include <core/core_api.h>
#include <core/webextensions/runtime.h>

namespace WebExtensions {

class WebNavigationV2Impl : public v2::WebNavigationV2 {
public:
    void set_profile_world(std::weak_ptr<orion::bridge::ProfileWorld> profile_world);

    void getFrame(
        v2::Promise<v2::WebNavigationFrameDetails> promise,
        const v2::WebNavigationGetFrameDetails& details) override;
    void getAllFrames(
        v2::Promise<std::vector<v2::WebNavigationFrameDetails>> promise,
        const v2::WebNavigationGetAllFramesDetails& details) override;

    void notify_navigation_event(
        WebExtensionNavigationPhase phase,
        int64_t tab_id,
        const std::string& url,
        int frame_id = 0,
        int parent_frame_id = -1,
        const std::string& error = {});

    void remove_tab(int64_t tab_id);
    void clear_all();

private:
    struct FrameState {
        int frame_id = 0;
        int parent_frame_id = -1;
        std::string url;
        bool error_occurred = false;
        std::string document_id;
    };

    detached_task get_frame_fallback(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<v2::WebNavigationFrameDetails> promise,
        int tab_id,
        int frame_id);
    detached_task get_all_frames_fallback(
        std::weak_ptr<orion::bridge::ProfileWorld> profile_world,
        v2::Promise<std::vector<v2::WebNavigationFrameDetails>> promise,
        int tab_id);

    std::weak_ptr<orion::bridge::ProfileWorld> m_profile_world;
    std::map<int64_t, std::map<int, FrameState>> m_frames;
    uint64_t m_next_document_seq = 1;
};

} // namespace WebExtensions
