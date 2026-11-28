# Sky operations

Send code to `bun -` as shown in [SKILL.md](../SKILL.md). The examples below omit the `sky.` prefix. Await each operation except `drag_handle()`, which returns a handle synchronously. Use current window objects from `list_windows()` or `list_apps()`. Targeted input uses logical, window-relative coordinates and leaves compositor focus and the desktop pointer in place.

## Discover, launch, capture, and focus

| Method | Operation |
| --- | --- |
| `list_windows()` | Return injectable windows. Wayluse records can include proxy connection, surface, and popup geometry. |
| `list_apps()` | Return app IDs, display names, and their windows, including apps discovered through desktop entries. |
| `launch_app({ app })` | Launch an app through the proxy. Use an app ID from `list_apps()`. |
| `get_window({ id })` | Refresh a window record by its numeric Sky ID. Throws if the window has closed. |
| `get_window_state({ window, include_screenshot?, query? })` | Return the current window, accessibility tree, tree source, and screenshots. Set `include_screenshot: false` to skip capture or `query` to filter the tree. |
| `get_screenshot()` | Capture the composited desktop and return a screenshot record per output. |
| `get_displays()` | Return Wayland, managed X11, and proxied D-Bus endpoints. |
| `activate_window({ window })` | Give the target real compositor focus. |
| `get_focused_window()` | Return the active compositor toplevel or `null`. Its ID is a compositor toplevel ID. |
| `restore_focus()` | Restore focus to the previously activated window. |

Sky screenshot records contain `filepath`, `bytes`, and `data_url`. JPEG conversion requires ffmpeg or ImageMagick. Desktop capture and focus have the same compositor protocol requirements as the CLI. The current accessibility tree is an observation-only fallback with source `x11`.

## Pointer, keyboard, and text

A `?` marks optional fields. Pointer operations accept `pointer_id` (0–7), which overrides the client's configured `pointerId`.

| Method | Operation |
| --- | --- |
| `click({ window, x, y, mouse_button?, click_count?, key?, duration?, pointer_id? })` | Click at a point. Optional fields select the button, repetition count, held key chord, and hold duration in milliseconds. |
| `move({ window, x, y, key?, pointer_id? })` | Move to an absolute point within the window, optionally with a key chord held. |
| `move_relative({ window?, dx, dy, key?, pointer_id? })` | Move by an offset from the last tracked pointer position. Pass the window to target it directly. |
| `drag({ window, path, key?, pointer_id? })` | Drag along two or more `{ x, y }` points, optionally with a key chord held. |
| `drag_handle({ window, pointer_id? })` | Return a handle. Await `start({ x, y })`, then `move_to({ x, y })` as needed, and release with `end()`. |
| `scroll({ window, direction, x?, y?, pixels?, key?, pointer_id? })` | Scroll up, down, left, or right. Supply both coordinates or omit both. The default distance is 300 logical pixels. |
| `press_key({ window?, key, duration? })` | Press and release a key or chord, such as `Control_L+Shift_L+t`. The optional hold duration is in milliseconds. |
| `key_down({ window?, key })` | Press and hold a key or chord. |
| `key_up({ window?, key })` | Release a held key or chord. |
| `type_text({ window?, text })` | Inject text into the target. Use a window to target it directly. |
| `type_characters({ window, text })` | Inject text and return the number of characters processed. |
| `perform_secondary_action({ window, element_id, action })` | Compatibility method for accessibility actions. The current backend throws an AT-SPI error. Use coordinates for pointer input. |

ASCII text uses injected key events. Non-ASCII text uses `wl-copy` and paste with clipboard restoration when the previous contents can be read.

## Clipboard and audio

| Method | Operation |
| --- | --- |
| `clipboard_read({ window })` | Snapshot clipboard contents and return an opaque reusable handle. |
| `clipboard_write({ window, handle })` | Restore clipboard contents from a saved handle. |
| `clipboard_release({ handle })` | Discard a saved snapshot. Releasing the same handle again is safe. |
| `start_audio_recording({ max_duration_ms? } = {})` | Start an audio capture, optionally limited to the given duration. |
| `stop_audio_recording()` | Stop the active recording and return its `filepath`, `bytes`, and `data_url`. |

Clipboard operations require the `wl-clipboard` utilities. Audio requires `pactl` and ffmpeg. Enable audio with `SKY_ENABLE_AUDIO=1` or `createWayluseClient({ enableAudio: true })` to expose both recording methods.

## Virtual pointers and file pickers

| Method | Operation |
| --- | --- |
| `list_pointers()` | Return the registered pointer IDs and labels. |
| `create_pointer({ id?, label? } = {})` | Register a pointer and return its ID and label. Omitting the ID lets the daemon allocate one. |
| `hide_pointer({ pointer_id })` | Hide the pointer overlay and retain its slot. |
| `delete_pointer({ pointer_id })` | Hide the pointer and free its slot. |
| `queue_file_picker({ paths })` | Queue file paths or file URIs for the next proxied FileChooser call. |
| `queue_file_picker({ cancel: true })` | Queue a cancelled response. |
| `list_file_picker_queue()` | Return each pending response's index, cancellation flag, and URIs. |
| `clear_file_picker_queue()` | Discard all pending responses. |

The default `sky` client uses the Wayluse target. Use `createWayluseClient({ socketName: 'NAME' })` for a named daemon or pass `socketPath` for an explicit control socket. `createClient()` defaults to Wayluse. `createLinuxClient()` or `createClient({ target: 'linux' })` exposes the shared Linux-compatible methods.
