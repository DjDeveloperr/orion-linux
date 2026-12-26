#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include "context_menu_helper.h"

#include <webkit/webkit.h>
#include <glib/gi18n.h>
#include <string>
#include <vector>
#include <set>
#include <format>

#include <common/src/log.h>
#include "util/text_util.h"
#include "util/variant_util.h"

namespace {

std::string
truncate_selection_label(const std::string& raw, size_t max_chars = 24)
{
    std::string collapsed;
    collapsed.reserve(raw.size());
    bool in_ws = false;
    for (unsigned char c : raw) {
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
            if (!collapsed.empty() && !in_ws) {
                collapsed.push_back(' ');
                in_ws = true;
            }
        } else {
            collapsed.push_back(static_cast<char>(c));
            in_ws = false;
        }
    }
    while (!collapsed.empty() && collapsed.back() == ' ') {
        collapsed.pop_back();
    }

    if (!g_utf8_validate(collapsed.c_str(), -1, nullptr)) {
        if (collapsed.size() > max_chars) {
            return collapsed.substr(0, max_chars) + "…";
        }
        return collapsed;
    }

    glong char_count = g_utf8_strlen(collapsed.c_str(), -1);
    if (char_count <= static_cast<glong>(max_chars)) {
        return collapsed;
    }

    const gchar* end = g_utf8_offset_to_pointer(collapsed.c_str(), static_cast<glong>(max_chars));
    return std::string(collapsed.c_str(), static_cast<size_t>(end - collapsed.c_str())) + "…";
}

struct PipActionData {
    orion::gtk::WeakRefWrapper view_weak;
    double view_x;
    double view_y;

    PipActionData(OrionWebkitWebview* view, double x, double y)
        : view_weak(G_OBJECT(view)), view_x(x), view_y(y)
    {
    }
};

void
on_toggle_pip_activate(GSimpleAction* /*action*/, GVariant* /*param*/, gpointer user_data)
{
    auto* data = static_cast<PipActionData*>(user_data);
    auto view_strong = data->view_weak.lock();
    if (!view_strong) {
        return;
    }

    std::string script = std::format(R"JS(
(() => {{
    try {{
        if (document.pictureInPictureElement) {{
            document.exitPictureInPicture().catch(() => {{}});
            return;
        }}
        const x = {};
        const y = {};
        let video = null;
        if (Number.isFinite(x) && Number.isFinite(y)) {{
            const hit = document.elementFromPoint(x, y);
            if (hit) {{
                video = hit.tagName === 'VIDEO' ? hit : hit.closest('video');
                if (!video) {{
                    const videos = document.querySelectorAll('video');
                    for (const v of videos) {{
                        const r = v.getBoundingClientRect();
                        if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) {{
                            video = v;
                            break;
                        }}
                    }}
                }}
            }}
        }}
        if (!video) {{
            const videos = Array.from(document.querySelectorAll('video'));
            video = videos.find(v => !v.paused && !v.ended) || videos[0] || null;
        }}
        if (video && typeof video.requestPictureInPicture === 'function') {{
            video.disablePictureInPicture = false;
            video.requestPictureInPicture().catch(() => {{}});
        }} else if (video && typeof video.webkitSetPresentationMode === 'function') {{
            const mode = video.webkitPresentationMode === 'picture-in-picture' ? 'inline' : 'picture-in-picture';
            video.webkitSetPresentationMode(mode);
        }}
    }} catch (e) {{}}
}})();
)JS", data->view_x, data->view_y);

    webkit_web_view_evaluate_javascript(
        WEBKIT_WEB_VIEW(view_strong.get()),
        script.c_str(),
        static_cast<gssize>(script.size()),
        nullptr,
        nullptr,
        nullptr,
        nullptr,
        nullptr
    );
}

struct ViewSourceFallbackData {
    orion::gtk::WeakRefWrapper view_weak;
    orion::gtk::WeakRefWrapper win_weak;

    ViewSourceFallbackData(OrionWebkitWebview* view, OrionWindow* win)
        : view_weak(G_OBJECT(view)), win_weak(G_OBJECT(win))
    {
    }
};

