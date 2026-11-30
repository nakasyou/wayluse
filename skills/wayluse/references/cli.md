# Wayluse CLI operations

Prefix the commands below with `wayluse`. The global options go before the command. Run `wayluse --help`, `wayluse daemon -h`, or `wayluse launch -h` for built-in help.

## Daemon, connect, browser-host, and app launch

| Command                                                          | Operation                                                                                                                                                   |
| ---------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `daemon [options] [-- command args...]`                          | Run the unified Rust daemon (Wayland proxy FFI + browser bridge + AX `SnapshotStore`) in the foreground. An optional command starts under the proxy.        |
| `connect [--socket PATH] [-n NAME] [--framing ndjson\|framed]`   | Bridge `stdin`/`stdout` (default NDJSON JSON-RPC 2.0) to the running `wayluse-daemon` socket. Used by `sky` and external stdio clients.                     |
| `browser-host [--socket PATH]`                                   | Run the Chrome Native Messaging host (`com.wayluse.browser`), relaying 4-byte framed JSON-RPC between Chrome and `host.sock`.                               |
| `service install\|uninstall\|start\|stop\|restart\|status\|logs` | Manage the default daemon as a systemd user service. `install` is intended for non-Nix systems; use declarative user services on NixOS/Home Manager.        |
| `launch [-n NAME or -s SOCKET] [--] command [args...]`           | Start an app under the running proxy. If no daemon is running and no explicit socket path was supplied, Wayluse starts a temporary quiet proxy for the app. |
| `display`                                                        | Report the proxy's Wayland socket, managed X11 display, and D-Bus address when available.                                                                   |
| `list`                                                           | List windows connected through the proxy that can receive injected input.                                                                                   |

Daemon options

| Option                  | Effect                                                                                                                               |
| ----------------------- | ------------------------------------------------------------------------------------------------------------------------------------ |
| `-n NAME`, `--name`     | Create a named daemon socket (`$XDG_RUNTIME_DIR/<NAME>.ctl`). The default is `wayluse`.                                              |
| `-s PATH`, `--socket`   | Listen on an explicit daemon control socket path.                                                                                    |
| `--browser-socket PATH` | Connect to an explicit browser extension host socket (default `$XDG_RUNTIME_DIR/wayluse-browser/host.sock`).                         |
| `--atspi-bus ADDR`      | Connect to an explicit AT-SPI2 D-Bus address instead of auto-discovering `AT_SPI_BUS_ADDRESS` or `org.a11y.Bus.GetAddress()`.        |
| `--no-atspi`            | Disable AT-SPI2 D-Bus introspection and use the window-only `wayluse_fallback` tree.                                                 |
| `--no-wayland`          | Start `wayluse-daemon` in browser/AX-only mode without spawning the internal `wayland-use` proxy thread.                             |
| `-u DISPLAY`            | Set the upstream display. In Wayland mode the default is `WAYLAND_DISPLAY` or `wayland-0`.                                           |
| `-X auto\|off\|:N`      | Configure managed X11 through on-demand `xwayland-satellite`. The default is `auto`. An explicit display number ranges from 0 to 99. |
| `-x N`                  | Run in raw X11 protocol-dump mode on display `:N`, forwarding to `DISPLAY` or the upstream set with `-u`.                            |
| `-D auto\|off`          | Configure the D-Bus FileChooser proxy. The default is `auto`.                                                                        |
| `-q`                    | Suppress protocol dumps.                                                                                                             |
| `-v`                    | Enable verbose logging to stderr.                                                                                                    |

Use `wayluse -n NAME <command>` to control a named daemon, or `wayluse -s SOCKET <command>` to specify its control socket path. The default is `$XDG_RUNTIME_DIR/wayluse.ctl` unless overridden by `WAYLUSE_SOCK` (or `WAYCTL_SOCK`).

## Unified accessibility and browser commands

