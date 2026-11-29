# wayluse

Computer Using Agent primitives for Wayland: observe and control windows without stealing the user's pointer or keyboard focus.

`wayluse` provides the `wayland-use` protocol proxy through a Rust CLI and daemon.

`wayland-use` is a transparent socket proxy that sits between Wayland clients and the compositor. It relays every message — including `SCM_RIGHTS` file descriptors — so a client sees a perfectly normal compositor. Because all protocol traffic passes through it, `wayluse` can:

- inject synthetic `wl_pointer` / `wl_keyboard` events into one chosen connection (the client believes the seat focused it; the compositor's real focus is untouched),
- read back the client's committed buffers (shm, or dmabuf via libgbm) for per-window screenshots,
- draw labeled fake cursors inside a client window as injected subsurfaces,
- capture the full screen over a dedicated upstream connection.

An agent can therefore watch and drive windows in the background while the user keeps working.

## Components

| Package                               | Role                                                                                            |
| ------------------------------------- | ----------------------------------------------------------------------------------------------- |
| [`wayluse`](packages/wayluse)         | Rust executable that exposes the combined `wayluse` CLI and calls the C implementation over FFI |
| [`wayland-use`](packages/wayland-use) | Wayland proxy, app launcher, input injection, capture, and daemon control socket                |

## Install

Choose one method to install the CLI.

- **Nix profile** — run `nix profile install github:nakasyou/wayluse` on Linux x86-64 or arm64.
- **Nix dotfiles** — add `inputs.wayluse.url = "github:nakasyou/wayluse";` to your flake. Add the input's `packages.${pkgs.stdenv.hostPlatform.system}.default` to `home.packages` or `environment.systemPackages`, then rebuild with your usual command.
- **npm** — run `npm i -g wayluse` or `bun i -g wayluse` on Linux x64 or arm64 with glibc. The npm CLI requires Node.js 22.18 or newer.
- **From source** — run `cargo install --path packages/wayluse --locked` from this repository. The build also needs a C compiler and archiver.

For the Sky-compatible JavaScript client, install the npm package and import from `wayluse/sky`.

## Add the agent skill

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

## Run

Start the daemon from your Wayland session.

```sh
wayluse daemon
```

Then start an app through the proxy from another terminal:

```sh
wayluse launch -- code
```

`wayluse launch -- <cmd>` queries the running daemon and starts `<cmd>` with `WAYLAND_DISPLAY` (and managed X11 `DISPLAY`) already configured. If no daemon is running, it starts a temporary quiet proxy for `<cmd>` and exits with it. When starting `wayluse daemon`, the upstream `WAYLAND_DISPLAY` must point at your real compositor.

Daemon options (`wayluse daemon ...`): `-n NAME` socket name (default `wayluse`), `-u NAME` upstream display, `-X auto|off|:N` managed X11 via on-demand `xwayland-satellite` (default `auto`), `-D auto|off` D-Bus FileChooser portal proxy (default `auto`), `-x N` raw X11 dump mode, `-q` no protocol dump, `-v` verbose, `-- command` spawn under the proxy (sets both `WAYLAND_DISPLAY` and `DISPLAY`).

To keep the daemon running as part of your graphical session, use a systemd user service. On non-Nix systems `wayluse service install` can create and enable it; NixOS and Home Manager users should declare the service in their configuration. See [Running the Wayluse daemon persistently](docs/daemon-persistence.md).

## Pair an HTTP MCP client

Use a private token directory to require a bearer token on the HTTP MCP endpoint.

```sh
mkdir -p "$HOME/.local/state/wayluse"
store="$HOME/.local/state/wayluse/mcp-tokens"
wayluse daemon --mcp 17890 --mcp-token-store "$store"
```

From another terminal, set `store` to the same directory and run
`wayluse mcp-token --store "$store" issue`. Copy its output into the client's `Authorization: Bearer <token>` header. Treat the
output as a password and use HTTPS when forwarding HTTP MCP beyond loopback.

Use `wayluse mcp-token --store "$store" list` to list token IDs. The ID is
the part of the token before the dot. Run
`wayluse mcp-token --store "$store" revoke <id>` to deny future requests
using that token without restarting the daemon. Tokens remain valid until
revoked. The token directory stores hashes.

`wayluse mcp` over stdio still uses local Unix socket permissions.

## Input injection

```sh
wayluse display                           # active Wayland and managed X11 displays
wayluse list                              # injectable windows
wayluse click code 100 120                # click at window coords
wayluse click code 100 120 right
wayluse doubleclick code 100 120          # double-click at window coords
wayluse down code 100 120                 # pointer button down (keeps surface entered)
wayluse move code 200 180                 # move pointer (drags while button is down)
wayluse up code 200 180                   # pointer button up (coords optional)
wayluse dnd code 100 120 300 240          # drag and drop from (100,120) to (300,240)
wayluse scroll code 100 120 0 -120
wayluse type code "hello world"
wayluse key code enter                    # evdev keycode or name
wayluse press code shift
wayluse release code shift
```

The target (`<sel>`) is a connection id (`<conn>`), an explicit window id (`<conn>:<surface>` — useful when one connection owns multiple windows, such as `xwayland-satellite`), or a substring of the window's app_id/title. Coordinates are logical coordinates relative to the target's toplevel surface; clicks inside a popup are translated to that surface.

`key` accepts an evdev keycode or a name such as `esc`, `enter`, `tab`, `space`, `backspace`, `delete`, `insert`, `home`, `end`, `pgup`, `pgdn`, the arrow keys, `shift`, `ctrl`, `alt`, `super`, and `f1`–`f12`.

## Virtual pointers

```sh
wayluse pointer create --label Alice      # prints the assigned ID
wayluse pointer create --id 2             # pick an ID
wayluse pointer create --id 3 --label Bob
wayluse pointer list
wayluse click code 100 120 --pointer 2
wayluse pointer hide 2
wayluse pointer delete 2
```

Labels are display-only and may contain spaces; pointer operations take the ID. When combining `--id` and `--label`, put `--id` first. IDs run 0–7 (8 pointers max). A click without `--pointer` uses ID 0, creating it if needed.

## Focus tracking

```sh
wayluse toplevels                         # all compositor windows + state
wayluse focus                             # the activated window
wayluse focus code                        # move real focus to a window
wayluse focus back                        # return focus to the previous window
```

`wayluse` keeps a second private connection to the compositor bound to `zwlr_foreign_toplevel_manager_v1`, so it continuously tracks which toplevel holds the activation and can move real keyboard focus — the compositor-independent equivalent of `niri msg focused-window` / `niri msg action focus-window`. An agent can therefore record the user's window, let something else take focus, and give it back with `focus back`. Works on wlroots compositors (sway, Hyprland, labwc, …) and niri ≥ 26.04; compositors without the protocol return `err no foreign-toplevel protocol`. `<sel>` is a toplevel `id` from `toplevels` or a substring of its app_id/title.

## File picker portal (D-Bus proxy)

In Wayland mode `wayluse daemon` also proxies the session D-Bus on `<socket>.dbus` when an upstream bus is reachable (`$DBUS_SESSION_BUS_ADDRESS`, or `$XDG_RUNTIME_DIR/bus`). Both `wayluse launch -- <cmd>` and `wayluse daemon -- <cmd>` then export `DBUS_SESSION_BUS_ADDRESS` pointing at the proxy, so `org.freedesktop.portal.FileChooser` calls (`OpenFile`, `SaveFile`, `SaveFiles`) from launched apps can be answered headlessly — no GUI opens and no focus is stolen:

```sh
wayluse picker next /tmp/report.pdf           # next picker resolves with this file
wayluse picker next a.png "dir b/c.png"       # multiple files (OpenFile)
wayluse picker next --cancel                  # next picker returns "cancelled"
wayluse picker list                           # show queued answers
wayluse picker clear                          # drop all queued answers
```

Relative paths resolve against the caller's working directory (the file need not exist yet, e.g. for `SaveFile`) and are percent-encoded to `file://` URIs. Each queued entry is consumed by the next picker call.

When the queue is empty, `wayluse` activates your configured portal backend on a private `dbus-daemon` whose environment sets `WAYLAND_DISPLAY=<wayluse>` and unsets `DISPLAY`/`XAUTHORITY`, so a real GUI file dialog still opens — through the proxy, as a Wayland window visible in `wayluse list`, capturable via `shot`, and driveable via `click`/`type`.

All other D-Bus traffic passes through untouched (including `SCM_RIGHTS` file descriptors). Disable the proxy with `wayluse daemon -D off`; it stays inactive when no upstream session bus exists. `wayluse display` reports the proxy address as `dbus=unix:path=...`.

## Screenshots

```sh
wayluse shot code /tmp/window.png         # one window's drawn content
wayluse screen /tmp/screen.png            # whole screen
```

`shot` reads back the buffer the client committed to the selected toplevel surface (PNG, or PPM when the path ends in `.ppm`) and replies `ok <w>x<h>`. **The image is rescaled to the surface's logical size**, so image pixels map 1:1 to the coordinates `click`/`move`/`scroll` take (buffer_scale and wp_viewport are tracked and applied). Supported buffers:

- **`wl_shm`** (ARGB8888/XRGB8888) — direct mmap of the client's pool fd.
- **`zwp_linux_dmabuf_v1`** (GPU-rendered clients) — LINEAR modifiers via plain mmap; tiled/compressed modifiers via `libgbm` (`gbm_bo_import` + `gbm_bo_map`), which makes the driver untile through a staging blit. libgbm is `dlopen`ed at runtime (soname, then `/run/opengl-driver/lib`, then `/nix/store/*mesa-libgbm-*`), so it stays an optional dependency: without it, dmabuf clients return `EINVAL`.

`screen` saves the composited screen as PNG. `wayluse` opens a dedicated connection to the compositor and uses `zwlr_screencopy_unstable_v1` (niri, sway, Hyprland, KWin 6, …) or `ext_image_copy_capture_v1` with `ext_output_image_capture_source_manager_v1`, so it does not depend on how apps draw or on surface state. On compositors with neither protocol it returns `err no screencopy protocol`. With multiple outputs, files are split as `<path>-<output>.png`. The cursor is included in the composited image.

## Custom socket name

With `wayluse daemon -n NAME`, launch apps via `wayluse launch -n NAME -- <cmd>` and control them via `wayluse -n NAME <cmd>` (or `wayluse -s "$XDG_RUNTIME_DIR/NAME.ctl" <cmd>`).
The CLI and the Sky client use the same [JSON-RPC control socket protocol](packages/wayluse/README.md#json-rpc-control-socket).

## X11

In normal Wayland mode, when `xwayland-satellite` is in `PATH`, `wayluse daemon` automatically listens on a free X11 display (e.g. `:60`, queryable via `wayluse display`) and spawns `xwayland-satellite` on demand when the first X11 client connects — routed through `wayluse`'s own Wayland socket. This works on every Wayland compositor (niri, GNOME/Mutter, KDE/KWin, Sway, Hyprland, Weston) and gives X11 apps full background input injection, per-window screenshots, and virtual pointer overlays:

```sh
wayluse daemon &
wayluse launch -- xterm &                # sets both WAYLAND_DISPLAY and DISPLAY
wayluse list                             # shows each X11 window as conn=<c> surface=<s>
wayluse type xterm "ls -la"
wayluse shot xterm /tmp/xterm.png
```

Use `wayluse daemon -X :N` to request a specific X11 display number or `-X off` to disable managed X11.

For raw X11 protocol dumping without `xwayland-satellite`, `wayluse daemon -x N` proxies an existing `$DISPLAY`:

```sh
wayluse daemon -x 66 &
DISPLAY=:66 xterm &
```

## Limitations

- Pointers track the app's Wayland surface, not global screen coordinates.
- Hovering a pointer shows no label; the overlay region is click-through.
- Depending on client/compositor init order, a pointer may sit in `pointer-pending` until an object ID is free. Clicks are still sent.
- If the app requests an ID that collides with a reserved overlay ID, `wayluse` swaps in a spare ID, re-attaches the subsurface, or recreates the overlay surface. Otherwise it releases the reservation and the pointer may be invisible until the app frees enough IDs.
- After releasing reserved IDs, if FD ordering cannot be determined (e.g. unknown extensions), re-showing the pointer is deferred to protect the app's traffic: `pointer-pending: unknown FD ordering`.
- If the compositor only offers `wl_shm` version 1 and the app does not use `wl_shm`, drawing waits until the app frees one ID, then retries automatically.
- Moving the overlay waits for the parent surface's commit, so pointer motion can briefly lag depending on the app's drawing state.

## Testing

Run these targets from `packages/wayland-use`.

- `make test` — protocol handling and pointer-operation unit tests.
- `make test-weston` — boots an isolated Weston on Xvfb and verifies clicks on a real client plus ID-collision handling. Requires Weston, Xvfb, and Wayland development libraries and protocol definitions.
- `make test-niri` — boots nested niri inside the running Wayland session and verifies collisions when a client allocates across the reserved ID range (including overlay `wl_surface` teardown and recreation via donor IDs) and pointer rendering after collision. Requires niri and a Wayland session.

## License

MIT — see [LICENSE](LICENSE).