void
on_view_page_source_fallback_activate(GSimpleAction* /*action*/, GVariant* /*param*/, gpointer user_data)
{
    auto* data = static_cast<ViewSourceFallbackData*>(user_data);
    auto view_strong = data->view_weak.lock();
    auto win_strong = data->win_weak.lock();
    if (!view_strong || !win_strong) {
        return;
    }

    const gchar* uri = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(view_strong.get()));
    if (!uri || !*uri) {
        return;
    }

    std::string view_source_uri = std::string("view-source:") + uri;
    GAction* open_tab = g_action_map_lookup_action(G_ACTION_MAP(win_strong.get()), "open-uri-in-new-tab");
    if (open_tab) {
        g_action_activate(open_tab, g_variant_new_string(view_source_uri.c_str()));
    }
}

WebKitContextMenuItem*
find_stock_item(WebKitContextMenu* menu, WebKitContextMenuAction target_action)
{
    if (!menu) {
        return nullptr;
    }
    GList* items = webkit_context_menu_get_items(menu);
    for (GList* l = items; l != nullptr; l = l->next) {
        auto* item = static_cast<WebKitContextMenuItem*>(l->data);
        if (webkit_context_menu_item_get_stock_action(item) == target_action) {
            return item;
        }
    }
    return nullptr;
}

bool
has_stock_action(WebKitContextMenu* menu, WebKitContextMenuAction target_action)
{
    return find_stock_item(menu, target_action) != nullptr;
}

} // namespace

void
ContextMenuHelper::add_new_item(std::vector<WebKitContextMenuItem*>& vec, WebKitContextMenuItem* item)
{
    if (!item) {
        return;
    }
    g_object_ref_sink(item);
    vec.push_back(item);
}

void
ContextMenuHelper::add_preserved_item(std::vector<WebKitContextMenuItem*>& vec, WebKitContextMenuItem* item)
{
    if (!item) {
        return;
    }
    g_object_ref(item);
    vec.push_back(item);
}

ContextMenuHelper::~ContextMenuHelper()
{
    auto release_vec = [](std::vector<WebKitContextMenuItem*>& vec) {
        for (WebKitContextMenuItem* item : vec) {
            if (item) {
                g_object_unref(item);
            }
        }
        vec.clear();
    };

    release_vec(editable_items);
    release_vec(image_items);
    release_vec(link_items);
    release_vec(media_items);
    release_vec(selection_items);
    release_vec(always_items);
}

