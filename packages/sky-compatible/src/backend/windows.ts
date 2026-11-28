import type { DisplayInfo } from '../types/wayluse/Display.ts'
import type { Toplevel } from '../types/wayluse/Focus.ts'
import type { Popup, Window } from '../types/wayluse/Window.ts'
import type { CommandRunner } from './sys.ts'
import type { WayluseTransport } from './protocol.ts'
import { run, runLines, runOk } from './protocol.ts'

/** One injectable connection/target parsed from `wayluse list`. */
export type ConnInfo = {
  conn: number
  surface: number
  pointer: number
  keyboard: number
  seatv: number
  real_ser: number
  popups: number
  keymap: number
  shotbuf: number
  app_id: string
  title: string
  popupList: Array<Popup>
}

/** One compositor toplevel parsed from `wayluse toplevels`. */
export type ToplevelInfo = {
  id: number
  app_id: string
  title: string
  /** Comma-separated states such as "activated,maximized" (may be ""). */
  state: string
}

/** Internal window record carrying the selector + injection caps. */
export type WindowEntry = {
  window: Window
  conn: number
  surface: number
  sel: string
  pointer: number
  keyboard: number
}

const CONN_FACTOR = 1_000_000

/** Deterministic public window id: `conn * 1_000_000 + surface`. */
export function windowId(conn: number, surface: number): number {
  return conn * CONN_FACTOR + surface
}

export function decodeWindowId(id: number): { conn: number; surface: number } {
  const conn = Math.floor(id / CONN_FACTOR)
  const surface = id - conn * CONN_FACTOR
  return { conn, surface }
}

/** Selector accepted by `find_conn` in wayluse.c. */
export function selectorFor(conn: number, surface: number): string {
  return surface > 0 ? `${conn}:${surface}` : `${conn}`
}

/**
 * Parse one `list` output line. app_id and title are extracted via
 * field markers rather than a naive quote split because window
 * titles can themselves contain double quotes (e.g. HTML pages).
 * Returns null for indented `  popup ...` lines and non-data lines.
 */
export function parseListLine(line: string): ConnInfo | null {
  if (line.startsWith(' ') || line.startsWith('\t')) return null
  const appMark = ' app_id="'
  const appIdx = line.indexOf(appMark)
  if (appIdx < 0) return null
  const titleMark = '" title="'
  const rest = line.slice(appIdx + appMark.length)
  const titleIdx = rest.indexOf(titleMark)
  if (titleIdx < 0) return null
  const app_id = rest.slice(0, titleIdx)
  let title = rest.slice(titleIdx + titleMark.length)
  if (title.endsWith('"')) title = title.slice(0, -1)

  const fields = new Map<string, string>()
  for (const pair of line.slice(0, appIdx).split(' ')) {
    const eq = pair.indexOf('=')
    if (eq > 0) fields.set(pair.slice(0, eq), pair.slice(eq + 1))
  }
  const num = (key: string): number => {
    const value = fields.get(key)
    const n = value === undefined ? NaN : Number.parseInt(value, 10)
    return Number.isFinite(n) ? n : 0
  }
  const conn = num('conn')
  if (conn <= 0) return null
  return {
    conn,
    surface: num('surface'),
    pointer: num('pointer'),
    keyboard: num('keyboard'),
    seatv: num('seatv'),
    real_ser: num('real_ser'),
    popups: num('popups'),
    keymap: num('keymap'),
    shotbuf: num('shotbuf'),
    app_id,
    title,
    popupList: [],
  }
}

/** Parse one indented `  popup surf=<id> parent=<id> <x>,<y> <w>x<h>` line. */
export function parsePopupLine(line: string): Popup | null {
  const m = /^\s+popup surf=(\d+) parent=(\d+) (-?\d+),(-?\d+) (\d+)x(\d+)$/.exec(line)
  if (!m) return null
  return {
    surface: Number.parseInt(m[1]!, 10),
    parent: Number.parseInt(m[2]!, 10),
    x: Number.parseInt(m[3]!, 10),
    y: Number.parseInt(m[4]!, 10),
    width: Number.parseInt(m[5]!, 10),
    height: Number.parseInt(m[6]!, 10),
  }
}

/** Parse the full `list` reply into injectable connection records. */
export function parseListOutput(lines: ReadonlyArray<string>): Array<ConnInfo> {
  const out: Array<ConnInfo> = []
  for (const line of lines) {
    const popup = parsePopupLine(line)
    if (popup) {
      const parent = out[out.length - 1]
      if (parent) parent.popupList.push(popup)
      continue
    }
    const info = parseListLine(line)
    if (info) out.push(info)
  }
  return out
}

/**
 * Parse one `toplevels` line: `id=<n> app_id="..." title="..." state=<csv>`.
 * `state=` may legitimately be empty. Returns null for non-data lines.
 */
