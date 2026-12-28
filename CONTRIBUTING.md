# Contributing to Wayluse

Thanks for your interest in contributing. Bug reports, fixes, documentation,
and features are all welcome. Issues and pull requests may be written in
English or Japanese.

For a small, self-contained fix, feel free to open a pull request directly.
For larger changes — new features, protocol or public API changes, or
anything that reshapes the architecture — please open an issue first so we
can agree on the approach before you invest time in an implementation.

## Prerequisites

Wayluse targets Linux desktops, so development is expected to happen on
Linux. Manual testing of the daemon and proxy needs a running Wayland
session.

- Node.js 22.18 or newer (CI uses Node.js 24)
- pnpm 12.23.0, as pinned in `package.json` and CI
- A Rust toolchain that supports edition 2024 (Rust 1.85 or newer)
- A C compiler and archiver (`cc` and `ar` by default; override with the
  `CC` and `AR` environment variables). The daemon's build script compiles
  the native Wayland and AT-SPI code in `packages/wayland-use` and
  `packages/at-spi`.
- Python 3 and `make`, for the native integration tests

## Setup

```sh
git clone https://github.com/nakasyou/wayluse.git
cd wayluse
pnpm install --frozen-lockfile
```

Run the CLI from the checkout with:

```sh
pnpm run wayluse -- --help
```

This builds and runs `packages/wayluse` through Cargo, so the first run
takes a while.

## Repository layout

| Path                                | Contents                                                   |
| ----------------------------------- | ---------------------------------------------------------- |
| `packages/wayluse`                  | The `wayluse` CLI (Rust) and its npm package               |
| `packages/wayluse-daemon`           | Session daemon: proxy, IPC, MCP server, service management |
| `packages/wayluse-mcp`              | Shared MCP protocol logic                                  |
| `packages/wayland-use`              | Native Wayland proxy and capture code (C)                  |
| `packages/at-spi`                   | Native AT-SPI client code (C)                              |
| `packages/browser-extension`        | Chromium browser extension (TypeScript)                    |
| `packages/browser-extension-client` | Rust client and native messaging host for the extension    |
| `packages/sky-compatible`           | Sky-compatible JavaScript client (TypeScript)              |
| `packages/wayluse-linux-x64`        | Prebuilt native binary package for Linux x64               |
| `packages/wayluse-linux-arm64`      | Prebuilt native binary package for Linux arm64             |
| `skills/wayluse`                    | Agent skill documentation                                  |
| `docs`                              | Design and protocol documents                              |

## Running the checks

CI (`.github/workflows/ci.yml`) runs two jobs on every push and pull
request, and both must pass before merging. Run the same checks locally:

```sh
# Workspace checks: formatting, lint, and type checking (vp check),
# then every package's tests and build
pnpm run ready

# Rust tests for every crate, as in CI
for manifest in packages/*/Cargo.toml; do
  cargo test --locked --manifest-path "$manifest"
done
```

When you change the native C code, also run its test suites. These are not
part of CI yet, so please mention the result in your pull request:

```sh
make -C packages/wayland-use test
make -C packages/at-spi test
```

`packages/wayland-use` additionally has live-compositor integration tests.
They need extra tools (Weston, Xvfb, `wayland-scanner`, and
`wayland-protocols` for the first; a running Wayland session and niri for
the second), so run them when your change touches proxying, focus, pointer
overlays, or capture:

```sh
make -C packages/wayland-use test-weston
make -C packages/wayland-use test-niri
```

If you cannot run a check — for example, you have no Wayland session or the
relevant compositor installed — say so in the pull request instead of
leaving it unstated. That is fine; it just tells the reviewer what still
needs verifying.

## Making changes

- Keep each pull request focused on one change. Unrelated cleanups belong
  in their own pull request.
- Add or update tests for behavior changes where the surrounding code has
  tests. For compositor-specific behavior, note which compositor and
  version you tested on.
- Match the style of the code around your change. TypeScript formatting is
  enforced by `vp check` as part of `pnpm run ready`; the native C code is
  built with `-Wall -Wextra -Wpedantic`, so keep it warning-free.
- If you change dependencies, commit the updated lockfiles
  (`pnpm-lock.yaml` and the relevant `Cargo.lock`).
- Do not bump version numbers by hand. Releases are cut by the maintainer
  through the release workflow, which updates the package versions and
  tags.

## Commit messages

Write a short, imperative summary line. A Conventional Commits-style prefix
is welcome but not required:

```text
fix(dmabuf): try every render node when importing a buffer
docs(readme): clarify Limitations and note focus on launch
perf(png): compress captures with DEFLATE instead of stored blocks
```

Explain the reasoning in the commit body when the change is not obvious
from the diff.

## Pull requests

- Target the `main` branch.
- Describe what changed and why. Link the related issue, and use
  `Closes #<number>` when the pull request resolves it.
- List the checks you ran and their results, including any you could not
  run. For capture or overlay changes, a screenshot or short recording
  helps a lot.
- Make sure CI is green. If a failure looks unrelated to your change, say
  so in a comment rather than ignoring it.

## Reporting bugs

A useful bug report includes:

- Your distribution, compositor (and its version), and whether the affected
  app is native Wayland or XWayland/X11
- The Wayluse version (or commit, if built from source) and how you
  installed it
- Steps to reproduce, what you expected, and what happened instead
- Relevant logs, for example `wayluse service logs --no-follow`

Please remove tokens, pairing secrets, and other credentials from logs and
screenshots before posting them.

## License

Wayluse is licensed under the [MIT License](LICENSE). By contributing, you
agree that your contributions are licensed under the same terms.