ContextMenuHelper::ContextMenuHelper(const ContextMenuParams& params)
{
    OrionWebkitWebview* view = params.view;
    OrionWindow* win = params.win;
    WebKitContextMenu* incoming = params.incoming_menu;
    GActionMap* map = G_ACTION_MAP(win);

    auto push_back_item_from_gaction = [this](
        std::vector<WebKitContextMenuItem*>& vec,
        GActionMap* action_map,
        const char* action_name,
        const char* label,
        GVariant* target)
    {
        GAction* action = g_action_map_lookup_action(action_map, action_name);
        if (action) {
            add_new_item(vec, webkit_context_menu_item_new_from_gaction(action, label, target));
            return true;
        }
        return false;
    };

    // 1. Editable items (preserve WebKitGTK spellcheck suggestions at top when present)
    {
        bool added_spelling = false;
        if (incoming) {
            GList* items = webkit_context_menu_get_items(incoming);
            for (GList* l = items; l != nullptr; l = l->next) {
                auto* item = static_cast<WebKitContextMenuItem*>(l->data);
                WebKitContextMenuAction act = webkit_context_menu_item_get_stock_action(item);
                if (act == WEBKIT_CONTEXT_MENU_ACTION_SPELLING_GUESS ||
                    act == WEBKIT_CONTEXT_MENU_ACTION_NO_GUESSES_FOUND ||
                    act == WEBKIT_CONTEXT_MENU_ACTION_IGNORE_SPELLING ||
                    act == WEBKIT_CONTEXT_MENU_ACTION_LEARN_SPELLING)
                {
                    add_preserved_item(editable_items, item);
                    added_spelling = true;
                }
            }
        }
        if (added_spelling) {
            add_new_item(editable_items, webkit_context_menu_item_new_separator());
        }

        add_new_item(editable_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_CUT));
        add_new_item(editable_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_COPY));
        add_new_item(editable_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_PASTE));
        add_new_item(editable_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_DELETE));
        add_new_item(editable_items, webkit_context_menu_item_new_separator());
        add_new_item(editable_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_SELECT_ALL));
        add_new_item(editable_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_INSERT_EMOJI));
        add_new_item(editable_items, webkit_context_menu_item_new_separator());
        add_new_item(editable_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_UNICODE));
    }

    // 2. Image items
    {
        if (!params.image_uri.empty()) {
            orion::gtk::VariantWrapper image_var(params.image_uri);
            push_back_item_from_gaction(image_items, map, "open-uri-in-new-tab", _("Open Image in New Tab"), image_var.get());
        }
        add_new_item(image_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_OPEN_IMAGE_IN_NEW_WINDOW));
        add_new_item(image_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_DOWNLOAD_IMAGE_TO_DISK));
        add_new_item(image_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_COPY_IMAGE_TO_CLIPBOARD));
        add_new_item(image_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_COPY_IMAGE_URL_TO_CLIPBOARD));
    }

    // 3. Link items
    {
        add_new_item(link_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_OPEN_LINK));

        orion::gtk::VariantWrapper link_var(params.link_uri);
        push_back_item_from_gaction(link_items, map, "open-uri-in-new-tab", _("Open Link in New Tab"), link_var.get());
        push_back_item_from_gaction(link_items, map, "open-uri-in-new-window", _("Open Link in New Window"), link_var.get());
        push_back_item_from_gaction(link_items, map, "open-uri-in-new-private-window", _("Open Link in New Private Window"), link_var.get());
        if (params.enable_link_preview_window) {
            orion::gtk::VariantWrapper preview_var = orion::gtk::VariantWrapper::Tuple(params.link_uri, params.x, params.y);
            push_back_item_from_gaction(link_items, map, "open-uri-in-preview-window", _("Open Link in Preview Window"), preview_var.get());
        }

        add_new_item(link_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_DOWNLOAD_LINK_TO_DISK));
        add_new_item(link_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_COPY_LINK_TO_CLIPBOARD));
    }

    // 4. Media items (<video> and <audio>)
    {
        bool is_audio =
            (has_stock_action(incoming, WEBKIT_CONTEXT_MENU_ACTION_COPY_AUDIO_LINK_TO_CLIPBOARD) ||
             has_stock_action(incoming, WEBKIT_CONTEXT_MENU_ACTION_DOWNLOAD_AUDIO_TO_DISK) ||
             has_stock_action(incoming, WEBKIT_CONTEXT_MENU_ACTION_OPEN_AUDIO_IN_NEW_WINDOW)) &&
            !has_stock_action(incoming, WEBKIT_CONTEXT_MENU_ACTION_COPY_VIDEO_LINK_TO_CLIPBOARD) &&
            !has_stock_action(incoming, WEBKIT_CONTEXT_MENU_ACTION_DOWNLOAD_VIDEO_TO_DISK) &&
            !has_stock_action(incoming, WEBKIT_CONTEXT_MENU_ACTION_OPEN_VIDEO_IN_NEW_WINDOW);

        // Play / Pause (preserve WebKitGTK's live stateful item when available)
        if (WebKitContextMenuItem* play_item = find_stock_item(incoming, WEBKIT_CONTEXT_MENU_ACTION_MEDIA_PLAY)) {
            add_preserved_item(media_items, play_item);
        } else if (WebKitContextMenuItem* pause_item = find_stock_item(incoming, WEBKIT_CONTEXT_MENU_ACTION_MEDIA_PAUSE)) {
            add_preserved_item(media_items, pause_item);
        } else {
            add_new_item(media_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_MEDIA_PLAY));
        }

        // Mute / Unmute
        if (WebKitContextMenuItem* mute_item = find_stock_item(incoming, WEBKIT_CONTEXT_MENU_ACTION_MEDIA_MUTE)) {
            add_preserved_item(media_items, mute_item);
        } else {
            add_new_item(media_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_MEDIA_MUTE));
        }

        // Loop
        if (WebKitContextMenuItem* loop_item = find_stock_item(incoming, WEBKIT_CONTEXT_MENU_ACTION_TOGGLE_MEDIA_LOOP)) {
            add_preserved_item(media_items, loop_item);
        } else {
            add_new_item(media_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_TOGGLE_MEDIA_LOOP));
        }

        // Show / Hide Controls
        if (WebKitContextMenuItem* controls_item = find_stock_item(incoming, WEBKIT_CONTEXT_MENU_ACTION_TOGGLE_MEDIA_CONTROLS)) {
            add_preserved_item(media_items, controls_item);
        } else {
            add_new_item(media_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_TOGGLE_MEDIA_CONTROLS));
        }

        // Picture-in-Picture (video only)
        if (!is_audio) {
            GSimpleAction* pip_action = g_simple_action_new("toggle-picture-in-picture", nullptr);
            auto* pip_data = new PipActionData(view, params.view_x, params.view_y);
            g_signal_connect_data(
                pip_action,
                "activate",
                G_CALLBACK(on_toggle_pip_activate),
                pip_data,
                +[](gpointer data, GClosure*) { delete static_cast<PipActionData*>(data); },
                static_cast<GConnectFlags>(0)
            );
            add_new_item(media_items, webkit_context_menu_item_new_from_gaction(
                G_ACTION(pip_action), _("Picture-in-Picture"), nullptr));
            g_object_unref(pip_action);
        }

        add_new_item(media_items, webkit_context_menu_item_new_separator());

        // Open Video/Audio in New Tab
        if (!params.media_uri.empty()) {
            orion::gtk::VariantWrapper media_var(params.media_uri);
            push_back_item_from_gaction(
                media_items,
                map,
                "open-uri-in-new-tab",
                is_audio ? _("Open Audio in New Tab") : _("Open Video in New Tab"),
                media_var.get()
            );
        }

        // Copy Video/Audio Address
        WebKitContextMenuAction copy_media_action = is_audio
            ? WEBKIT_CONTEXT_MENU_ACTION_COPY_AUDIO_LINK_TO_CLIPBOARD
            : WEBKIT_CONTEXT_MENU_ACTION_COPY_VIDEO_LINK_TO_CLIPBOARD;
        if (WebKitContextMenuItem* copy_item = find_stock_item(incoming, copy_media_action)) {
            add_preserved_item(media_items, copy_item);
        } else {
            add_new_item(media_items, webkit_context_menu_item_new_from_stock_action_with_label(
                copy_media_action,
                is_audio ? _("Copy Audio Address") : _("Copy Video Address")));
        }

        // Save Video/Audio As…
        WebKitContextMenuAction download_media_action = is_audio
            ? WEBKIT_CONTEXT_MENU_ACTION_DOWNLOAD_AUDIO_TO_DISK
            : WEBKIT_CONTEXT_MENU_ACTION_DOWNLOAD_VIDEO_TO_DISK;
        if (WebKitContextMenuItem* dl_item = find_stock_item(incoming, download_media_action)) {
            add_preserved_item(media_items, dl_item);
        } else {
            add_new_item(media_items, webkit_context_menu_item_new_from_stock_action_with_label(
                download_media_action,
                is_audio ? _("Save Audio As…") : _("Save Video As…")));
        }
    }

    // 5. Selection items
    {
        add_new_item(selection_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_COPY));
        if (!params.selected_text.empty() && !params.search_uri.empty()) {
            std::string snippet = truncate_selection_label(params.selected_text);
            std::string engine_name = params.search_engine_name.empty() ? std::string(_("Web")) : params.search_engine_name;
            std::string search_label = orion::text::translatef("Search %s for “%s”", engine_name.c_str(), snippet.c_str());
            orion::gtk::VariantWrapper search_var(params.search_uri);
            push_back_item_from_gaction(selection_items, map, "open-uri-in-new-tab", search_label.c_str(), search_var.get());
        }
        add_new_item(selection_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_SELECT_ALL));
    }

    // 6. Page items (always_items)
    {
        GAction* back_action = orion_webkit_webview_get_go_back_action(view);
        add_new_item(always_items, webkit_context_menu_item_new_from_gaction(back_action, _("Go Back"), nullptr));

        GAction* forward_action = orion_webkit_webview_get_go_forward_action(view);
        add_new_item(always_items, webkit_context_menu_item_new_from_gaction(forward_action, _("Go Forward"), nullptr));

        add_new_item(always_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_STOP));
        add_new_item(always_items, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_RELOAD));

        add_new_item(always_items, webkit_context_menu_item_new_separator());

        push_back_item_from_gaction(always_items, map, "save-page", _("Save Page As…"), nullptr);

        // Prefer win.print-page if registered, fall back to existing win.print
        if (!push_back_item_from_gaction(always_items, map, "print-page", _("Print…"), nullptr)) {
            push_back_item_from_gaction(always_items, map, "print", _("Print…"), nullptr);
        }

        // Prefer win.view-page-source if registered, then existing win.view-source, otherwise fall back to opening view-source:<uri>
        if (!push_back_item_from_gaction(always_items, map, "view-page-source", _("View Page Source"), nullptr) &&
            !push_back_item_from_gaction(always_items, map, "view-source", _("View Page Source"), nullptr)) {
            GSimpleAction* vs_action = g_simple_action_new("view-page-source-fallback", nullptr);
            auto* vs_data = new ViewSourceFallbackData(view, win);
            g_signal_connect_data(
                vs_action,
                "activate",
                G_CALLBACK(on_view_page_source_fallback_activate),
                vs_data,
                +[](gpointer data, GClosure*) { delete static_cast<ViewSourceFallbackData*>(data); },
                static_cast<GConnectFlags>(0)
            );
            add_new_item(always_items, webkit_context_menu_item_new_from_gaction(
                G_ACTION(vs_action), _("View Page Source"), nullptr));
            g_object_unref(vs_action);
        }
    }
}

