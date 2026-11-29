# Browser Bridge Protocol

Reverse-engineered from the OpenAI ChatGPT Chrome extension (`hehggadaopoacecdllhhajmbjkdcmajg`,
manifest version `1.26.1102.11740`) and the Codex Desktop `app.asar` / `extension-host` native
messaging binary (Codex Desktop `26.1120.50957`, chrome plugin `26.1016.51333`).

This document defines the wire protocol shared by
[`packages/browser-extension`](../packages/browser-extension) (the extension side) and
[`packages/browser-extension-client`](../packages/browser-extension-client) (the client /
native-host side). Both ends of the pipe speak the protocol described here.

## Architecture

```
┌──────────────┐  native messaging   ┌───────────────────┐
│ ChatGPT ext  │ ══════════════════▶ │ extension-host     │
│ (background) │ ◀══════════════════ │ (Rust, spawned by  │
└──────────────┘   stdio, 4-byte LE  │  Chrome per        │
                                     │  connectNative)    │
                                     └─────────┬─────────┘
                                               │ WebSocket / unix socket
                                               ▼
                                     ┌───────────────────┐      ┌──────────────┐
                                     │ codex app-server   │ ──▶ │ node_repl     │
                                     │ (remote control)   │     │ browser       │
                                     └───────────────────┘     │ service       │
                                                                └──────────────┘
```

Our equivalent:

```
┌──────────────────────────┐  native messaging   ┌─────────────────────────┐
│ packages/browser-        │ ══════════════════▶ │ browser-extension-client │
│ extension service worker │ ◀══════════════════ │ host binary (spawned by  │
└──────────────────────────┘   stdio, 4-byte LE  │ Chrome via manifest)     │
                                                 └────────────┬────────────┘
                                                              │ unix socket
                                                              ▼
                                                 ┌─────────────────────────┐
                                                 │ BrowserExtensionClient   │
                                                 │ (any local process)      │
                                                 └─────────────────────────┘
```

## Layer 1 — Framing

Chrome Native Messaging framing on stdin/stdout of the host process:

```
uint32 LE length │ UTF-8 JSON message (length bytes)
```

The same JSON messages are relayed verbatim over the client's unix socket, one
length-prefixed frame per message (clients of `browser-extension-client` may also
use newline-delimited JSON — see `client.md`).

## Layer 2 — JSON-RPC 2.0 envelopes

All messages are JSON-RPC 2.0 objects. Three shapes:

```jsonc
// request (peer-level id is a monotonically increasing integer starting at 1)
{"jsonrpc":"2.0","id":1,"method":"<method>","params":{...}}

// success / error response
{"jsonrpc":"2.0","id":1,"result":{...}}
{"jsonrpc":"2.0","id":1,"error":{"code":1,"message":"...","data":{...}}}

// notification / event (no id)
{"jsonrpc":"2.0","method":"<method>","params":{...}}
```

Semantics copied from the original `RpcPeer` implementation:

- Incoming `{method, params}` **without** `id` → dispatched to _event listeners_
  registered for that method name (fire-and-forget notifications).
- Incoming `{id, method, params}` → handled by the _request handler_ registered
  for `method`; replies `{id, result}` or `{id, error:{code,message}}`.
  `code: -1` means "no handler registered for method", `code: 1` means the
  handler threw (`message` = `err.message`).
- A request without params is sent as `{"jsonrpc":"2.0","id":N,"method":"..."}`
  (no `params` key).

### Transport-level request ids

The extension also sends host-directed requests with string ids
`"native-host:<N>"` (e.g. `{"jsonrpc":"2.0","id":"native-host:3","method":"codexRuntime/status"}`).
Replies keep the same string id. Host-originated messages use numeric ids or no
id; the extension treats unmatched `"native-host:N"` response ids as consumed.

In the original, host-handled methods are namespaced `codexRuntime/*`:

| method                                                                  | direction | purpose                         |
| ----------------------------------------------------------------------- | --------- | ------------------------------- |
| `codexRuntime/hello`                                                    | ext→host  | handshake / version exchange    |
| `codexRuntime/status`                                                   | ext→host  | app-server status               |
| `codexRuntime/ensure...`                                                | ext→host  | ensure app-server running       |
| `codexRuntime/tabContextAsset/{create,appendChunk,finish,abort,remove}` | ext→host  | stream large tab-context assets |
| `codexRuntime/openLocalFile`                                            | ext→host  | open a file in the desktop app  |

Our host answers `wayluseRuntime/*` (same shapes) and also accepts the
`codexRuntime/*` aliases for parity testing.

