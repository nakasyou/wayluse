<div align="center">

# <picture>

  <source media="(prefers-color-scheme: dark)" srcset="./.github/logo.svg">
  <source media="(prefers-color-scheme: light)" srcset="./.github/logo-light.svg">
  <img src="./.github/logo-light.svg" align="center" alt="Wayluse" width="500" height="auto">
</picture>

"Standard-Level" Computer Use for Wayland.

</div>

## Features

- 🖱️ **Standalone Focus** Let AI Agents control apps without interrupting user's focus.
- 🌐 **Browser Extension** Let AI access your session of Chromium-based browser, with console and network logs.
- 💻 **Compositor-Free** Any wayland compositor is supported and no one is depended.
- ⚙️ **X11 Support** X11 apps are supported through `xwayland-satellite` or raw X11 proxy.
- 🤖 **Harness-Free** No harness is depended.
- 🔌 **MCP** Cloud Agents can control your desktop.

## Setup

Tell your agent:

> Install and setup cli and skill from https://github.com/nakasyou/wayluse

### Install

Choose one method to install the CLI.

- **Nix profile** — run `nix profile install github:nakasyou/wayluse` on Linux x86-64 or arm64.
- **Nix dotfiles** — add `inputs.wayluse.url = "github:nakasyou/wayluse";` to your flake. Add the input's `packages.${pkgs.stdenv.hostPlatform.system}.default` to `home.packages` or `environment.systemPackages`, then rebuild with your usual command.
- **npm** — run `npm i -g wayluse` or `bun i -g wayluse` on Linux x64 or arm64 with glibc. The npm CLI requires Node.js 22.18 or newer.
- **From source** — run `cargo install --path packages/wayluse --locked` from this repository. The build also needs a C compiler and archiver.

For the Sky-compatible JavaScript client, install the npm package and import from `wayluse/sky`.

### Agent Skills

The [Wayluse skill](skills/wayluse/SKILL.md) includes setup instructions and
references for both the CLI and Sky.

Install the skill for Codex across your projects.

```sh
npx skills add nakasyou/wayluse --skill wayluse --agent codex --global
```

For Claude Code, use `--agent claude-code`. Omit `--global` to install
the skill in the current project.

To update a global installation, run the following command. For a project
installation, run it from the project directory with `--project` in place
of `--global`.

```sh
npx skills update wayluse --global
```

### Run as a user service

#### Non-Nix Linux

On non-Nix Linux with systemd, run these commands from a terminal in your
Wayland session. Stop any manually started `wayluse daemon` first.

```sh
wayluse service install
wayluse service start
wayluse service status
wayluse display
```

`install` writes and enables `wayluse.service` for `graphical-session.target`.
`start` runs it in your current session. Check `wayluse display` for the
daemon's proxy display. If startup fails, run `wayluse service logs --no-follow`
to inspect the logs.

#### Home Manager and NixOS

