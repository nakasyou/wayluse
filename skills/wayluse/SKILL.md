---
name: wayluse
description: Use Wayluse on Linux to inspect, capture, and interact with Wayland app windows, Chrome browser tabs, and unified accessibility trees (@ref) through the CLI or the Sky-compatible API.
---

# Wayluse

## Install and start

Choose an installation method for the CLI:

- Nix profile — run `nix profile install github:nakasyou/wayluse`.
- Nix dotfiles — add Wayluse as a flake input (`inputs.wayluse.url = "github:nakasyou/wayluse";`). Add `wayluse.packages.${pkgs.stdenv.hostPlatform.system}.default` to `home.packages` or `environment.systemPackages`, then apply the dotfiles using their usual rebuild command.
- npm — run `npm i -g wayluse`.

The npm distribution supports Linux x64 and arm64 with glibc and requires Node.js 22.18 or newer. The Nix package provides the CLI. For Sky, install the npm package and make sure Bun is available.

Start the daemon from a Wayland session where `WAYLAND_DISPLAY` points to the real compositor. Keep it running in a separate terminal.

```sh
wayluse daemon
```

In another terminal, verify the daemon and launch the target app through its proxy so Wayluse can capture and inject input into its windows.

```sh
wayluse display
wayluse launch -- <app-command>
wayluse list
```

## CLI

Use the CLI for individual operations. Choose a selector from `wayluse list`. Prefer a `<connection>:<surface>` ID when multiple windows match an app ID or title.

```sh
wayluse shot '<selector>' /tmp/wayluse-window.png
wayluse click '<selector>' 100 120
wayluse type '<selector>' 'hello'
```

Click coordinates are logical pixels relative to the target window. When clicking positions read from a screenshot, read [Coordinates](references/coordinates.md) first — image-reading tools downscale screenshots before the model sees them, and unconverted coordinates land in the wrong place.

## Unified AX and Browser

When AT-SPI2 or the `wayluse-browser` Chrome extension (`wayluse browser-host`) is connected, `wayluse daemon` exposes live desktop accessibility trees (`win:<id>`, `ax_tree_source: "at_spi"`) and browser tabs (`tab:<id>`) through a shared snapshot store and `@<snap>:<id>` element references. Native web containers in desktop trees (`document_web`, `document_frame`) are pruned to `[subsurface=tab:<id>]` markers by default, or expanded inline via `snap --deep`:

Install the Chrome extension from GitHub Releases: download the `wayluse-extension-<version>.crx` asset from the latest `extension@*` release at https://github.com/nakasyou/wayluse/releases and drop it onto `chrome://extensions`. Do not build or load the extension from a source checkout; the Releases build is the supported distribution.

```sh
wayluse surfaces
wayluse open https://example.com -i --capture-network
wayluse snap -t win:<id> --deep
wayluse snap -t tab:42 -i -c
wayluse fill @s001:1 'hello'
wayluse click @s001:2
wayluse network requests -t tab:42
wayluse console logs -t tab:42 --level error,warn
wayluse dialog accept -t tab:42
```

With the Chrome extension connected through `wayluse browser-host`, run
`wayluse surfaces` to find a tab or popup and save its visible page with
`wayluse screenshot -t tab:<id> ./popup.png`. This works with a browser-only
daemon. Use `wayluse shot` for a Wayland window and `wayluse screen` for the
composited desktop.

If the service cannot connect for `screen`, compare the upstream path in
`journalctl --user -u wayluse.service -b` with `WAYLAND_DISPLAY` in the graphical
shell, `systemctl --user show-environment`, and the sockets in `XDG_RUNTIME_DIR`.
To test a specific display while keeping the browser connection active, start
`wayluse daemon -n wayluse-diagnose -s "$XDG_RUNTIME_DIR/wayluse-diagnose.ctl" -u "$WAYLAND_DISPLAY" -X off`
and use `wayluse -s "$XDG_RUNTIME_DIR/wayluse-diagnose.ctl" screen /tmp/wayluse-diagnose.png`
from another terminal.

Once a snapshot has been taken, `@<snap>:<id>` automatically routes to its originating surface without `-t` (executing semantic AT-SPI or CDP actions first and falling back to background Wayland pointer/keyboard input). Stale snapshots or page navigations fail closed (`STALE_EPOCH` / `STALE_REF`).

## Sky

Use Sky for scripted workflows. Pass code directly to Bun on stdin with a quoted heredoc. `sky` and `createUnifiedClient()` spawn `wayluse connect` and communicate exclusively over stdin/stdout NDJSON JSON-RPC 2.0 (never touching IPC sockets directly).

```sh
bun - <<'TS'
import { sky, createUnifiedClient } from "wayluse/sky"

console.log(await sky.list_windows())

const unified = createUnifiedClient()
console.log(await unified.surfaces())
unified.close()
TS
```

Pass the selected window object to `sky.get_window_state({ window })`, `sky.click({ window, x, y })`, or `sky.type_text({ window, text })`, or use `unified.tab(id)` / `unified.window(sel)` / `unified.scopeFor('@s001:1')` for unified accessibility-tree automation.

## Operation reference

- Read the [CLI reference](references/cli.md) for daemon flags, `connect`, `browser-host`, unified AX/browser commands, launch, capture, focus, input, virtual pointers, and file picker commands.
- Read the [Sky reference](references/sky.md) for method arguments, `createUnifiedClient()` / `AxScope`, `wayluseBin` options, return values, clipboard and audio operations, and backend requirements.
- Read [Coordinates](references/coordinates.md) for screenshot-based clicking: scale-factor conversion, vision accuracy limits, and the crop-zoom verification loop.