### Channel multiplexing

One native-messaging pipe carries two logical channels distinguished by a
top-level `type` member:

- `{"jsonrpc":...,"type":"control"}` → **control channel**
- no `type` member → **browser channel**

The control channel carries auxiliary requests (cloud fetch, session config,
`turnEnded` fan-out). The browser channel carries the session API below.

## Layer 3 — Session API (host → extension requests)

Methods registered on the extension's browser-channel peer. Every method that
touches session state takes merged _session params_ (see below).

| method                           | params (beyond session params)                | result                                                                                                                                                                                                                                 |
| -------------------------------- | --------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ping`                           | —                                             | `"pong"`                                                                                                                                                                                                                               |
| `getInfo`                        | —                                             | `{browserTabMentions?, capabilities:{browser:CapInfo[],tab:CapInfo[]}, family, metadata:{extensionId,extensionInstanceId}, name, type:"extension", version, apiSupportOverrides?, agentRequestHeaderEnabled?, requestHeadersVersion?}` |
| `getTabs`                        | —                                             | `[{id,active,title,url,windowId,...chrome.tabs.Tab fields}]`                                                                                                                                                                           |
| `getUserTabs`                    | `{includeFavicons?,limit?,query?}`            | same shape as getTabs                                                                                                                                                                                                                  |
| `getUserHistory`                 | `{limit?,queries?,from?,to?}`                 | `{items:[{url,title?,dateVisited}]}`                                                                                                                                                                                                   |
| `getTabContext`                  | `{tabId?}`                                    | page context object (title/url/text excerpt)                                                                                                                                                                                           |
| `executeTabRead`                 | `{tabId,...}`                                 | script-read result                                                                                                                                                                                                                     |
| `getBookmarks`                   | —                                             | chrome.bookmarks tree                                                                                                                                                                                                                  |
| `getRecentlyClosedSessions`      | —                                             | chrome.sessions list                                                                                                                                                                                                                   |
| `getTopSites`                    | —                                             | chrome.topSites list                                                                                                                                                                                                                   |
| `createNotification`             | `{title,message}`                             | notification id                                                                                                                                                                                                                        |
| `createTab`                      | `{preferredWindowId?}`                        | `{id,active:true,...}` (claims tab into session)                                                                                                                                                                                       |
| `claimUserTab`                   | `{tabId}`                                     | `{id,active:true,...}`                                                                                                                                                                                                                 |
| `markTab`                        | `{tabId,status:"handoff"\|"deliverable"}`     | `{}`                                                                                                                                                                                                                                   |
| `finalizeTabs`                   | `{keep:[tabId,...]}`                          | releases non-kept marks, ends turn                                                                                                                                                                                                     |
| `nameSession`                    | `{name}`                                      | `{}`                                                                                                                                                                                                                                   |
| `turnEnded`                      | —                                             | ends the active turn, releases claimed tabs                                                                                                                                                                                            |
| `focusTab`                       | `{tabId}`                                     | activates tab + window; `false` if session unknown                                                                                                                                                                                     |
| `getCommittedTabUrl`             | `{tabId}`                                     | committed `chrome.tabs.Tab.url`                                                                                                                                                                                                        |
| `executeCdp`                     | `{tabId,method,commandParams}`                | CDP result object                                                                                                                                                                                                                      |
| `attach`                         | `{tabId}`                                     | attach chrome.debugger to session tab                                                                                                                                                                                                  |
| `attachTarget`                   | `{tabId,targetId}`                            | attach flattened sub-target                                                                                                                                                                                                            |
| `detach`                         | `{tabId}`                                     | detach debugger                                                                                                                                                                                                                        |
| `detachTarget`                   | `{tabId,targetId}`                            | detach sub-target                                                                                                                                                                                                                      |
| `attachBrowserUseNetworkPolicy`  | `{tabId,policy}`                              | install DNR header rules                                                                                                                                                                                                               |
| `detachBrowserUseNetworkPolicy`  | `{tabId}`                                     | remove them                                                                                                                                                                                                                            |
| `executeUnhandledCommand`        | `{type:"browser_*",...}`                      | capability command result                                                                                                                                                                                                              |
| `moveMouse`                      | `{tabId,x,y,waitForArrival?}`                 | overlay cursor movement                                                                                                                                                                                                                |
| `notifyCursorArrived`            | `{moveSequence,sessionId,turnId}`             | resolves moveMouse waiters                                                                                                                                                                                                             |
| `allowDownload`                  | `{tabId}`                                     | mark tab download-allowed                                                                                                                                                                                                              |
| `setBlobDownloadOrigin`          | `{tabId,origin}`                              | blob download origin override                                                                                                                                                                                                          |
| `browserAuthNewTargetProtection` | `{tabId}`                                     | popup intercept protection                                                                                                                                                                                                             |
| `getSiwcAccountContext`          | `{tabId,cloudUserId?}`                        | SIWC account context                                                                                                                                                                                                                   |
| `issueSiwcBrowserGrant`          | `{tabId,expectedAccount?,cloudUserId?}`       | grant                                                                                                                                                                                                                                  |
| `installSiwcBrowserGrantCookie`  | `{tabId,expectedAccount?,grant,cloudUserId?}` | installed                                                                                                                                                                                                                              |

Session-param validation in the original (mirrored):

- Methods that mutate require `session_id` and `turn_id`; `getUserTabs`,
  `getTabContext`, `focusTab`, `ping`, `getInfo` accept missing/empty ids.
- `session_context:"cached"` → the session must already exist and the turn must
  be the active turn; `"live"` creates/resumes.
- Unknown params pass through untouched.

### Session params

```jsonc
{
  "session_id": "session-abc",        // stable conversation/thread scope
  "turn_id": "turn-4",                // current turn within the session
  "session_context": "live" | "cached",
  "request_headers": [{"name":"x-foo","value":"{{session_id}}-bar"}], // ≤16 pairs, templated
  "agent_request_header_enabled": true,
  "browser_surface": "dot",           // optional surface marker
  "orbit_id": "..."                    // optional
}
```

They are merged into every request's `params` (`{...methodParams, ...sessionParams}` —
session params win).

## Layer 4 — Events (extension → host notifications)

| method                            | params                                                                                                                     |
| --------------------------------- | -------------------------------------------------------------------------------------------------------------------------- |
| `onCDPEvent`                      | `{source:{tabId?,sessionId?,targetId?},method,params}` — chrome.debugger.onEvent, minus `Target.receivedMessageFromTarget` |
| `onCDPDetach`                     | `{tabId,reason?}`-style debugger.onDetach payload                                                                          |
| `onDownloadChange`                | `{id,filename,url,status:"started"\|"complete"\|"interrupted"\|...}`                                                       |
| `onPageEvent`                     | `{...event,session_id,tabId}` — page lifecycle events carrying a session lease                                             |
| `onBrowserTabMentionsInvalidated` | none                                                                                                                       |
| `webMcpToolInvoked`               | `{...,session_id,turn_id,session_context}`                                                                                 |

Extension → host requests: `ping` (host answers `"pong"` — used as keepalive),
`turnEnded` (control channel), `fetch` (control channel).

## Layer 5 — Command envelope (client → service)

Agent-facing commands are flat objects; `type` is the command name:

```jsonc
{ "type": "cua_click", "browser_id": "ext-1", "tab_id": "123", "x": 41, "y": 290 }
```

Client transport wraps them:

```jsonc
// rpc
{
  "jsonrpc": "2.0",
  "id": 7,
  "method": "execute",
  "params": {
    "type": "cua_click",
    "browser_id": "...",
    "tab_id": "...",
    "x": 41,
    "y": 290,
    "client_timeout_ms": 30000,
  },
}
```

Result: command result object, optionally prefixed by `{"side_effects":[...display strings...]}`
which the client strips and displays before returning the remainder.

The complete 94-command vocabulary (extracted zod schemas) is
[`command-schemas.json`](../packages/browser-extension-client/src/generated/command-schemas.json).
Notable groups:

- browsers: `list_browsers`, `get_browser`, `get_default_browser`,
  `get_browser_for_url`, `get_browser_documentation`, `get_documentation`,
  `runtime_config`
- tabs: `create_tab`, `close_tab`, `get_tab`, `list_tabs`, `selected_tab`,
  `mark_tab`, `name_session`, `navigate_tab_{url,back,forward,reload}`
- user tab ops: `browser_user_{claim_tab,get_tab_context,open_tabs,history}`
- cua: `cua_{click,double_click,move,drag,scroll,type,keypress,download_media}`
- dom_cua: `dom_cua_{click,double_click,type,keypress,scroll,download_media,get_visible_dom}`
- playwright: `playwright_{evaluate,dom_snapshot,element_info,element_screenshot,
  wait_for_{url,load_state,timeout,download,file_chooser},download_path,
  file_chooser_set_files,locator_{click,dblclick,fill,press,press_sequentially,
  wait_for,count,select_option,set_checked,is_visible,is_enabled,
  all_text_contents,text_content,inner_text,get_attribute,read_all,download_media}}`
- ax: `tab_ax_{get_state,action}`
- cdp: `tab_cdp_{call,events}`
- clipboard: `tab_clipboard_{read,read_text,write,write_text}`
- content: `tab_content_export{,_gsuite,_youtube_transcript}`, `tabs_content`
- dialogs: `tab_{get_js_dialog,handle_js_dialog}`
- misc: `tab_{dev_logs,screenshot,bot_detection_report,browser_auth_handoff,
  manual_handoff_request,page_assets_{list,bundle}}`
- webmcp: `webmcp_{list_tools,invoke_tool}`
- browser capability commands: `browser_{viewport_set,viewport_reset,
  visibility_get,visibility_set,management_call,management_get_audit_trail,
  user_{claim_tab,get_tab_context,open_tabs,history},bootstrap_grant,offline,
  side_chat,side_chat_prompt_prefill,tab_context,tab_mentions_invalidated}`

### `executeUnhandledCommand`

`browser_*` capability commands flow through `executeUnhandledCommand` on the
session API: `params` = the command object itself; dispatched by `params.type`
against the capability's command map. Unimplemented types produce
`"<backendName> does not support command \"<type>\"."`

## Versioning

- `getInfo` returns `version` (extension semver) and
  `apiSupportOverrides`/`capabilities` for feature negotiation.
- `nativeHostProtocolVersion` / `appServerProtocolVersion` live in the native
  host manifest (`chrome-native-hosts-v2.json` analog); current value: `2`.

## wayluse implementation

- `packages/browser-extension` — MV3 extension (WXT) speaking this
  protocol. Connects to the native host `com.wayluse.browser` (manifest:
  `com.wayluse.browser.json`), exposes the session API + 94-command surface
  on the browser channel, forwards `onCDPEvent`/`onCDPDetach`/
  `onDownloadChange`/`onPageEvent`/`onBrowserTabMentionsInvalidated`.
  Build: `pnpm build` → load `.output/chrome-mv3` as an unpacked
  extension (`pnpm dev` for WXT dev+HMR). The page overlay for the agent's
  virtual cursor (`images/cursor-chat.png` + springs) is injected on demand
  via `chrome.scripting` — the same `CURSOR_STATE`/`AGENT_CURSOR_ARRIVED`
  protocol as the real extension.
- `packages/browser-extension-client` — native host + client SDK (Rust).
  `src/host.rs` (`wayluse-browser-host` bin) bridges native-
  messaging stdio to a unix socket at
  `${XDG_RUNTIME_DIR:-/tmp}/wayluse-browser/host.sock`; clients connect with
  the same framed JSON-RPC. Transport-local methods answered by the host:
  `wayluseRuntime/hello|status`, `codexRuntime/hello|status`
  (`protocolVersion: 2`). `BrowserExtensionClient` implements the command
  layer (94 commands → session calls), `SessionHandle` carries
  session_id/turn_id.

## Network capture

Use the browser-channel JSON-RPC methods with the numeric tab ID from
`getUserTabs` or `getTabs`.

1. Call `startNetworkCapture` with `{"tabId":123}`.
2. Browse or reload the tab to generate requests.
3. Call `stopNetworkCapture` with the same parameters. Save the RPC result
   object as a `.har` file. It contains the HAR 1.2 `log` object.

Each tab has an independent capture. Captures are held in memory and discarded
when their tab closes or the extension restarts. The HAR includes HTTP(S) requests
visible to the extension, headers, statuses, redirects, and approximate timings.
Requests in progress at stop have `_incomplete: true`. Bodies and cookie and
authorization headers are omitted. URLs, query parameters, and other headers can
still contain sensitive information. `log._droppedEntries` counts entries
excluded by the 1,000-entry and 900 KB limits.

Use `searchNetworkRequests` with `{"tabId":123}` to list request summaries.
Optional filters are `query` (case-insensitive URL substring), `method`
(case-insensitive exact match), and `status` (exact numeric status, including
`0` when no response status is available). Pagination uses `offset` (default
`0`) and `limit` (default `50`, max `100`). Continue at `nextOffset` until it is
`null`. Search reflects the current capture, so results can change while it runs.
Long URLs are shortened in summaries and flagged with `urlTruncated`.

Use `getNetworkRequest` with `{"tabId":123,"id":"<id from search>"}` for the
individual HAR entry, including its complete URL, headers and timings. Each
redirect hop has its own ID, also available as `_id` in the exported HAR.
Both methods work during capture and after stopping it. Starting a new capture
for the same tab replaces the previous one.
