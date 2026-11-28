# sky-compatible

A TypeScript computer-use client for Linux and Wayland. It follows the
`@oai/sky` Linux API and communicates directly with the Wayluse control socket.
The package defines its own public TypeScript types for both targets.

- `target: "wayluse"` adds virtual pointers, focus restoration, display
  discovery, popup geometry, and a file-picker response queue.
- `target: "linux"` exposes the Linux-compatible view through `createLinuxClient()`.

## Requirements

- A running `wayluse` daemon (`wayluse daemon`) on a Wayland session.
- `ffmpeg` (or ImageMagick `magick`/`convert`) for JPEG screenshot transcoding.
- `wl-clipboard` (`wl-copy` / `wl-paste`) for clipboard operations and
  non-ASCII text injection.
- `pactl` + `ffmpeg` for optional audio recording.
- Optional compositor IPC for window size and floating state: `hyprctl -j clients`
  (Hyprland) or `swaymsg -t get_tree` (sway).

## Usage

```ts
import { sky } from 'sky-compatible'

// Default `sky` is `target: "wayluse"`.
const windows = await sky.list_windows()
const win = windows.find((w) => w.app === 'foot')
if (!win) throw new Error('no foot window')

const state = await sky.get_window_state({ window: win })
console.log(state.ax_tree) // condensed text; JSON.stringify keeps all fields

// Targeted input never activates the window or moves the desktop pointer.
await sky.click({ window: win, x: 40, y: 30, pointer_id: 2 })
await sky.type_text({ window: win, text: 'hello\n' })
await sky.get_screenshot()

// Wayluse-native extensions ride the same daemon.
await sky.create_pointer({ label: 'agent' })
console.log(await sky.list_pointers())
console.log(await sky.get_displays())
await sky.queue_file_picker({ paths: ['/tmp/report.pdf'] })
```

Or create an isolated client:

```ts
import { createClient, createLinuxClient } from 'sky-compatible'

const client = createClient({
  socketPath: '/run/user/1000/wayluse.ctl',
  post_action_sleep_ms: 100,
  pointerId: 3, // default `--pointer N` for pointer gestures
  enableAudio: true,
})

await client.press_key({ key: 'Control_L+Shift_L+t', window: win })

// Explicit upstream-compatible view over the same daemon.
const linux = createLinuxClient({ socketPath: '/run/user/1000/wayluse.ctl' })
const linux2 = createClient({ target: 'linux' })
```

`createWayluseClient()` is the explicit `target: "wayluse"` factory.
`createClient()` defaults to `"wayluse"`.

## Options (`SkyCompatibleOptions`)

| Option                 | Default                                                           | Description                                                                              |
| ---------------------- | ----------------------------------------------------------------- | ---------------------------------------------------------------------------------------- |
| `target`               | `"wayluse"`                                                       | `"wayluse"` (default) or `"linux"` for upstream compat.                                  |
| `post_action_sleep_ms` | `100`                                                             | Quiet period after input before the next action. `0` disables.                           |
| `mouse_size_px`        | `0`                                                               | Compatibility option from `@oai/sky` `LinuxOptions`.                                     |
| `socketPath`           | `$WAYLUSE_SOCK` → `$WAYCTL_SOCK` → `$XDG_RUNTIME_DIR/wayluse.ctl` | wayluse control socket path.                                                             |
| `socketName`           | `"wayluse"`                                                       | Socket name used when `socketPath` is unset.                                             |
| `pointerId`            | —                                                                 | Default virtual pointer ID (`0–7`) as `--pointer N`. Per-call `pointer_id` overrides it. |
| `enableAudio`          | `$SKY_ENABLE_AUDIO === "1"`                                       | Attach `start_audio_recording` / `stop_audio_recording`.                                 |
| `desktopAppDirs`       | XDG application dirs                                              | Override `.desktop` scan directories (testing).                                          |
| `tmpDir`               | `os.tmpdir()`                                                     | Screenshot/audio scratch directory.                                                      |
| `transport`            | `WayluseClient`                                                   | Injectable transport for testing.                                                        |

When `OAI_SKY_CONFIG_PATH` is set, the lazily-created `sky` singleton reads a
JSON object of these options from that file (non-`wayluse`/`linux` targets
and invalid JSON fail clearly). The singleton always uses `target: "wayluse"`.
Select Linux compatibility through a factory.

## Wayluse extensions

All pointer gestures (`click`, `move`, `move_relative`, `drag`,
`drag_handle`, `scroll`) accept an optional per-call `pointer_id: 0–7`,
sent as the daemon's `--pointer N` selector and falling back to the
configured `pointerId`. `drag_handle({ window, pointer_id })` scopes the
handle to window-relative coordinates on that pointer slot;
`move_relative({ window, dx, dy })` moves relative to that window's last
tracked position.

- `get_window({ id })` — rehydrate an open window record by ID.
- `get_displays()` — `wayluse display` Wayland/X11/D-Bus endpoints.
- `get_focused_window()` / `restore_focus()` — `wayluse focus` / `focus back`
  via `windows.ts` helpers.
- `list_pointers()` / `create_pointer()` / `hide_pointer()` /
  `delete_pointer()` — `wayluse pointer …` via `wayluse-extras.ts`.
- `queue_file_picker()` / `list_file_picker_queue()` /
  `clear_file_picker_queue()` — `wayluse picker …` via `wayluse-extras.ts`.
- `list_windows()` windows carry `conn`, `surface`, and `popups` metadata;
  every `Wayluse.Window` remains assignable to `FullDesktop.Window`.

## Behavior notes

- **Targeted input contract.** Supplying `window` sends input through the
  window's wayluse selector (`<conn>:<surface>`) _without_ activating it and
  without moving the desktop pointer. Targeted input never falls back to
  activating the window; `activate_window()` is the only focus path.
- **Pointer coordinates.** `click`, `move`, `scroll`, `drag`, and `drag_handle`
  require a window and use window-relative coordinates. Window records omit
  desktop position.
- **Accessibility.** `get_window_state()` returns a dependency-free X11
  fallback `ax_tree` (`ax_tree_source: "x11"`). Those nodes are
  observation-only: `perform_secondary_action` and element-targeted input throw
  a clear AT-SPI error.
- **Text injection.** ASCII text is injected as key events; non-ASCII text is
  routed through `wl-copy` + `Ctrl+V`, restoring the previous clipboard
  contents when readable.
- **Clipboard handles.** `clipboard_read` snapshots the clipboard and returns
  an opaque reusable handle; `clipboard_release` is idempotent.

## Development

```bash
vp install
vp fmt --write   # format
vp check         # format + lint + typecheck
vp test run      # run Vitest suite
vp pack          # emits dist/index.mjs + dist/index.d.mts + sourcemap
npm pack --dry-run
```

## License

See the repository root for license information.
