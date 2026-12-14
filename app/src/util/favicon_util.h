#pragma once

#include <functional>
#include <string>

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

#include <common/src/coroutine.h>

#include "app.h"
#include "window/main_window/orion_window_iface.h"

namespace orion::gtk {

void load_gtk_image_favicon_from_uri(OrionWindow* win, GtkImage* image, const gchar* uri);
async_task<GIcon*> get_icon_for_uri(OrionWindow* win, const orion::Uri& uri);

// Loads a favicon (transfer none GIcon* valid during callback, or nullptr if unavailable):
// checks in-memory cache, WebKitFaviconDatabase (page URL + site root), profiles_db,
// and falls back to fetching the site's first-party <link rel="icon"> / /favicon.ico.
void load_favicon_for_url(OrionWindow* win, const std::string& url, std::function<void(GIcon*)> cb);

// Drops the cached icon of url's site, so the next load_favicon_for_url fetches the current one.
void forget_favicon_for_url(const std::string& url);

} // namespace orion::gtk
