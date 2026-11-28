# Wayluse CLI operations

Prefix the commands below with `wayluse`. The global options go before the command. Run `wayluse --help`, `wayluse daemon -h`, or `wayluse launch -h` for built-in help.

## Daemon and app launch

| Command | Operation |
| --- | --- |
| `daemon [options] [-- command args...]` | Run the proxy in the foreground. An optional command starts under the proxy with its display environment. |
| `launch [-n NAME or -s SOCKET] [--] command [args...]` | Start an app under the running proxy. If no daemon is running and no explicit socket path was supplied, Wayluse starts a temporary quiet proxy for the app. |
| `display` | Report the proxy's Wayland socket, managed X11 display, and D-Bus address when available. |
| `list` | List windows connected through the proxy that can receive injected input. |

Daemon options

| Option | Effect |
| --- | --- |
| `-n NAME` | Create a named proxy socket. The default is `wayluse`. |
| `-u DISPLAY` | Set the upstream display. In Wayland mode the default is `WAYLAND_DISPLAY` or `wayland-0`. |
| `-X auto\|off\|:N` | Configure managed X11 through on-demand `xwayland-satellite`. The default is `auto`. An explicit display number ranges from 0 to 99. |
| `-x N` | Run in raw X11 protocol-dump mode on display `:N`, forwarding to `DISPLAY` or the upstream set with `-u`. |
| `-D auto\|off` | Configure the D-Bus FileChooser proxy. The default is `auto`. |
| `-q` | Suppress protocol dumps. |
| `-v` | Enable verbose logging to stderr. |

Use `wayluse -n NAME <command>` to control a named daemon, or `wayluse -s SOCKET <command>` to specify its control socket path. The default is `$XDG_RUNTIME_DIR/wayluse.ctl` unless overridden by `WAYLUSE_SOCK`.

## Window input

`SEL` is a connection ID, a `connection:surface` ID, or an app ID/title substring. Use the full ID from `list` to disambiguate. Coordinates are logical pixels relative to the window's top-left corner. `BTN` defaults to left. Use a consistent pointer ID for held-button sequences.

| Command | Operation |
| --- | --- |
| `click SEL X Y [BTN] [--pointer ID]` | Click once at the specified coordinates. |
| `doubleclick SEL X Y [BTN] [--pointer ID]` | Click twice at the specified coordinates. |
| `down SEL X Y [BTN] [--pointer ID]` | Press and hold a pointer button. |
| `move SEL X Y [--pointer ID]` | Move the virtual pointer. Moves between `down` and `up` drag with the held button. |
| `up SEL [X Y] [BTN] [--pointer ID]` | Release the pointer button, optionally at new coordinates. |
| `dnd SEL FROM_X FROM_Y TO_X TO_Y [BTN] [--pointer ID]` | Press, drag to the destination, and release. |
| `scroll SEL X Y DX DY` | Scroll at the given point. Negative deltas move left or up. |
| `type SEL TEXT` | Type text into the window. Quote text with spaces. |
| `key SEL KEY` | Press and release a key. Use an evdev code or a name such as `enter`, `ctrl`, or `f1`. |
| `press SEL KEY` | Hold down a key. |
| `release SEL KEY` | Release a held key. |

## Capture and focus

| Command | Operation |
| --- | --- |
| `shot SEL PATH` | Save a window's drawn contents as PNG, or PPM when the path ends in `.ppm`. The image matches the window's logical coordinates. |
| `screen PATH` | Save the composited desktop as PNG. Multiple outputs produce `<path>-<output>.png` files. Requires a supported compositor screen-capture protocol. |
| `toplevels` | List compositor windows and their states, including windows outside the proxy. |
| `focus` | Report the activated compositor window. |
| `focus SEL` | Activate the window by its compositor toplevel ID or app ID/title substring. |
| `focus back` | Restore real focus to the previously activated window. |

`toplevels` and `focus` require the compositor to expose `zwlr_foreign_toplevel_manager_v1`.

## Virtual pointers and file pickers

| Command | Operation |
| --- | --- |
| `pointer create [--id ID] [--label TEXT]` | Register a virtual pointer and print its ID. Use IDs 0–7. If both flags are present, put `--id` first. |
| `pointer list` | List registered pointers and labels. |
| `pointer hide ID` | Hide an overlay while keeping its slot registered. |
| `pointer delete ID` | Hide the overlay and free its slot. |
| `picker next PATH [PATH ...]` | Queue paths as the answer to the next portal FileChooser call. Relative paths resolve from the caller's working directory. |
| `picker next --cancel` | Queue cancellation as the next response. |
| `picker list` | Inspect the pending responses in consumption order. |
| `picker clear` | Discard all pending responses. |

A click without a pointer ID uses slot 0. Each queued picker answer is consumed once by an app using the proxy's D-Bus FileChooser.
