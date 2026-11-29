# Sky operations

Send code to `bun -` as shown in [SKILL.md](../SKILL.md). The examples below omit the `sky.` prefix. Await each operation except `drag_handle()`, which returns a handle synchronously. Use current window objects from `list_windows()` or `list_apps()`. Targeted input uses logical, window-relative coordinates and leaves compositor focus and the desktop pointer in place.

Under the hood, `WayluseClient` spawns `wayluse connect` and speaks NDJSON JSON-RPC 2.0 over `stdin`/`stdout` (with automatic `ref()`/`unref()` while idle so short-lived scripts exit cleanly without touching IPC sockets directly).

## Discover, launch, capture, and focus

| Method                                                             | Operation                                                                                                                                                                                                                 |
| ------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `list_windows()`                                                   | Return injectable windows. Wayluse records can include proxy connection, surface, and popup geometry.                                                                                                                     |
| `list_apps()`                                                      | Return app IDs, display names, and their windows, including apps discovered through desktop entries.                                                                                                                      |
| `launch_app({ app })`                                              | Launch an app through the proxy. Use an app ID from `list_apps()`.                                                                                                                                                        |
| `get_window({ id })`                                               | Refresh a window record by its numeric Sky ID. Throws if the window has closed.                                                                                                                                           |
| `get_window_state({ window, include_screenshot?, query?, deep? })` | Return the current window, accessibility tree (`ax_tree_source: 'at_spi'` or `'x11'`), and screenshots. Set `include_screenshot: false` to skip capture, `query` to filter, or `deep: true` to graft browser subsurfaces. |
| `get_screenshot()`                                                 | Capture the composited desktop and return a screenshot record per output.                                                                                                                                                 |
| `get_displays()`                                                   | Return Wayland, managed X11, and proxied D-Bus endpoints.                                                                                                                                                                 |
| `activate_window({ window })`                                      | Give the target real compositor focus.                                                                                                                                                                                    |
| `get_focused_window()`                                             | Return the active compositor toplevel or `null`. Its ID is a compositor toplevel ID.                                                                                                                                      |
| `restore_focus()`                                                  | Restore focus to the previously activated window.                                                                                                                                                                         |

Sky screenshot records contain `filepath`, `bytes`, and `data_url`. JPEG conversion requires ffmpeg or ImageMagick. Desktop capture and focus have the same compositor protocol requirements as the CLI. When AT-SPI2 is active on the daemon, `get_window_state` returns live desktop trees with `ax_tree_source: "at_spi"` (and `[subsurface=tab:<id>]` / `deep: true` browser grafting), falling back to `"x11"` when AT-SPI is unavailable.

## Pointer, keyboard, and text

A `?` marks optional fields. Pointer operations accept `pointer_id` (0–7), which overrides the client's configured `pointerId`.

| Method                                                                                              | Operation                                                                                                                                                                                   |
| --------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `click({ window, x?, y?, element_id?, mouse_button?, click_count?, key?, duration?, pointer_id? })` | Click at coordinates or via an AT-SPI/CDP `element_id` (`@snap:id` or `atspi:...`). Optional fields select the button, repetition count, held key chord, and hold duration in milliseconds. |
| `move({ window, x, y, key?, pointer_id? })`                                                         | Move to an absolute point within the window, optionally with a key chord held.                                                                                                              |
| `move_relative({ window?, dx, dy, key?, pointer_id? })`                                             | Move by an offset from the last tracked pointer position. Pass the window to target it directly.                                                                                            |
| `drag({ window, path, key?, pointer_id? })`                                                         | Drag along two or more `{ x, y }` points, optionally with a key chord held.                                                                                                                 |
| `drag_handle({ window, pointer_id? })`                                                              | Return a handle. Await `start({ x, y })`, then `move_to({ x, y })` as needed, and release with `end()`.                                                                                     |
| `scroll({ window, direction, x?, y?, element_id?, pixels?, key?, pointer_id? })`                    | Scroll up, down, left, or right at coordinates or an `element_id`. Supply both coordinates or omit both. The default distance is 300 logical pixels.                                        |
| `press_key({ window?, key, duration? })`                                                            | Press and release a key or chord, such as `Control_L+Shift_L+t`. The optional hold duration is in milliseconds.                                                                             |
| `key_down({ window?, key })`                                                                        | Press and hold a key or chord.                                                                                                                                                              |
| `key_up({ window?, key })`                                                                          | Release a held key or chord.                                                                                                                                                                |
| `type_text({ window?, text, element_id? })`                                                         | Inject text into the window or focus/set an AT-SPI/CDP `element_id`.                                                                                                                        |
| `type_characters({ window, text })`                                                                 | Inject text and return the number of characters processed.                                                                                                                                  |
| `perform_secondary_action({ window, element_id, action })`                                          | Invoke a semantic AT-SPI or CDP accessibility action on `element_id` (falls back to throwing `ELEMENT_ACTION_ERROR` when the daemon transport lacks `ax/action` support).                   |

ASCII text uses injected key events. Non-ASCII text uses `wl-copy` and paste with clipboard restoration when the previous contents can be read.

## Clipboard and audio

| Method                                             | Operation                                                                     |
| -------------------------------------------------- | ----------------------------------------------------------------------------- |
| `clipboard_read({ window })`                       | Snapshot clipboard contents and return an opaque reusable handle.             |
| `clipboard_write({ window, handle })`              | Restore clipboard contents from a saved handle.                               |
| `clipboard_release({ handle })`                    | Discard a saved snapshot. Releasing the same handle again is safe.            |
| `start_audio_recording({ max_duration_ms? } = {})` | Start an audio capture, optionally limited to the given duration.             |
| `stop_audio_recording()`                           | Stop the active recording and return its `filepath`, `bytes`, and `data_url`. |

