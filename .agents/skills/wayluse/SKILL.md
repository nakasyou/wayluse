---
name: wayluse
description: Use Wayluse on Linux to inspect, capture, and interact with Wayland app windows through the CLI or the Sky-compatible API.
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

Click coordinates are logical pixels relative to the target window.

## Sky

Use Sky for scripted workflows. Pass code directly to Bun on stdin with a quoted heredoc.

```sh
bun - <<'TS'
import { sky } from "wayluse/sky"
console.log(await sky.list_windows())
TS
```

Pass the selected window object to `sky.get_window_state({ window })`, `sky.click({ window, x, y })`, or `sky.type_text({ window, text })`. Sky uses the same running daemon as the CLI.

## Operation reference

- Read the [CLI reference](references/cli.md) for daemon flags, launch, capture, focus, input, virtual pointers, and file picker commands.
- Read the [Sky reference](references/sky.md) for method arguments, return values, clipboard and audio operations, and backend requirements.
