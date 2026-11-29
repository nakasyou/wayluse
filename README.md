<div align="center">

  # <img src="./.github/logo.svg" align="center" alt="Wayluse" width="500" height="auto" >

</div>

"Standard-Level" Computer Use for Wayland.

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




## Limitations

- Pointers track the app's Wayland surface, not global screen coordinates.
- Hovering a pointer shows no label; the overlay region is click-through.
- Depending on client/compositor init order, a pointer may sit in `pointer-pending` until an object ID is free. Clicks are still sent.
- If the app requests an ID that collides with a reserved overlay ID, `wayluse` swaps in a spare ID, re-attaches the subsurface, or recreates the overlay surface. Otherwise it releases the reservation and the pointer may be invisible until the app frees enough IDs.
- After releasing reserved IDs, if FD ordering cannot be determined (e.g. unknown extensions), re-showing the pointer is deferred to protect the app's traffic: `pointer-pending: unknown FD ordering`.
- If the compositor only offers `wl_shm` version 1 and the app does not use `wl_shm`, drawing waits until the app frees one ID, then retries automatically.
- Moving the overlay waits for the parent surface's commit, so pointer motion can briefly lag depending on the app's drawing state.