Clipboard operations require the `wl-clipboard` utilities. Audio requires `pactl` and ffmpeg. Enable audio with `SKY_ENABLE_AUDIO=1` or `createWayluseClient({ enableAudio: true })` to expose both recording methods.

## Virtual pointers and file pickers

| Method                                 | Operation                                                                                     |
| -------------------------------------- | --------------------------------------------------------------------------------------------- |
| `list_pointers()`                      | Return the registered pointer IDs and labels.                                                 |
| `create_pointer({ id?, label? } = {})` | Register a pointer and return its ID and label. Omitting the ID lets the daemon allocate one. |
| `hide_pointer({ pointer_id })`         | Hide the pointer overlay and retain its slot.                                                 |
| `delete_pointer({ pointer_id })`       | Hide the pointer and free its slot.                                                           |
| `queue_file_picker({ paths })`         | Queue file paths or file URIs for the next proxied FileChooser call.                          |
| `queue_file_picker({ cancel: true })`  | Queue a cancelled response.                                                                   |
| `list_file_picker_queue()`             | Return each pending response's index, cancellation flag, and URIs.                            |
| `clear_file_picker_queue()`            | Discard all pending responses.                                                                |

The default `sky` client uses the Wayluse target. Use `createWayluseClient({ socketName: 'NAME' })` for a named daemon, pass `socketPath` for an explicit control socket, or pass `wayluseBin` (or set `WAYLUSE_BIN`) to override which `wayluse` executable is spawned for `wayluse connect`. `createClient()` defaults to Wayluse. `createLinuxClient()` or `createClient({ target: 'linux' })` exposes the shared Linux-compatible methods.

## Unified AX and Browser (`createUnifiedClient`)

Use `createUnifiedClient(options?)` from `wayluse/sky` to control both Wayland desktop windows (`win:<id>`) and Chrome extension tabs (`tab:<id>`) through a shared `UnifiedControlPlane` and `AxScope` over the same `wayluse connect` process.

```ts
import { createUnifiedClient } from 'wayluse/sky'

const plane = createUnifiedClient()
try {
  const tab = await plane.open('https://example.com')
  const snap = await tab.snapshot({ interactive: true, compact: true })
  console.log(snap.to_string())
  await plane.scopeFor(snap.tree.children![0]!.ref!).click(snap.tree.children![0]!.ref!)
} finally {
  plane.close()
}
```

| Method / Symbol                                                        | Operation                                                                                                                                |
| ---------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------- |
| `createUnifiedClient(options?)`                                        | Return a `UnifiedControlPlane` plus `{ client, close() }` routed exclusively over `wayluse connect`.                                     |
| `plane.surfaces()`                                                     | List all open Wayland windows (`win:*`) and browser tabs (`tab:*`).                                                                      |
| `plane.open(url, { claimTabId?, captureNetwork? })`                    | Create or claim a browser tab, optionally start network capture, navigate to `url`, wait for AX quiet, and return a `BrowserAxScope`.    |
| `plane.window(selector)` / `plane.tab(tabId)`                          | Return a `DesktopAxScope` or `BrowserAxScope`.                                                                                           |
| `plane.scopeFor(targetOrSurface)`                                      | Resolve `win:...`, `tab:...`, or `@<snap>:<id>` into its `AxScope`.                                                                      |
| `plane.pickerNext(paths)`                                              | Queue file paths on the Wayluse portal FileChooser queue.                                                                                |
| `scope.snapshot(opts?)`                                                | Capture a `SnapshotEnvelope` (`interactive`, `compact`, `skeleton`, `deep`, `root`, `query`, `diff`, `screenshot`).                      |
| `scope.click(target, opts?)` / `fill` / `type` / `paste`               | Act on `@<snap>:<id>`, `@<id>`, `[x, y]`, or `{ role, name?, exact? }` with fail-closed `epoch` validation and `CursorOverlay` movement. |
| `scope.press` / `select` / `selectText` / `scroll` / `drag` / `action` | Keyboard chords, `<select>` options, text selection ranges, scrolling, dragging, and secondary actions.                                  |
| `tab.startNetworkCapture()` / `stopNetworkCapture()`                   | Start or stop HTTP request capture for the tab (stopping returns the HAR 1.2 log).                                                       |
| `tab.networkRequests(opts?)` / `networkRequest(id)`                    | Search captured HTTP requests (`query`, `method`, `status`, `offset`, `limit`) or fetch full request/response details for one `id`.      |
| `tab.consoleLogs(opts?)` / `clearConsoleLogs()`                        | Read or clear browser console, `Log.entryAdded`, and uncaught exception entries (`filter`, `levels`, `limit`, `clear`).                  |
| `tab.handleDialog('accept' \| 'dismiss', promptText?)`                 | Respond to an active JavaScript dialog on a `BrowserAxScope`.                                                                            |

Errors throw `AxError` (`{ code, message, retryable, action_may_have_fired }`) with codes `STALE_REF`, `STALE_EPOCH`, `AMBIGUOUS_TARGET`, `NOT_ACTIONABLE`, `INTERRUPTED_BY_MODAL`, `UNSUPPORTED_SEMANTIC_ACTION`, `BACKGROUND_UNAVAILABLE`, `SURFACE_NOT_FOUND`, and `INVALID_ARGS`.
