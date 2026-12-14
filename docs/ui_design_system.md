# UI design system and the sidebar layout

Orion for Linux follows the 0.6 redesign of orion-windows ("design direction B",
see `docs_ai/ui_design_system.md` there). The address bar, favourites, pinned
tabs and today's tabs live in a sidebar on a window tinted with the active space
(tab group) colour, the top strip shrinks to the page title and page actions, and
the page sits in a rounded frame.

This note covers where that lives in the GTK app and the rules for extending it.

## Layout mode

- `TabLayout` (`settings::tabs::tab_layout`): `standard` = 1, `compact` = 2,
  `vertical` = 3. **`vertical` is the sidebar layout.** The classic layouts must
  keep working.
- **One-time migration (0.6):** profiles without
  `settings::appearance::sidebar_layout_migrated` are switched to the sidebar
  layout with the sidebar shown, once, and the flag is written
  (`main_window_migrate_to_sidebar_layout_once`). After that the user's choice
  stands. The key is the same as on Windows.
- `main_window_apply_sidebar_layout` (main_window.cpp) runs whenever the tab
  layout is read or changes. It sets the window's CSS classes, tells the sidebar
  to switch its chrome (`sidebar_set_sidebar_layout`) and clips the page frame.

## Where things are

| Piece | Code |
| --- | --- |
| Window classes, migration, page title binding | `app/src/window/main_window/main_window.cpp` (sidebar layout section) |
| Address bar and Back/Forward moved into the sidebar | `header_bar_set_sidebar_hosts` in `header/header_bar.cpp` |
| Sidebar chrome switch (classic vs sidebar layout widgets) | `sidebar_set_sidebar_layout` in `sidebar/sidebar.cpp`, widgets in `sidebar/sidebar.blp` |
| Favourite tiles, Pinned rows, space dots | `sidebar/sidebar_layout_sections.cpp` |
| Space colours, site badges, page keys | `app/src/util/design_util.{h,cpp}` |
| Tokens and component styles | end of `app/data/themes.css` |

- The address bar and Back/Forward buttons stay template children of
  `HeaderBar`; only their parent changes. They move into the sidebar only while
  the sidebar is shown inline. When it is hidden or auto-shown over the page they
  return to the toolbar and the user's toolbar customisation applies again.
  `header_bar_process_toolbar_items` reclaims them first and re-hosts them
  afterwards, and dispose brings them home before the template is disposed.
- While they are hosted, the toolbar hides New Tab, Downloads, History and Tab
  Overview, because the sidebar has its own New Tab row and Downloads button.

## Classic layouts (Standard, Compact)

These go further than orion-windows, whose classic layouts are unchanged:

- Toolbar icons are Phosphor in every layout, and toolbar buttons are flat.
  The address bar is the same pill as in the sidebar.
- A Settings (gear) button sits next to the main menu. It is hidden while the
  sidebar layout shows its own Settings button.
- The default Standard toolbar is sidebar, Back/Forward, address, bookmark,
  Downloads and the overflow menu. Privacy, Page Tweaks, Website Settings,
  Share and Tab Overview moved to the overflow menu
  (`profiles_db/toolbar_item.cpp`). Profiles store their toolbar items, so
  existing profiles are reset to the new defaults once
  (`settings::appearance::toolbar_declutter_migrated`).
- The window tint and the rounded page frame stay specific to the sidebar
  layout.

## Tokens: `themes.css`

- Every `--orion-*` token is defined on `#main-window` three times: light (the
  default), `.orion-dark` and `.orion-hc`. A token missing from one of them
  breaks that theme. High contrast uses libadwaita's `--window-*`/`--accent-*`
  colours and drops the space tint.
- `.orion-dark` and `.orion-hc` come from `AdwStyleManager`
  (`main_window_update_theme_classes`). Use them rather than media queries, so
  Orion's own theme setting is respected.
- Window colour: `--orion-window-tint` is an opaque mix of the space colour into
  the base (14% dark, 10% light), from `.orion-space-N` on the window
  (`orion::design::space_css_class(window_id)`).
- New widgets get a CSS class from `themes.css`; do not hard-code colours in C++.

## Icons

- New chrome uses **Phosphor** icons as symbolic SVGs:
  `app/data/icons/scalable/actions/ph-*-symbolic.svg` (MIT, licence next to
  them, listed in `NOTICE`). They were converted from the Phosphor font that
  orion-windows bundles, so both apps draw the same glyphs. Codepoints come from
  the `@phosphor-icons/web` 2.1.1 stylesheet, whose font is the same file.
  `ph-NAME-fill-symbolic` icons come from the Fill font. To add one, convert
  the glyph the same way, then list it in `app/data/app.gresource.xml.in`.
- Toolbar item icons are named in two places: `header_bar.blp` (the buttons)
  and `data_item/toolbar_item.cpp` (overflow menu, Customize Toolbar).

## Favourite tiles

- Tiles are the web bookmarks of the Bookmarks Bar only, one per site, in bar
  order (`util/favorites_util.{h,cpp}`). Unlike Windows, there is no fill-up
  from history: only sites someone chose appear.
- New profiles start with `orion::default_favorites`
  (`core/default_favorites.h`: Kagi Search, DoublOne, the orion-linux repo).
  Existing profiles get them once (`default_favorites_seeded`), placed before
  their current Bookmarks Bar items.
- Right-click a tab: "Add to Favorites" or "Remove from Favorites". Right-click
  a tile: "Copy Link" or "Remove from Favorites". A favourite covers its own
  page and pages below it (`design::favorite_covers`), so `youtube.com/` covers
  every YouTube page, but a GitHub repository favourite does not cover all of
  github.com.
- As on Windows, a tile owns the tab it opens. That tab is not listed in Today.
  The tile shows it as active (selected) or open, and clicking the tile goes
  back to it. If another tab is already on the site, the tile switches to that
  tab instead, and it stays in Today. Middle-click opens an ordinary
  background tab.
- Ownership is a mark on the `AdwTabPage`, so it is per tab group and ends with
  the tab. The tabs list filter (`sidebar_current_window_tabs_view.cpp`) leaves
  marked pages out in the sidebar layout only. Tabs whose tile goes away return
  to Today.

## Command bar

- `window/main_window/command_bar.{blp,h,cpp}` (`Ctrl+T` new-tab mode, `Ctrl+K` replace mode) overlaid in `main_window.blp`, using pure ranking logic in `util/command_bar_search.{h,cpp}`.
- While open, `app.cpp` suppresses window accelerators other than `win.command-bar-new-tab` and `win.command-bar` so shortcuts do not act on tabs behind it.
- The sidebar layout's "+ New tab" row opens it in new-tab mode (as on Windows); other + buttons and the File menu still open a plain new tab.

## Not ported yet

- The new start page and the Settings restyle.
- The host + muted `/path` address display and the inline site icon in the
  address pill.
- The space dots' context menu.
