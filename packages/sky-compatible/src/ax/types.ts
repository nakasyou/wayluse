export type AxState =
  | 'checked'
  | 'defunct'
  | 'editable'
  | 'enabled'
  | 'expanded'
  | 'focusable'
  | 'focused'
  | 'selected'
  | 'sensitive'
  | 'showing'
  | 'visible'
  | 'indeterminate'
  | 'checkable'
  | 'disabled'
  | 'required'
  | 'readonly'
  | 'protected'
  | 'blocking'

export interface AxBounds {
  x: number
  y: number
  width: number
  height: number
}

export interface UnifiedAxNode {
  ref?: string
  role: string
  name?: string
  value?: string
  description?: string
  level?: number
  bounds?: AxBounds
  states?: AxState[]
  actions?: string[]
  subsurface?: string
  frameId?: string
  backendDOMNodeId?: number
  nativeId?: string
  children?: UnifiedAxNode[]
  omitted_children?: number
  diff?: 'added' | 'changed'
}

export type SurfaceKind = 'window' | 'tab' | 'webview'
export type SurfaceBackend = 'cdp' | 'extension' | 'at_spi' | 'wayluse_fallback'

export interface SurfaceInfo {
  id: string
  kind: SurfaceKind
  backend: SurfaceBackend
  title: string
  app?: string
  url?: string
  viewport: { width: number; height: number }
  epoch: string
}

export interface SnapshotEnvelope {
  ok: true
  surface: SurfaceInfo
  snapshot_id: string
  diff_from?: string
  modals: UnifiedAxNode[]
  tree: UnifiedAxNode
  screenshot?: { path?: string; dataBase64?: string; annotated: boolean }
  to_string(): string
}

export interface SnapshotOptions {
  interactive?: boolean
  compact?: boolean
  skeleton?: boolean | number
  root?: string
  query?: string
  diff?: boolean
  screenshot?: boolean | { annotate?: boolean; fullPage?: boolean; path?: string }
  disableDiffing?: boolean
  deep?: boolean
}

export type AxTarget =
  | string
  | number
  | [x: number, y: number]
  | { role: string; name?: string | RegExp; exact?: boolean }

export interface ActionResult {
  ok: true
  settled: boolean
  backend_used: 'ax_semantic' | 'cdp_input' | 'wayluse_pointer' | 'js_dialog'
  modal?: UnifiedAxNode
}

export type AxErrorCode =
  | 'STALE_REF'
  | 'STALE_EPOCH'
  | 'AMBIGUOUS_TARGET'
  | 'NOT_ACTIONABLE'
  | 'INTERRUPTED_BY_MODAL'
  | 'UNSUPPORTED_SEMANTIC_ACTION'
  | 'BACKGROUND_UNAVAILABLE'
  | 'SURFACE_NOT_FOUND'
  | 'INVALID_ARGS'

export class AxError extends Error {
  readonly code: AxErrorCode
  readonly retryable: boolean
  readonly action_may_have_fired: boolean

  constructor(
    code: AxErrorCode,
    message: string,
    opts: { retryable?: boolean; action_may_have_fired?: boolean; cause?: unknown } = {},
  ) {
    super(message, opts.cause !== undefined ? { cause: opts.cause } : undefined)
    this.name = 'AxError'
    this.code = code
    this.retryable = opts.retryable ?? false
    this.action_may_have_fired = opts.action_may_have_fired ?? false
  }
}

export interface AxScope {
  readonly surfaceId: string
  snapshot(opts?: SnapshotOptions): Promise<SnapshotEnvelope>
  click(
    target: AxTarget,
    opts?: {
      button?: 'left' | 'right' | 'middle'
      count?: number
      key?: string
      durationMs?: number
      pointerId?: number
    },
  ): Promise<ActionResult>
  fill(target: AxTarget, value: string): Promise<ActionResult>
  type(target: AxTarget | null, text: string): Promise<ActionResult>
  paste(
    target: AxTarget | null,
    text: string,
    opts?: { format?: 'text' | 'html' | 'md' },
  ): Promise<ActionResult>
  press(target: AxTarget | null, key: string, opts?: { durationMs?: number }): Promise<ActionResult>
  scroll(
    target: AxTarget | null,
    direction: 'up' | 'down' | 'left' | 'right',
    opts?: { pages?: number; px?: number },
  ): Promise<ActionResult>
  select(target: AxTarget, value: string | string[]): Promise<ActionResult>
  selectText(
    target: AxTarget,
    text: string,
    opts?: { prefix?: string; suffix?: string; mode?: 'text' | 'cursor_before' | 'cursor_after' },
  ): Promise<ActionResult>
  drag(from: AxTarget, to: AxTarget): Promise<ActionResult>
  action(target: AxTarget, actionName: string): Promise<ActionResult>
}

export interface NetworkRequestSummary {
  id: string
  url: string
  urlTruncated?: boolean
  method: string
  status: number
  startedDateTime: string
  time: number
  incomplete?: boolean
}

export interface NetworkSearchOptions {
  query?: string
  method?: string
  status?: number
  offset?: number
  limit?: number
}

export interface NetworkSearchResult {
  requests: NetworkRequestSummary[]
  total: number
  nextOffset: number | null
  recording: boolean
  droppedEntries: number
}

export interface NetworkHarLog {
  version: string
  creator: { name: string; version: string }
  entries: Array<Record<string, unknown>>
  _droppedEntries?: number
}

export interface NetworkStopResult {
  log: NetworkHarLog
}

export interface ConsoleLogEntry {
  level: string
  source?: 'console' | 'log' | 'exception'
  text: string
  timestamp: number
  url?: string
  lineNumber?: number
  stackTrace?: string
}

export interface ConsoleLogsOptions {
  filter?: string
  levels?: string[]
  limit?: number
  clear?: boolean
}

export interface ConsoleLogsResult {
  logs: ConsoleLogEntry[]
  total?: number
  cleared?: boolean
}
