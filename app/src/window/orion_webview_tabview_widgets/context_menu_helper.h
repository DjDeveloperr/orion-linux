#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#pragma once

#include <vector>
#include <webkit/webkit.h>
#include <string>
#include <functional>
#include <algorithm>
#include <set>
#include <optional>

#include "util/hit_test_util.h"
#include "window/main_window/orion_window_iface.h"
#include "window/orion_webview_tabview_widgets/orion_webkit_webview.h"

struct ContextMenuParams {
    OrionWebkitWebview* view{};
    OrionWindow* win{};
    WebKitContextMenu* incoming_menu{};
    std::string link_uri;
    std::string image_uri;
    std::string media_uri;
    std::string selected_text;
    std::string search_engine_name;
    std::string search_uri;
    double x{};
    double y{};
    double view_x{};
    double view_y{};
    bool enable_link_preview_window{};
};

class ContextMenuHelper {
public:
    explicit ContextMenuHelper(const ContextMenuParams& params);
    ~ContextMenuHelper();

    ContextMenuHelper(const ContextMenuHelper&) = delete;
    ContextMenuHelper& operator=(const ContextMenuHelper&) = delete;

    void populate(WebKitContextMenu* menu, const std::vector<HitTestUtil::Element>& elements, bool inspector);
    void print_context_menu_actions(WebKitContextMenu* menu);

private:
    std::vector<WebKitContextMenuItem*> editable_items;
    std::vector<WebKitContextMenuItem*> image_items;
    std::vector<WebKitContextMenuItem*> link_items;
    std::vector<WebKitContextMenuItem*> media_items;
    std::vector<WebKitContextMenuItem*> selection_items;
    std::vector<WebKitContextMenuItem*> always_items;

    void add_new_item(std::vector<WebKitContextMenuItem*>& vec, WebKitContextMenuItem* item);
    void add_preserved_item(std::vector<WebKitContextMenuItem*>& vec, WebKitContextMenuItem* item);
    std::vector<WebKitContextMenuItem*>& get_correct_vector(HitTestUtil::Element);
};

#endif