Use the Wayluse flake input from [Install](#install). In your Home Manager
module, add the following configuration. This example assumes your flake
passes `inputs` to the module through `extraSpecialArgs`.

```nix
{ pkgs, inputs, ... }:
let
  wayluse = inputs.wayluse.packages.${pkgs.stdenv.hostPlatform.system}.default;
in
{
  home.packages = [ wayluse ];
  systemd.user.services.wayluse = {
    Unit = {
      Description = "Wayluse session daemon";
      After = [ "graphical-session-pre.target" ];
      PartOf = [ "graphical-session.target" ];
    };
    Service = {
      ExecStart = "${wayluse}/bin/wayluse daemon -q";
      Restart = "on-failure";
    };
    Install.WantedBy = [ "graphical-session.target" ];
  };
}
```

For a NixOS-only setup, add the following to a NixOS module. Pass `inputs`
through `specialArgs` in your flake. This makes the user unit available to
all users on the system.

```nix
{ pkgs, inputs, ... }:
let
  wayluse = inputs.wayluse.packages.${pkgs.stdenv.hostPlatform.system}.default;
in
{
  environment.systemPackages = [ wayluse ];
  systemd.user.services.wayluse = {
    description = "Wayluse session daemon";
    after = [ "graphical-session-pre.target" ];
    partOf = [ "graphical-session.target" ];
    wantedBy = [ "graphical-session.target" ];
    serviceConfig = {
      ExecStart = "${wayluse}/bin/wayluse daemon -q";
      Restart = "on-failure";
    };
  };
}
```

Apply the configuration with your usual `home-manager switch` or
`nixos-rebuild switch` command. From your Wayland session, run
`wayluse service start` if needed, then check it with `wayluse display`.

For either installation method, if your compositor does not start
`graphical-session.target` or pass `WAYLAND_DISPLAY` to systemd, follow the
[graphical session setup](docs/daemon-persistence.md#graphical-session-startup).

## Comparison

| Project                                                                                                    | AT-SPI | X11 Apps | Wayland | Standalone Focus | Compositors                                                                       | CDP | Direct File Picker |
| ---------------------------------------------------------------------------------------------------------- | ------ | -------- | ------- | ---------------- | --------------------------------------------------------------------------------- | --- | ------------------ |
| Wayluse                                                                                                    | ✅     | ✅       | ✅      | ✅               | Any                                                                               | ✅  | ✅                 |
| xdotool                                                                                                    | ✅     | ✅       | ❌      | ❌               | X11 only                                                                          | ❌  | ❌                 |
| x11vnc                                                                                                     | ✅     | ✅       | ❌      | ❌               | X11 only                                                                          | ❌  | ❌                 |
| [agent-browser](https://github.com/vercel-labs/agent-browser)                                              | ❌     | —        | —       | —                | —                                                                                 | ✅  | ✅                 |
| [agent-desktop](https://github.com/vercel-labs/agent-desktop)                                              | ✅     | ✅       | ✅      | △ [1]            | X11 and GNOME Wayland (documented)                                                | ❌  | ❌                 |
| [Cua Driver](https://github.com/trycua/cua/blob/main/docs/content/docs/cua-driver/quickstart.mdx)          | ✅     | ✅       | ✅      | △ [2]            | X11, XWayland, limited native Wayland                                             | ✅  | ❌                 |
| [computer-use-linux](https://github.com/agent-sh/computer-use-linux)                                       | ✅     | ✅       | ✅      | △ [3]            | GNOME, KDE Plasma, Hyprland, Niri, COSMIC, Sway, labwc, other wlroots compositors | ✅  | ❌                 |
| [ChatGPT Community](https://github.com/bruglet/chatgpt-desktop-linux/blob/main/docs/linux-computer-use.md) | ✅     | ✅       | ✅      | △ [4]            | GNOME, KDE Plasma, Hyprland, Niri, COSMIC, Sway, labwc, other wlroots compositors | ✅  | ❌                 |

- [1] **agent-desktop** can run actions exposed by the target app through AT-SPI without moving desktop focus.
- [2] **Cua Driver** can deliver some actions in the background depending on the app, operation, and compositor. For example, an AT-SPI click can work where a keyboard shortcut needs focus.
- [3] **computer-use-linux** can send background input when it has a route to the target, such as a compatible compositor, an editable AT-SPI element, or a browser tab with DevTools configured.
- [4] **ChatGPT Community** supports background keyboard input on Hyprland when its optional Linux Computer Use backend and Hyprland background mode are enabled.

## Limitations

- **Opening a new app still takes focus.** Wayluse can inspect and control apps that are already running without moving your focus, but launching a new app (or opening a new window) activates that window and takes focus away from the app you were using.
- **Pointers are per-window, not global.** A virtual pointer tracks the target app's Wayland surface, so its coordinates are relative to that window, not to the whole screen.
- **Pointer overlays are minimal.** Hovering a virtual pointer shows no label, and the overlay region is click-through. Moving the overlay also waits for the parent surface's commit, so pointer motion can briefly lag depending on the app's drawing state.
- **The pointer overlay can be temporarily invisible.** The overlay needs spare Wayland object IDs, and an app may not always have one free:
  - A pointer may stay in `pointer-pending` until the app frees an object ID. Input such as clicks is still sent while the pointer is hidden.
  - If the app requests an ID that Wayluse reserved for the overlay, Wayluse swaps in a spare ID, re-attaches the subsurface, or recreates the overlay surface. If none of these is possible, it releases the reservation, and the pointer stays invisible until the app frees enough IDs.
  - After releasing reserved IDs, if Wayluse cannot determine FD ordering (for example, when the app uses unknown extensions), it defers re-showing the pointer to avoid corrupting the app's protocol traffic. The pointer reports `pointer-pending: unknown FD ordering`.
  - If the compositor only offers `wl_shm` version 1 and the app does not use `wl_shm`, drawing waits until the app frees one ID, then retries automatically.