All `@<snap>:<id>` refs resolve through the daemon's shared `SnapshotStore`, inferring the target surface automatically. Commands `click`, `type`, `paste`, `key`, `select`, `scroll`, `drag`, and `action` route to the unified AX handler whenever `-t`/`--target` is passed or the first positional argument starts with `@` or `role:`. You can also prefix any subcommand with `wayluse ax <subcommand>`.

| Command                                                                                                                                   | Operation                                                                                                                                                                            |
| ----------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `surfaces [--json]`                                                                                                                       | List Wayland windows (`win:<id>`) and browser extension tabs (`tab:<id>`) in one view.                                                                                               |
| `screenshot -t tab:<id> PATH`                                                                                                             | Save the visible page of a Chrome tab or popup as PNG. Requires the connected Chrome extension and native host.                                                                      |
| `open <url> [--claim <tabId>] [-i] [--capture-network] [--json]`                                                                          | Create (or claim) a browser tab, optionally start network capture, navigate to `<url>`, wait for AX quiet, and print its initial snapshot.                                           |
| `snap [-t SURFACE] [-i] [-c\|--no-compact] [--skeleton [N]] [--deep] [--root @REF] [-q Q] [--diff] [--json]`                              | Capture an accessibility snapshot. `-i` keeps interactive/context nodes, `-c` compacts wrappers, `--deep` grafts CDP trees inline at `[subsurface=tab:<id>]`, `--diff` shows deltas. |
| `fill <@ref> <text> [-t SURFACE]`                                                                                                         | Focus the DOM node or editable AT-SPI widget, set its value, and dispatch `input`/`change` events.                                                                                   |
| `click <@ref\|x,y\|role:...> [-t SURFACE] [--right] [--double] [--synthetic]`                                                             | Click a target (semantic AT-SPI / CDP first, Wayland pointer fallback, or force coordinate injection with `--synthetic`).                                                            |
| `type <@ref\|-> <text> [-t SURFACE]`                                                                                                      | Insert text into `<@ref>` (or current focus with `-`).                                                                                                                               |
| `paste <@ref\|-> <text> [-t SURFACE]`                                                                                                     | Paste text into `<@ref>` (or `-`).                                                                                                                                                   |
| `key <@ref\|-> <chord> [-t SURFACE]`                                                                                                      | Press a key or chord such as `Enter` or `Control+Enter`.                                                                                                                             |
| `select <@ref> <value...> [-t SURFACE]`                                                                                                   | Select `<select>` options by value or label.                                                                                                                                         |
| `scroll <@ref\|-> <up\|down\|left\|right> [--pages N \| --px N] [-t SURFACE]`                                                             | Scroll at an element or surface center.                                                                                                                                              |
| `drag <from> <to> [-t SURFACE]`                                                                                                           | Drag from `<from>` to `<to>` (`@ref` or `x,y`).                                                                                                                                      |
| `action <@ref> <actionName> [-t SURFACE]`                                                                                                 | Invoke a semantic action such as `click` or `toggle`.                                                                                                                                |
| `dialog <accept\|dismiss> [--prompt <text>] -t <tab:...>`                                                                                 | Accept or dismiss an active JavaScript `alert`/`confirm`/`prompt`.                                                                                                                   |
| `network [start\|stop\|requests\|search\|list\|get] [id] [-t SURFACE] [-q Q] [--method M] [--status N] [--limit N] [--offset N] [--json]` | Capture, search, or inspect HTTP requests/responses (`start`/`stop` control capture; `requests` filters summaries; `get <id>` reads one HAR entry).                                  |
| `console [logs\|clear] [-t SURFACE] [-q FILTER] [--level L1,L2] [--limit N] [--clear] [--json]`                                           | Inspect or clear browser console, `Log.entryAdded`, and uncaught exception logs on `tab:...` or a matched browser window (`win:...`).                                                |

## Window input

