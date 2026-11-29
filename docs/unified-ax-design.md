# Unified Accessibility & Browser Automation (`wayluse-daemon` + `wayluse connect`)

Wayluse integrates Wayland desktop automation, native OS accessibility (AT-SPI2 over D-Bus), and the Chrome browser extension through a single Rust daemon (`wayluse-daemon`) and a stdio JSON-RPC 2.0 gateway (`wayluse connect`).

## Architecture

```text
[Chrome Extension] ──(Native Messaging)──▶ [wayluse browser-host] (Rust)
                                                    │ (host.sock)
                                                    ▼
[Wayland Apps] ──(FFI / internal .wl.ctl)──▶ [wayluse-daemon] (Rust)
[AT-SPI2 Bus]  ──(FFI / libatspi_native.a)─▶   ├─ wayland-use proxy thread
                                               ├─ AT-SPI2 D-Bus bridge (C FFI)
                                               ├─ BrowserExtensionClient (Rust)
                                               └─ Unified AX & SnapshotStore
                                                    ▲
                                                    │ (<name>.ctl)
                                        ┌───────────┴───────────┐
                                 [wayluse connect]        [wayluse snap/click/...]
                                 (stdio NDJSON RPC)       (CLI direct)
                                        ▲
                                        │ (stdin / stdout only)
                                 [sky (TypeScript)]
```

- **`packages/at-spi`** (C, zero external dependencies): Connects directly to the AT-SPI2 D-Bus Unix socket (`AT_SPI_BUS_ADDRESS` or session `org.a11y.Bus.GetAddress()`), walks widget trees, prunes embedded web containers (`document_web`, `document_frame`, `html_container`, `embedded`), adjusts window-relative bounds using `xdg_surface` geometry, and runs semantic AT-SPI actions (`DoAction`, `SetTextContents`, `SetCurrentValue`, `GrabFocus`, `SelectChild`).
- **`packages/browser-extension-client`** (Rust): Native Messaging host (`wayluse browser-host`), Unix socket `BrowserExtensionClient`, command decomposition, network capture helpers (`start/stop/search/get`), `tab_dev_logs` helper, and CDP Unified AX / `SnapshotStore` engine.
- **`packages/wayluse-daemon`** (Rust): Embeds `wayland-use` (`libwayland_use.a`) and `packages/at-spi` (`libatspi_native.a`) via FFI, manages `BrowserExtensionClient` + `SnapshotStore`, prunes browser web containers to `[subsurface=tab:<id>]` (or grafts CDP AX trees inline on `--deep` / `deep: true`), dispatches two-tier element actions (`ax_semantic` / `cdp_input` first, Wayland background input fallback unless `--synthetic`), exposes `ax/network` and `ax/console`, and serves legacy `WayluseComputerUseIPC-1` plus `wayluse/*`, `browser/*`, `ax/*` methods and `wayluse connect`.
- **`packages/wayluse`** (Rust multi-call CLI): Exposes `wayluse daemon` (`--atspi-bus`, `--no-atspi`, `--no-wayland`), `wayluse connect`, `wayluse browser-host`, Unified AX CLI commands (`surfaces`, `open --capture-network`, `snap --deep`, `fill`, `dialog`, `network`, `console`, `@ref` actions with `--synthetic`), and legacy `wayland-use` commands.
- **`packages/sky-compatible`** (TypeScript): Never connects directly to IPC sockets; spawns `wayluse connect` with automatic `ref()`/`unref()` lifecycle management so user scripts exit cleanly. `sky.get_window_state` returns `ax_tree_source: "at_spi"` when AT-SPI is available (falling back to `"x11"`), `element_id` / `perform_secondary_action` route through the unified daemon RPC, and `BrowserAxScope` exposes network capture and console log inspection methods.
- **`packages/browser-extension`** (MV3 Chrome Extension): Self-contained TypeScript protocol types in `src/protocol/`, supporting `tab_ax_get_state`, `tab_ax_action`, `NetworkCapture` (`chrome.webRequest` HAR capture), `tab_dev_logs` (`Runtime.consoleAPICalled`, `Log.entryAdded`, `Runtime.exceptionThrown` auto-enabled on debugger attach), `CursorOverlay`, and `executeCdp`.

## Usage

```bash
# Start unified daemon (Wayland proxy + AT-SPI2 bridge + Browser bridge + AX SnapshotStore)
wayluse daemon

# Connect over stdio NDJSON JSON-RPC 2.0 (used automatically by sky)
wayluse connect

# Unified AX CLI
wayluse surfaces
wayluse open https://example.com -i --capture-network
wayluse snap -t win:Google\ Chrome --deep
wayluse snap -t tab:42 -i -c
wayluse fill @s001:2 "hello"
wayluse click @s001:3 --synthetic
wayluse network requests -t tab:42 --status 200
wayluse console logs -t tab:42 --level error,warn
wayluse dialog accept -t tab:42
```
