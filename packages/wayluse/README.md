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

## JSON-RPC protocol schema

[src/rpc-schema.json](src/rpc-schema.json) defines the proposed JSON-RPC 2.0
message format. The existing daemon control socket uses its line protocol.
The proposed framing is a 4-byte little-endian byte count followed by UTF-8
JSON. The schema validates the decoded JSON message.

The client sends `ping` with `params.clientApiVersion` set to
`WayluseComputerUseIPC-1`. The server returns the same version as
`result.serverApiVersion`. For operations, the JSON-RPC method is `request`.
Its params carry `clientApiVersion`, `requestType`, and a `request` object.
`deadlineUnixMilliseconds` and `codexTurnMetadata` are optional envelope fields.

| `requestType`                           | Wayluse operation                                                                    | `request` fields                                                                                              |
| --------------------------------------- | ------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------- |
| `ComputerUseIPCListAppsRequest`         | `sky.list_apps()`                                                                    | Empty object                                                                                                  |
| `ComputerUseIPCAppStartRequest`         | `sky.launch_app()`                                                                   | `app` is a desktop application ID                                                                             |
| `ComputerUseIPCAppGetSkyshotRequest`    | `sky.get_window_state()`                                                             | `app` selects a window. `disableDiff` is accepted for payload compatibility. Wayluse returns a full snapshot. |
| `ComputerUseIPCAppPerformActionRequest` | `sky.click()`, `sky.drag()`, `sky.scroll()`, `sky.press_key()`, or `sky.type_text()` | `app` selects a window. `action` contains one of `click`, `drag`, `scroll`, `pressKey`, or `type`.            |
| `WayluseIPCListWindowsRequest`          | `sky.list_windows()`                                                                 | Empty object                                                                                                  |

For window requests, `app` accepts a Wayluse selector such as `1:10`. Pointer
actions use window-relative logical coordinates. Click and scroll use
`at.coordinate._0` for the point. Drag uses `from` and `to`. The shared
`ComputerUseIPC*` names and action shapes follow the
[macOS Sky IPC layout](https://github.com/missuo/wisp/blob/main/DESIGN.md#141-ipc-protocol).
