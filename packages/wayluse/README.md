# wayluse

Wayland computer-use CLI and Sky-compatible JavaScript client for Linux x64 and arm64 with glibc.

```sh
bun i -g wayluse
wayluse daemon
```

Alternatively, run `npm install -g wayluse`. Both installers select the matching `@nakasyou/wayluse-linux-x64` or `@nakasyou/wayluse-linux-arm64` optional dependency.

Add the client to your JavaScript project with `bun add wayluse`.

```ts
import { sky } from 'wayluse/sky'

const windows = await sky.list_windows()
```

The client connects to the running daemon over its local control socket.

See the [project README](https://github.com/nakasyou/wayluse) for daemon options and compositor requirements.

## JSON-RPC control socket

The CLI and Sky client both communicate with the daemon using JSON-RPC 2.0
over the existing Unix socket (`$XDG_RUNTIME_DIR/wayluse.ctl` by default).
Each connection carries one request and one response. Each message starts with
a 4-byte little-endian body length, followed by that many UTF-8 JSON bytes.
The body limit is 128 KiB. [src/rpc-schema.json](src/rpc-schema.json) defines
the decoded messages.

Send `ping` with `params.clientApiVersion` set to `WayluseComputerUseIPC-1`
to check compatibility. The daemon returns `result.serverApiVersion`.
Operation calls use `method: "request"` and send `clientApiVersion`,
`requestType`, and `request` in `params`. The envelope also accepts
`deadlineUnixMilliseconds` and `codexTurnMetadata`.

| `requestType`                           | Daemon operation                                                                                                | `request` fields                                                                                           |
| --------------------------------------- | --------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------- |
| `WayluseIPCListWindowsRequest`          | List injectable windows                                                                                         | Empty object                                                                                               |
| `ComputerUseIPCAppPerformActionRequest` | Click, drag, scroll, press a key, or type text                                                                  | `app` selects a window. `action` contains exactly one of `click`, `drag`, `scroll`, `pressKey`, or `type`. |
| `WayluseIPCCommandRequest`              | Run a Wayluse control command such as `display`, `toplevels`, `focus`, `screen`, `shot`, `pointer`, or `picker` | `command` is the command name. `arguments` contains its positional arguments and flags in order.           |

The daemon returns operation output in `result.output` and failures in
`error`. Its output keeps the CLI's text format. Sky assembles its app list
from local desktop entries and window records, starts apps locally, and builds
window state from the window list and `shot` calls.

The shared action request follows the
[macOS Sky IPC layout](https://github.com/missuo/wisp/blob/main/DESIGN.md#141-ipc-protocol).
Use a Wayluse selector such as `1:10` for `app`. Coordinates are logical
pixels relative to the window. Click and scroll use `at.coordinate._0`, and
drag uses `from` and `to`. Click supports a count of one or two. Scroll
converts each page to 300 logical pixels. `pressKey` accepts one Wayluse key
name or code.
