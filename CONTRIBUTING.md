# Contributing to DoublOne Orion for Linux

Thanks for helping. Bug fixes, small improvements, docs and tests are all
welcome. This page explains how to report problems, propose changes and get a
pull request merged.

## Before you start

| You want to… | Do this |
|---|---|
| Report a bug | [Open an issue](https://github.com/DoublOne-Studios/orion-linux/issues). Say what you did, what you expected and what happened, plus your distro, GTK and WebKitGTK versions. |
| Suggest a feature | [Share it in Discussions → Ideas](https://github.com/DoublOne-Studios/orion-linux/discussions/categories/ideas) first, so we can agree on it before anyone writes code. |
| Ask a question | [Discussions → Q&A](https://github.com/DoublOne-Studios/orion-linux/discussions/categories/q-a) |
| Fix a bug or a typo | Open a pull request directly. |
| Make a larger change | Open an issue or a discussion first. It saves you work if the change needs a different approach. |

Issues labelled
[`good first issue`](https://github.com/DoublOne-Studios/orion-linux/issues?q=is%3Aissue+is%3Aopen+label%3A%22good+first+issue%22)
are a good place to start.

## Building and testing

See the [Building from source](README.md#building-from-source) section of the README and
[Development.md](Development.md). The quick start uses your distro's WebKitGTK
and builds in minutes.

Run the tests before you open a pull request, in the build folder of the preset
you built (`build/<preset>`). For the quick start:

```
ctest --test-dir build/linux-system-webkit-release --output-on-failure
```

CI builds the app and runs the tests on every pull request, and builds the
Flatpak bundles for pull requests to `main`. For pull requests from a fork, a
maintainer approves the first CI run.

## Code style

- Follow the style of the code around your change.
- Indentation and line endings are set in [.editorconfig](.editorconfig):
  4 spaces for C, C++ and CMake, 2 spaces for Blueprint, XML, CSS and JSON.
- Reuse existing helpers, widgets and design tokens before adding new ones. The
  0.6 interface is described in
  [docs/ui_design_system.md](docs/ui_design_system.md).
- Free what you allocate, with the matching call: C++ `new` with `delete`,
  `g_new`/`g_malloc` with `g_free`, and every GObject `ref` with an `unref`.
  The `defer` and `GObjectPtr` helpers do this for you.
- Keep comments short and about the why, not the what.

## Commit messages

We use [Conventional Commits](https://www.conventionalcommits.org/):

```
<type>(<optional scope>): <short summary>

<optional body: what changed and why>

<optional footer, e.g. Fixes #12>
```

| Type | Use it for |
|---|---|
| `feat` | A new feature or a visible improvement |
| `fix` | A bug fix |
| `perf` | A speed or memory improvement |
| `refactor` | A code change that neither fixes a bug nor adds a feature |
| `docs` | Documentation only |
| `test` | Adding or fixing tests |
| `build` | CMake, dependencies, Flatpak manifest |
| `ci` | GitHub Actions workflows |
| `chore` | Anything else that doesn't touch the app (tooling, cleanup) |

The scope is optional and names the area you changed, for example
`downloads`, `webview`, `sidebar`, `extensions` or `flatpak`.

Write the summary in the imperative, in lower case, with no full stop, and
keep it under about 70 characters. Say what the change does for the user
where you can.

Good:

```
fix(downloads): create the download folder when it is missing
feat(sidebar): show favicons for pinned tabs
docs: explain how to build the Flatpak bundle
```

Avoid:

```
Fixed stuff
Update orion_webkit_webview.cpp
WIP
```

For a breaking change (for example a profile or settings format that older
versions can't read), add `!` after the type, `feat!: …`, and explain it in a
`BREAKING CHANGE:` footer.

## Pull requests

1. Fork the repository and create a branch from `main`, for example
   `fix/download-missing-folder`.
2. Keep each pull request to one change. Two unrelated fixes make two pull
   requests.
3. **Title the pull request as a Conventional Commit.** We squash-merge, so the
   title becomes the commit message on `main` and the line in the release
   notes.
4. Fill in the pull request template: what changed, why, and how you tested
   it. Screenshots help for anything visible.
5. Link the issue it fixes with `Fixes #123`.
6. Keep your branch up to date with `main` and answer review comments. Push
   new commits rather than force-pushing during review, so reviewers can see
   what changed.

A maintainer reviews every pull request. Automated reviews (CodeRabbit) are a
help, not a requirement: you don't have to act on every suggestion, but say
why if you skip one.

## Changelog

You don't need to edit [CHANGELOG.md](CHANGELOG.md) in your pull request.
Maintainers update it when they prepare a release, using the pull request
titles, and credit each contributor.

## Versions and releases

Releases follow [Semantic Versioning](https://semver.org/). See
[Releasing](Development.md#releasing) in Development.md for the steps.

## License

By contributing, you agree that your contributions are licensed under the
[Apache License 2.0](LICENSE), the same license as the project. Keep the
existing copyright notices in files you change.
