# Changelog

All notable changes to DoublOne Orion for Linux are listed here.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and the project uses [Semantic Versioning](https://semver.org/). Downloads for
each version are on the
[Releases page](https://github.com/DoublOne-Studios/orion-linux/releases).

## [0.6.0-beta.1] - 2026-12-15

The first beta of Orion for Linux from DoublOne Studios, based on Orion by Kagi.

### Added
- New 0.6 interface: sidebar layout, Phosphor icons, and favourite sites in the
  sidebar.
- Command bar (Ctrl+T) to search tabs, history, bookmarks and actions.
- Flatpak bundles for `x86_64` and `aarch64`, using the WebKitGTK of the GNOME
  runtime.

### Changed
- The app ID is now `com.doublone.Orion`, so the profile is separate from
  Kagi's Orion. Existing profiles aren't imported.

### Fixed
- The install script stops when the install fails.
- Refreshed favicons stay current.

[0.6.0-beta.1]: https://github.com/DoublOne-Studios/orion-linux/releases/tag/v0.6.0-beta.1
