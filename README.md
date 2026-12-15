<div align="center">

<img src="app/data/icons/orion-logo.png" alt="DoublOne Orion logo" width="128" height="128">

# DoublOne Orion for Linux

*(formerly Orion for Linux by Kagi)*

A WebKit web browser for Linux with a native GTK4 and libadwaita interface.<br>
*Fast, calm, keyboard-first browsing, maintained by DoublOne Studios.*

</div>
<br>

<div align="center">

[![License: Apache 2.0](https://img.shields.io/badge/License-Apache%202.0-B84A62?style=flat&labelColor=5E192A)](LICENSE)
[![Platform: Linux, x86_64 and aarch64](https://img.shields.io/badge/Platform-Linux%20x86__64%20%7C%20aarch64-B84A62?style=flat&labelColor=5E192A&logo=linux&logoColor=white)](#requirements)
[![Release](https://img.shields.io/github/v/release/DoublOne-Studios/orion-linux?include_prereleases&label=Release&color=B84A62&labelColor=5E192A&style=flat&logo=github)](https://github.com/DoublOne-Studios/orion-linux/releases)
[![Downloads](https://img.shields.io/github/downloads/DoublOne-Studios/orion-linux/total?label=Downloads&color=B84A62&labelColor=5E192A&style=flat&logo=github)](https://github.com/DoublOne-Studios/orion-linux/releases)
[![GitHub Stars](https://img.shields.io/github/stars/DoublOne-Studios/orion-linux?label=Stars&color=B84A62&labelColor=5E192A&style=flat&logo=github)](https://github.com/DoublOne-Studios/orion-linux/stargazers)

[![C++20](https://img.shields.io/badge/C%2B%2B20-00599C?style=flat&logo=cplusplus&logoColor=white)](https://isocpp.org/)
[![GTK 4](https://img.shields.io/badge/GTK%204-4A86CF?style=flat&logo=gtk&logoColor=white)](https://www.gtk.org/)
[![libadwaita](https://img.shields.io/badge/libadwaita-4A86CF?style=flat&logo=gnome&logoColor=white)](https://gnome.pages.gitlab.gnome.org/libadwaita/)
[![WebKitGTK](https://img.shields.io/badge/WebKitGTK-0066CC?style=flat&logo=safari&logoColor=white)](https://webkitgtk.org/)
[![Flatpak](https://img.shields.io/badge/Flatpak-4A90D9?style=flat&logo=flatpak&logoColor=white)](https://flatpak.org/)

</div>

<div align="center">

[**Releases**](https://github.com/DoublOne-Studios/orion-linux/releases) ·
[**Report an issue**](https://github.com/DoublOne-Studios/orion-linux/issues) ·
[**Ideas**](https://github.com/DoublOne-Studios/orion-linux/discussions/categories/ideas) ·
[**Orion for Windows**](https://github.com/DoublOne-Studios/orion-windows) ·
[**Development guide**](Development.md)

</div>

---

## Status

> [!NOTE]
> This is DoublOne Orion for Linux, maintained by DoublOne Studios.
> It is **beta / pre-release software** (`0.6.0` beta and newer): core browsing
> features work, and several features expected of a production browser are
> still missing or in progress. Flatpak bundles for x86_64 and aarch64 are
> published on
> [GitHub Releases](https://github.com/DoublOne-Studios/orion-linux/releases).
> It is not yet recommended as your primary browser.

## Contents

- [About](#about)
- [What's new in 0.6](#whats-new-in-06)
- [Architecture](#architecture)
- [Browser features](#browser-features)
- [Installing](#installing)
- [Building from source](#building-from-source)
- [Project layout](#project-layout)
- [Development documentation](#development-documentation)
- [Getting help](#getting-help)
- [License and trademarks](#license-and-trademarks)
- [Credits](#credits)

## About

Orion was created by Kagi Inc. In October 2026, Kagi decided to make Orion for
Linux and Windows open source and to hand stewardship of both to DoublOne
Studios, which now develops and maintains them independently. Read the
announcement: [doubl.one/orion](https://doubl.one/orion), and Kagi's post,
[An Update on Orion for Linux and Windows](https://blog.kagi.com/update-orion-linux-windows).

The last Kagi-maintained release was 0.4.3 beta. Orion for macOS and iOS
continues to be developed by Kagi and is not part of this project.

What sets this browser apart:

- **WebKit-based, not a Chromium fork.** The engine is upstream WebKitGTK.
  Orion adds the browser shell, the extension engine and the privacy layer
  around it.
- **Native Linux UI.** GTK4 with libadwaita, following GNOME conventions. UI
  layouts are authored in Blueprint (`.blp`) files and compiled at build time.
- **Private by default.** EasyList and EasyPrivacy ad and tracker blocking are
  on out of the box, along with WebKit's Intelligent Tracking Prevention.
- **Same core as Orion for Windows.** Both browsers share one engine for
  bookmarks, history, settings and extensions, so improvements reach both
  ([Orion for Windows](https://github.com/DoublOne-Studios/orion-windows)).

## What's new in 0.6

0.6 brings the redesigned interface from Orion for Windows 0.6 to Linux.

| Change | Details |
|---|---|
| Sidebar layout | The new default. The address bar, favourite tiles, pinned tabs and today's tabs live in a sidebar; the window is tinted with the active space's colour and the page sits in a rounded frame. Existing profiles switch once; the classic Standard and Compact layouts remain available. |
| Command Bar | `Ctrl+T` opens it for a new tab and `Ctrl+K` for the current tab. It searches open tabs, history, bookmarks and browser actions, ranked the same way as on Windows. |
| Favourites | Favourites are the Bookmarks Bar, shown as tiles. Add and remove them from the tab and tile menus. New profiles start with Kagi Search, DoublOne and this repository. |
| Phosphor icons | Bundled Phosphor icons in every layout, and a decluttered default toolbar. Page tools moved to the overflow menu. |
| Favicons | Downloads are size- and time-limited, and very large images are skipped. |
| Privacy | Credentials, cookies and session tokens are never written to logs. |
| Releases | DoublOne app ID (`com.doublone.Orion`), new logo, and Flatpak bundles for x86_64 and aarch64 built in CI. |

See [docs/ui_design_system.md](docs/ui_design_system.md) for how the sidebar
layout is built and how to extend it.

## Architecture

The codebase has two layers: a GTK4/libadwaita application and a UI-agnostic
C++20 core library.

```
┌─────────────────────────────────────────┐
│  Orion app (C++ / GTK4 / libadwaita)    │
│  app/src: windows, dialogs, actions,    │
│  sidebar, command bar, Blueprint UI     │
└──────────────┬──────────────────────────┘
               │ CoreApi façade (C++20 coroutines)
               ▼        ▲ generated RPC bridge (IDL)
┌─────────────────────────────────────────┐
│  orion_core (C++20, UI-agnostic)        │
│  app/src/core_module: profiles, sqlite, │
│  history, bookmarks, extensions, sync   │
└──────────────┬──────────────────────────┘
               │
               ▼
┌─────────────────────────────────────────┐
│  WebKitGTK                              │
│  system library or built from source    │
└─────────────────────────────────────────┘
```

| Layer | Location | Responsibility |
|---|---|---|
| Application | `app/src/` | The GTK4/libadwaita program. Entry points are `main.cpp` (process) and `app.cpp` (application lifecycle). About 90 dialogs, each a Blueprint file plus C++. |
| Core | `app/src/core_module/` | The `orion_core` C++20 library. Owns storage, models, the extension engine and the WebKit bridge. Shared with Orion for Windows. |
| Engine | `app/src/core_module/third_party/WebKit` or the system | WebKitGTK, either the distribution's library or built from the WebKit submodule. |

<details>
<summary><strong>Application layer in detail</strong></summary>

<br>

| Directory | Contents |
| --- | --- |
| `app/src/window/` | The main window and dialogs: tab bar, sidebar, command bar, settings, password and bookmark managers. |
| `app/src/window/orion_webview_tabview_widgets/` | `OrionWebkitWebview`, a `WebKitWebView` subclass. Handles permission prompts, certificate errors, autofill script injection and web-process crashes. |
| `app/src/action/` | The action map that wires menu and toolbar commands to behaviour. `app/src/action/main_window/action_map.cpp` is the source of truth for which features are live. |
| `app/src/accel/` | Keyboard accelerator registration (about 99 shortcuts). |
| `app/src/content_block/` | Compiles bundled and custom filter lists into WebKit content filters. |
| `app/src/webextensions/` | GTK-side host objects the core attaches extensions to: webviews, tabs, context menus, clipboard, profiles. |
| `app/src/data_item/` | GTK list models for tabs, bookmarks, history, passwords and downloads. |
| `app/src/util/` | Shared helpers, including command bar search, favourites, favicons and design tokens. |
| `app/src/platform/libsecret/` | GNOME Keyring backend for stored passwords. |
| `app/data/` | GResources: CSS and themes, Phosphor icons, internal HTML pages, scripts and the bundled filter lists. |

</details>

<details>
<summary><strong>Core layer in detail</strong></summary>

<br>

| Directory | Contents |
| --- | --- |
| `core/core_api.h` | The `orion::CoreApi` façade. The UI reaches all core services through it: profiles, history, bookmarks, settings, downloads, extensions. |
| `core/db/` | Thin sqlite3 wrapper: prepared statements, transactions, migrations. |
| `core/profiles_db/` | The persistent model: bookmarks, history, passwords, downloads, favicons, extensions, filter lists, search engines, settings and session snapshots. |
| `core/webextensions/` | The extension engine: install store, background pages and service workers, extension storage. |
| `core/webkit_bridge/` | The generated RPC bridge between core and UI. |
| `core/form_analyzer/` | Parses login forms to drive password autofill. |
| `core/sync/` and `sync/` | Profile export and import to a folder, plus the incomplete account sync library. |
| `common/src/` | Shared utilities: C++20 coroutines, run loop, crypto, zip, JSON, CSV. Covered by CTest unit tests. |
| `third_party/` | Git submodules: WebKit, sqlite, libzip, libuv, libsecret, zlib, pugixml and others. |

</details>

**Design principles**

- **A façade and a generated bridge.** The UI calls the core through
  `CoreApi` with C++20 coroutines (`AWAIT(...)`). The core calls back through
  an RPC bridge generated at build time from IDL files in
  `core_module/core/webkit_bridge/codegen/` by Go generators that CMake
  downloads itself.
- **Services injected from the UI.** Password storage (libsecret) and the file
  downloader live in the UI layer and are registered with the core at startup.
- **WebKitGTK's process model.** One UI process plus web processes per
  `WebKitWebContext`. Each profile world (normal and private) gets its own web
  context, so extension pages and private browsing are isolated from normal
  browsing. Web-process crashes open a crash reporter.
- **One database.** Structured data lives in a single sqlite database
  (`profiles.db`). Passwords go to the Secret Service (GNOME Keyring) through
  libsecret, or the Portal Secret API inside Flatpak; the database keeps only
  their metadata.
- **Sandboxed in Flatpak.** Flatpak builds run in the bubblewrap sandbox with
  network, Wayland/X11, audio, the downloads folder and DRI devices shared.

## Browser features

The menu bar is a port of the macOS Orion menu, so some items appear but are
disabled because no handler exists yet. The registered actions in
`app/src/action/main_window/action_map.cpp` are the source of truth for what
works.

### Implemented

| Area | Highlights |
|---|---|
| Tabs and windows | Sidebar layout (default), spaces with colour tinting, favourite tiles, pinned tabs, nested tabs, tab switcher, hover previews, session restore, private windows and tabs, focus mode |
| Command Bar | `Ctrl+T` / `Ctrl+K` quick launcher searching open tabs, history, bookmarks and browser actions |
| Profiles | Separate data per profile, icons and colours, per-profile windows and settings, export and import |
| Navigation and search | Many built-in search engines (default Kagi), custom engines, Start Page with search recommendations |
| History and bookmarks | History with time-range clearing, bookmark folders and bar, HTML import and export |
| Downloads | Pause, resume, open, show in file manager, automatic cleanup |
| Passwords | Password manager, save prompts, autofill, CSV import and export, TOTP codes, stored in GNOME Keyring |
| Privacy | Built-in ad and tracker blocking, Intelligent Tracking Prevention, element hiding, cookie controls, tracker parameter stripping |
| Page experience | Reader mode, zoom, user agent switching, PDF viewing and export, install site as app |
| Appearance | Light, dark and system themes, custom accent colours, Phosphor icons, layout choice (Sidebar / Standard / Compact), customizable toolbar |
| Extensions | Chrome and Firefox extensions loaded from disk, toolbar buttons and popovers, background pages and service workers (partial API support) |

<details>
<summary><strong>Full list of implemented features</strong></summary>

<br>

**Tabs, windows and profiles**
- Sidebar layout with favourite tiles, pinned rows and space dots
- Tabs: create, close, duplicate, pin, mute, suspend, reorder, nested (parent and child) tabs, tab switcher, hover previews
- Command Bar on `Ctrl+T` (new tab) and `Ctrl+K` (current tab)
- Session restore: reopen the last closed tab or window, restore all windows from the last session, workspace snapshots
- Classic Standard and Compact layouts
- Multiple profiles with icons and colours, per-profile windows and settings
- Private windows and private tabs
- Focus mode windows

**Data**
- Favourites, shown as tiles and backed by the Bookmarks Bar
- Bookmarks: folders, bookmarks bar, sidebar, import and export (Netscape HTML)
- History view and clear history with time-range options
- Downloads: pause, resume, open, show in file manager, automatic cleanup
- Password manager: add, edit, delete, remember and update prompts, CSV import and export, TOTP two-factor codes
- Password autofill using an injected script world and form analysis
- Profile export and import to a folder

**Privacy and content blocking**
- Ad and tracker blocking with ABP/EasyList syntax. Bundled lists: EasyList,
  EasyPrivacy, AdGuard site-specific rules, Fanboy's Annoyance, Hagezi Pro Plus
  Mini, Privacy Essentials. Custom filter URLs are supported and lists
  update automatically.
- Intelligent Tracking Prevention (WebKit ITP), globally and per site
- Per-page privacy popover showing blocked requests
- Element hiding ("Erase Elements")
- Cookie controls: scheduled cookie deletion, per-site cookie settings, website data manager
- Tracker parameter stripping from URLs

**Extensions**
- Load unpacked or packaged (`.xpi`) Chrome and Firefox extensions from disk
- Extension manager, per-extension permissions view, toolbar buttons and popovers, keyboard shortcuts
- Background pages and service workers

**Navigation and search**
- Built-in search engines (Kagi, Google, DuckDuckGo, Startpage and others), custom engines, per-profile defaults
- Address bar navigation and search
- Start Page with configurable search recommendations

**Page experience**
- Reader mode with font, width and colour options
- Zoom and per-site default zoom
- User agent switching (Chrome, Firefox, Safari, mobile, custom), per site
- Compatibility mode (Safari user agent), globally and per site
- Fullscreen, PDF viewing (WebKit built-in), export page as PDF
- Install site as app
- Light, dark and system themes, custom accent colours
- Customizable toolbar

**Security and developer tools**
- HTTP authentication dialogs
- TLS certificate viewer and certificate error pages
- Permission prompts for geolocation, notifications, clipboard, pointer lock, screen sharing, camera and microphone
- Per-site permission and content defaults (JavaScript, popups, autoplay, downloads and more)
- WebKit Web Inspector
- Crash reporter

</details>

### Not yet implemented

These are features a user would expect from a production browser that are
missing, stubbed or only partly working today.

| Area | Missing or partial |
|---|---|
| Sync | Cross-device cloud sync is disabled; only local profile export and import to a folder works. The account sync library exists, but its server interface is not implemented. |
| Updates | No in-app update check. Flatpak users update through their package manager. |
| Page tools | Printing (the dialog opens, but produces no output); spell-check (toggles disabled); translation; screenshots; notes; RSS feed indicator; picture-in-picture menu action |
| Address bar | Autocomplete and search suggestions (the completion UI is not connected to a model) |
| Extension stores | "Install from Chrome Web Store / Firefox Add-ons" only opens the store; extensions must be loaded from disk |
| Media and security | DRM (EME/Widevine); web push notifications; persistent camera and microphone grants; automatic HTTPS upgrades; credit card and address autofill |
| Settings | Language switching and the default font picker are disabled |
| Developer tools | Console, network, storage, layers, profiling, responsive design mode and experimental features menu items are stubs; the Web Inspector itself works |
| macOS-only items | Text substitutions, speech, dictation and window tiling appear in the ported menu but are disabled |

### Web extension limitations

> [!WARNING]
> The extension engine is early-stage, and many popular extensions will not
> work yet. Content scripts are not applied.

Per the in-tree tracker (`app/src/core_module/docs/webextensions_api_tracker/`):

- `scripting` is a mock: no programmatic injection, and content scripts are
  not applied.
- `webRequest` and `webNavigation` are mocks: listeners receive no events.
- `storage.sync` and `storage.managed` have no backend.
- `permissions` does not prompt for or persist host grants.
- `runtime.connectNative` (native messaging) is rejected.
- `notifications` calls succeed but display nothing.
- Badge and icon setters on `action` / `browserAction` discard their values.
- `tabs` / `windows` query filters are ignored, and lifecycle events are not
  emitted.
- `alarms` do not persist across restarts, and `i18n` is fixed to `en-US`.

## Installing

Set up Flatpak first if you haven't ([flatpak.org/setup](https://flatpak.org/setup/);
on Ubuntu: `sudo apt install flatpak`). Then download the Flatpak bundle for your
architecture from [GitHub Releases](https://github.com/DoublOne-Studios/orion-linux/releases),
install and run it:

```
flatpak remote-add --if-not-exists --user flathub https://dl.flathub.org/repo/flathub.flatpakrepo
flatpak install --user flathub org.gnome.Platform//51
flatpak install --user orion-linux-0.6.0-x86_64.flatpak
flatpak run com.doublone.Orion
```

Use the `aarch64` bundle on 64-bit ARM machines. The first two commands
install the GNOME 51 runtime the bundle runs on; skip them if you already
have it. If this is your first Flatpak app, log out and back in once so Orion
appears in your app menu with its icon.

To update, install the newer bundle the same way; your profile is kept. To
uninstall: `flatpak uninstall --user com.doublone.Orion` (add `--delete-data`
to also remove your profile).

## Building from source

### Requirements

| Requirement | Details |
|---|---|
| Operating system | Linux, x86_64 or aarch64. Orion does not build natively on macOS; use a Linux VM. |
| GTK and libadwaita | GTK 4.18+ and libadwaita 1.7+ for full functionality (for example Ubuntu 25.04+ or Fedora 42+). Older libadwaita falls back to compatibility layouts for some dialogs. |
| Toolchain | CMake 3.24+, Ninja, a C++20 compiler, Python 3 and Go. CMake downloads a pinned Go toolchain for code generation. |
| Memory | When building WebKit from source, about 3 to 4 GiB of RAM per CPU core. |

Clone the repository and its submodules. Skip the WebKit submodule unless you
plan to build WebKit yourself:

```
git clone https://github.com/DoublOne-Studios/orion-linux.git
cd orion-linux
git config submodule.third_party/WebKit.update none
git submodule update --init --recursive
```

### Quick start: system WebKitGTK (recommended)

Links against your distribution's WebKitGTK, so it builds in minutes rather
than hours. On Ubuntu:

```
sudo apt install -y git g++ make cmake ninja-build pkg-config python3 python3-gi golang zip gettext \
  libgtk-4-dev libadwaita-1-dev libsecret-1-dev libsoup-3.0-dev libfontconfig-dev \
  libbz2-dev libwebp-dev libglib2.0-dev libcurl4-openssl-dev libssl-dev libwebkitgtk-6.0-dev

cmake --preset linux-system-webkit-release
cmake --build --preset linux-system-webkit-release
./build/linux-system-webkit-release/app/oriongtk
```

### Flatpak bundle

This is how CI builds the release bundles. It uses the WebKitGTK in the GNOME
runtime, so no WebKit build is needed:

```
sudo apt install -y flatpak cmake ninja-build appstream appstream-compose
cmake --preset flatpak-system-webkit-release
cmake --build --preset flatpak-system-webkit-release
flatpak install --user install/flatpak-system-webkit-release/oriongtk.flatpak
flatpak run com.doublone.Orion
```

### Building WebKit from source

The `flatpak-webkit-*` and `linux-webkit-*` presets build WebKit from the
submodule (initialize it with `git submodule update --init --recursive`
without skipping WebKit). This takes around 30 minutes on a 20-core machine
with 64 GiB of RAM. Limit the cores to match your memory:

```
cmake --preset flatpak-webkit-release
taskset -c 0-15 cmake --build --preset flatpak-webkit-release
```

Build on bare metal where you can: virtual machines and WSL can cause build
errors.

<details>
<summary><strong>Exporting a Flatpak repository and bundle</strong></summary>

<br>

Useful for a Flatpak Manager release. The resulting ZIP, in
`build/flatpak-webkit-release/flatpak-export/orion-$ARCH.zip`, contains both
the bundle and a Flatpak repository directory.

```
( BRANCH=$(git branch --show-current) ARCH=$(uname -m) && mkdir -p build/flatpak-webkit-release/flatpak-export/$BRANCH/$ARCH && flatpak build-export build/flatpak-webkit-release/flatpak-export/$BRANCH/$ARCH/repo build/flatpak-webkit-release/export beta && cp install/flatpak-webkit-release/oriongtk.flatpak build/flatpak-webkit-release/flatpak-export/$BRANCH/$ARCH/ && ( cd build/flatpak-webkit-release/flatpak-export && zip -qr orion-$ARCH.zip $BRANCH/$ARCH/ ) )
```

</details>

### Presets

Every preset has a `debug` and a `release` variant.

| Preset | Purpose |
|---|---|
| `linux-system-webkit-*` | Native build against the system WebKitGTK |
| `flatpak-system-webkit-release` | Flatpak bundle against the GNOME runtime's WebKitGTK (used by CI) |
| `linux-webkit-*` | Native build with WebKit built from source; needs the full dependency list in [Development.md](Development.md) |
| `flatpak-webkit-*` | Flatpak bundle with WebKit built from source |
| `linux-*` | UI-only build without WebKit, for faster UI iteration; some features are unavailable |

Run the unit tests with `ctest --test-dir build/<preset> --output-on-failure`.
CI builds the app and runs the tests on every pull request.

## Project layout

| Directory | Contents |
|---|---|
| `app/src/` | GTK UI sources (`window/`, `action/`, `accel/`, `util/` and more) |
| `app/src/core_module/` | The `orion_core` library: storage, extensions, WebKit bridge |
| `app/src/core_module/third_party/` | Git submodules (WebKit, sqlite, libzip and more) |
| `app/data/` | GResources: CSS, icons, filter lists, scripts |
| `app/tools/blueprint-compiler/` | Vendored Blueprint compiler |
| `cmake/` | Packaging, AppStream metadata and Flatpak helpers |
| `docs/` | Doxygen sources and design notes |
| `scripts/` | Helper scripts for building, installing and running |
| `.github/workflows/` | CI: app build and tests, core module tests, Flatpak bundles |

## Development documentation

- [Development.md](Development.md): build variants, dependencies and developing on macOS through a VM
- [docs/ui_design_system.md](docs/ui_design_system.md): the 0.6 sidebar layout and design system
- [docs/mainpage.md](docs/mainpage.md): Doxygen landing page with an architecture overview
- [NewDialog.md](NewDialog.md): how to add a new dialog with Blueprint
- [app/src/core_module/BUILDING.md](app/src/core_module/BUILDING.md): core library build details
- `app/src/core_module/docs/webextensions_api_tracker/`: WebExtensions API support tracker

## Getting help

| Topic | Where to go |
|---|---|
| Bugs | [GitHub Issues](https://github.com/DoublOne-Studios/orion-linux/issues) |
| Ideas and feature requests | [Discussions → Ideas](https://github.com/DoublOne-Studios/orion-linux/discussions/categories/ideas), where you can upvote the ones you'd like to see |
| Questions | [Discussions → Q&A](https://github.com/DoublOne-Studios/orion-linux/discussions/categories/q-a) |
| Orion for Windows | [DoublOne-Studios/orion-windows](https://github.com/DoublOne-Studios/orion-windows) |
| Kagi accounts, billing, Kagi Search, Orion+, Orion for macOS and iOS | Kagi support at [help.kagi.com](https://help.kagi.com/) |

## License and trademarks

The code is licensed under the [Apache License 2.0](LICENSE). Bundled
third-party components keep their own licenses; see [NOTICE](NOTICE). WebKit
and the other git submodules keep their upstream licenses.

Copyright notices from Kagi Inc. are preserved. Modifications are by DoublOne
Studios and contributors.

"Orion" and the Orion logo are trademarks of Kagi Inc.

## Credits

- **Kagi Inc.**, for creating Orion and making it open source.
- **[WebKit](https://webkit.org/)** and **[WebKitGTK](https://webkitgtk.org/)**,
  the engine Orion runs on.
- **[GTK](https://www.gtk.org/)** and **[libadwaita](https://gnome.pages.gitlab.gnome.org/libadwaita/)**,
  for the interface, and **[Phosphor Icons](https://phosphoricons.com/)**.
- The other open-source projects Orion builds on, including libuv, SQLite,
  libzip, libsecret, pugixml, reflect-cpp and Blueprint.