export function parseToplevelLine(line: string): ToplevelInfo | null {
  if (line.startsWith(' ') || line.startsWith('\t')) return null
  const m = /^id=(\d+) app_id="/.exec(line)
  if (!m) return null
  const id = Number.parseInt(m[1]!, 10)
  let rest = line.slice(m[0].length)
  const titleMark = '" title="'
  const titleIdx = rest.indexOf(titleMark)
  if (titleIdx < 0) return null
  const app_id = rest.slice(0, titleIdx)
  rest = rest.slice(titleIdx + titleMark.length)
  const stateMark = '" state='
  const stateIdx = rest.lastIndexOf(stateMark)
  if (stateIdx < 0) return null
  const title = rest.slice(0, stateIdx)
  const state = rest.slice(stateIdx + stateMark.length)
  return { id, app_id, title, state }
}

export function parseToplevels(lines: ReadonlyArray<string>): Array<ToplevelInfo> {
  const out: Array<ToplevelInfo> = []
  for (const line of lines) {
    const info = parseToplevelLine(line)
    if (info) out.push(info)
  }
  return out
}

export function isActivated(top: ToplevelInfo): boolean {
  return top.state.split(',').includes('activated')
}

function toplevelMatches(top: ToplevelInfo, conn: ConnInfo): boolean {
  return top.app_id === conn.app_id && top.title === conn.title
}

/** Match a compositor toplevel against a public Window record. */
export function toplevelMatchesWindow(top: ToplevelInfo, window: Window): boolean {
  return top.app_id === window.app && top.title === (window.title ?? '')
}

/** Best-effort geometry from the compositor IPC, matched by app_id+title. */
export type GeoEntry = {
  app_id: string
  title: string
  x: number
  y: number
  width: number
  height: number
  floating: boolean
}

export function parseHyprctlClients(json: string): Array<GeoEntry> {
  const raw = JSON.parse(json) as Array<{
    class?: string
    initialClass?: string
    title?: string
    at?: Array<number>
    size?: Array<number>
    floating?: boolean
  }>
  return raw.map((c) => ({
    app_id: c.class ?? c.initialClass ?? '',
    title: c.title ?? '',
    x: c.at?.[0] ?? 0,
    y: c.at?.[1] ?? 0,
    width: c.size?.[0] ?? 0,
    height: c.size?.[1] ?? 0,
    floating: c.floating === true,
  }))
}

export function parseSwayTree(json: string): Array<GeoEntry> {
  const root = JSON.parse(json) as {
    app_id?: string | null
    name?: string | null
    type?: string
    window_properties?: { class?: string; title?: string }
    rect?: { x?: number; y?: number; width?: number; height?: number }
    nodes?: Array<unknown>
    floating_nodes?: Array<unknown>
  }
  const out: Array<GeoEntry> = []
  const walk = (node: typeof root, floating: boolean) => {
    const isWindow = node.type === 'con' || node.type === 'floating_con'
    const app_id = node.app_id ?? node.window_properties?.class ?? ''
    const title = node.name ?? node.window_properties?.title ?? ''
    if (isWindow && (app_id !== '' || title !== '')) {
      out.push({
        app_id,
        title,
        x: node.rect?.x ?? 0,
        y: node.rect?.y ?? 0,
        width: node.rect?.width ?? 0,
        height: node.rect?.height ?? 0,
        floating: floating || node.type === 'floating_con',
      })
    }
    for (const child of node.nodes ?? []) walk(child as typeof root, floating)
    for (const child of node.floating_nodes ?? []) walk(child as typeof root, true)
  }
  walk(root, false)
  return out
}

export type Deps = {
  transport: WayluseTransport
  runner: CommandRunner
  env: NodeJS.ProcessEnv
}

async function queryCompositorGeometry(deps: Deps): Promise<Array<GeoEntry>> {
  const env = deps.env
  const out: Array<GeoEntry> = []
  if (env.HYPRLAND_INSTANCE_SIGNATURE) {
    try {
      const res = await deps.runner('hyprctl', ['-j', 'clients'])
      if (res.code === 0) {
        out.push(...parseHyprctlClients(Buffer.from(res.stdout).toString('utf8')))
      }
    } catch {
      /* non-fatal */
    }
  }
  if (env.SWAYSOCK) {
    try {
      const res = await deps.runner('swaymsg', ['-t', 'get_tree'])
      if (res.code === 0) {
        out.push(...parseSwayTree(Buffer.from(res.stdout).toString('utf8')))
      }
    } catch {
      /* non-fatal */
    }
  }
  return out
}

function findGeometry(geo: ReadonlyArray<GeoEntry>, conn: ConnInfo): GeoEntry | undefined {
  const exact = geo.filter((g) => g.app_id === conn.app_id && g.title === conn.title)
  if (exact.length > 0) return exact[0]
  const byApp = geo.filter((g) => g.app_id === conn.app_id && g.app_id !== '')
  if (byApp.length === 1) return byApp[0]
  return undefined
}