`SEL` is a connection ID, a `connection:surface` ID, or an app ID/title substring. Use the full ID from `list` to disambiguate. Coordinates are logical pixels relative to the window's top-left corner. `BTN` defaults to left. Use a consistent pointer ID for held-button sequences.

| Command                                                | Operation                                                                              |
| ------------------------------------------------------ | -------------------------------------------------------------------------------------- |
| `click SEL X Y [BTN] [--pointer ID]`                   | Click once at the specified coordinates.                                               |
| `doubleclick SEL X Y [BTN] [--pointer ID]`             | Click twice at the specified coordinates.                                              |
| `down SEL X Y [BTN] [--pointer ID]`                    | Press and hold a pointer button.                                                       |
| `move SEL X Y [--pointer ID]`                          | Move the virtual pointer. Moves between `down` and `up` drag with the held button.     |
| `up SEL [X Y] [BTN] [--pointer ID]`                    | Release the pointer button, optionally at new coordinates.                             |
| `dnd SEL FROM_X FROM_Y TO_X TO_Y [BTN] [--pointer ID]` | Press, drag to the destination, and release.                                           |
| `scroll SEL X Y DX DY`                                 | Scroll at the given point. Negative deltas move left or up.                            |
| `type SEL TEXT`                                        | Type text into the window. Quote text with spaces.                                     |
| `key SEL KEY`                                          | Press and release a key. Use an evdev code or a name such as `enter`, `ctrl`, or `f1`. |
| `press SEL KEY`                                        | Hold down a key.                                                                       |
| `release SEL KEY`                                      | Release a held key.                                                                    |

## Capture and focus

| Command         | Operation                                                                                                                                          |
| --------------- | -------------------------------------------------------------------------------------------------------------------------------------------------- |
| `shot SEL PATH` | Save a window's drawn contents as PNG, or PPM when the path ends in `.ppm`. The image matches the window's logical coordinates.                    |
| `screen PATH`   | Save the composited desktop as PNG. Multiple outputs produce `<path>-<output>.png` files. Requires a supported compositor screen-capture protocol. |
| `toplevels`     | List compositor windows and their states, including windows outside the proxy.                                                                     |
| `focus`         | Report the activated compositor window.                                                                                                            |
| `focus SEL`     | Activate the window by its compositor toplevel ID or app ID/title substring.                                                                       |
| `focus back`    | Restore real focus to the previously activated window.                                                                                             |

`toplevels` and `focus` require the compositor to expose `zwlr_foreign_toplevel_manager_v1`.

To capture a browser tab or popup, find its `tab:<id>` with `wayluse surfaces`,
then run `wayluse screenshot -t tab:<id> ./popup.png`. The Chrome extension
must be connected through `wayluse browser-host`. The command also works
with `wayluse daemon --no-wayland`.

For clicking positions read from `shot` output — scale conversion, accuracy limits, and verification — see [Coordinates](coordinates.md).

## Virtual pointers and file pickers

| Command                                   | Operation                                                                                                                  |
| ----------------------------------------- | -------------------------------------------------------------------------------------------------------------------------- |
| `pointer create [--id ID] [--label TEXT]` | Register a virtual pointer and print its ID. Use IDs 0–7. If both flags are present, put `--id` first.                     |
| `pointer list`                            | List registered pointers and labels.                                                                                       |
| `pointer hide ID`                         | Hide an overlay while keeping its slot registered.                                                                         |
| `pointer delete ID`                       | Hide the overlay and free its slot.                                                                                        |
| `picker next PATH [PATH ...]`             | Queue paths as the answer to the next portal FileChooser call. Relative paths resolve from the caller's working directory. |
| `picker next --cancel`                    | Queue cancellation as the next response.                                                                                   |
| `picker list`                             | Inspect the pending responses in consumption order.                                                                        |
| `picker clear`                            | Discard all pending responses.                                                                                             |

A click without a pointer ID uses slot 0. Each queued picker answer is consumed once by an app using the proxy's D-Bus FileChooser.