void
ContextMenuHelper::populate(WebKitContextMenu* menu, const std::vector<HitTestUtil::Element>& elements, bool inspector)
{
    webkit_context_menu_remove_all(menu);

    for (size_t element_index = 0; element_index < elements.size(); element_index++)
    {
        const auto& vector = get_correct_vector(elements.at(element_index));
        for (size_t i = 0; i < vector.size(); i++)
        {
            webkit_context_menu_append(menu, vector.at(i));
        }

        if (element_index < elements.size() - 1)
        {
            webkit_context_menu_append(menu, webkit_context_menu_item_new_separator());
        }
    }

    if (inspector) {
        webkit_context_menu_append(menu, webkit_context_menu_item_new_separator());
        webkit_context_menu_append(menu, webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_INSPECT_ELEMENT));
    }
}

std::vector<WebKitContextMenuItem*>&
ContextMenuHelper::get_correct_vector(HitTestUtil::Element element)
{
    switch (element)
    {
    case HitTestUtil::Element::editable:
        return editable_items;
    case HitTestUtil::Element::image:
        return image_items;
    case HitTestUtil::Element::link:
        return link_items;
    case HitTestUtil::Element::media:
        return media_items;
    case HitTestUtil::Element::scrollbar:
        return always_items;
    case HitTestUtil::Element::selection:
        return selection_items;
    case HitTestUtil::Element::all:
        return always_items;
    }
    return always_items;
}

void
ContextMenuHelper::print_context_menu_actions(WebKitContextMenu* menu)
{
    if (!menu) {
        return;
    }

    GList* items = webkit_context_menu_get_items(menu);
    for (GList* l = items; l != nullptr; l = l->next) {
        auto* item = static_cast<WebKitContextMenuItem*>(l->data);
        WebKitContextMenuAction action = webkit_context_menu_item_get_stock_action(item);

        orion::log_debug("Action ID: %d", static_cast<int>(action));
    }
}

#endif