/** List injectable windows with internal targeting metadata. */
export async function listWindowEntries(deps: Deps): Promise<Array<WindowEntry>> {
  const conns = parseListOutput(await runLines(deps.transport, 'list'))
  const filtered = conns.filter((c) => !(c.surface === 0 && c.app_id === '' && c.title === ''))

  let toplevels: Array<ToplevelInfo> = []
  try {
    toplevels = parseToplevels(await runLines(deps.transport, 'toplevels'))
  } catch {
    /* compositor without zwlr_foreign_toplevel_manager_v1 */
  }

  const geo = await queryCompositorGeometry(deps)

  return filtered.map((c) => {
    const g = findGeometry(geo, c)
    const focused = toplevels.some((t) => toplevelMatches(t, c) && isActivated(t))
    const window: Window = {
      id: windowId(c.conn, c.surface),
      app: c.app_id,
      ...(c.title !== '' ? { title: c.title } : {}),
      width: g?.width ?? 0,
      height: g?.height ?? 0,
      focused,
      window_type: g?.floating ? 'floating' : 'normal',
      modal: false,
      conn: c.conn,
      surface: c.surface,
      ...(c.popupList.length > 0 ? { popups: c.popupList } : {}),
    }
    return {
      window,
      conn: c.conn,
      surface: c.surface,
      sel: selectorFor(c.conn, c.surface),
      pointer: c.pointer,
      keyboard: c.keyboard,
    }
  })
}

export async function listWindows(deps: Deps): Promise<Array<Window>> {
  return (await listWindowEntries(deps)).map((e) => e.window)
}

/** Selector for an explicit target window; never triggers activation. */
export function selectorForWindow(window: Window): string {
  const { conn, surface } = decodeWindowId(window.id)
  return selectorFor(conn, surface)
}

export type ResolvedTarget = {
  sel: string
  conn: number
  entry?: WindowEntry
}

function isInjectable(entry: WindowEntry, kind: 'pointer' | 'keyboard'): boolean {
  if (entry.surface === 0) return false
  return kind === 'pointer' ? entry.pointer !== 0 : entry.keyboard !== 0
}

/**
 * Resolve which wayluse selector input should go to.
 *
 * - An explicit `window` maps to its `${conn}:${surface}` selector.
 *   Targeted input must NEVER activate the window, so `wayluse focus`
 *   is never invoked on this path.
 * - Implicit input resolves to the focused injectable window or the sole
 *   injectable window.
 */
export async function resolveTarget(
  deps: Deps,
  options: {
    window?: Window
    kind: 'pointer' | 'keyboard'
  },
): Promise<ResolvedTarget> {
  const { window, kind } = options
  if (window) {
    const { conn, surface } = decodeWindowId(window.id)
    return {
      sel: selectorFor(conn, surface),
      conn,
    }
  }

  const entries = await listWindowEntries(deps)
  const injectable = entries.filter((e) => isInjectable(e, kind))
  if (injectable.length === 0) {
    throw new Error('no injectable window available through wayluse')
  }

  let target = injectable.find((e) => e.window.focused)
  target ??= injectable.length === 1 ? injectable[0] : undefined
  if (!target) {
    throw new Error('no focused injectable window; pass an explicit window to target input')
  }
  return {
    sel: target.sel,
    conn: target.conn,
    entry: target,
  }
}

/** List compositor toplevels; empty when the protocol is unavailable. */
export async function listToplevels(deps: Deps): Promise<Array<ToplevelInfo>> {
  return parseToplevels(await runLines(deps.transport, 'toplevels'))
}

/** Activate a toplevel by wayluse `focus <id>`. */
export async function activateToplevel(deps: Deps, toplevelId: number): Promise<void> {
  await runOk(deps.transport, `focus ${toplevelId}`)
}

/** Query the currently activated compositor toplevel (`wayluse focus`), or null. */
export async function queryFocusedToplevel(deps: Deps): Promise<Toplevel | null> {
  const reply = (await run(deps.transport, 'focus')).trim()
  if (reply === 'focus none' || reply === '') return null
  const parsed = parseToplevelLine(reply)
  if (!parsed) {
    throw new Error(`unexpected wayluse reply to focus: ${reply}`)
  }
  const states = parsed.state
    .split(',')
    .map((s) => s.trim())
    .filter(Boolean)
  return {
    id: parsed.id,
    app: parsed.app_id,
    ...(parsed.title !== '' ? { title: parsed.title } : {}),
    states,
  }
}

/** Return real compositor focus to the previously focused window (`wayluse focus back`). */
export async function restoreFocus(deps: Deps): Promise<void> {
  await runOk(deps.transport, 'focus back')
}

/** Parse `wayluse display` -> wayland / managed-X11 / D-Bus proxy endpoints. */
export async function queryDisplays(deps: Deps): Promise<DisplayInfo> {
  const reply = await run(deps.transport, 'display')
  const wayland = /\bwayland=(\S+)/.exec(reply)?.[1]
  const x11Raw = /\bx11=(\S+)/.exec(reply)?.[1]
  const dbusRaw = /\bdbus=(\S+)/.exec(reply)?.[1]
  if (!wayland) {
    throw new Error(`unexpected wayluse display reply: ${reply.trim()}`)
  }
  return {
    wayland,
    x11: x11Raw && x11Raw !== 'none' ? x11Raw : null,
    dbus: dbusRaw && dbusRaw !== 'none' ? dbusRaw : null,
  }
}
