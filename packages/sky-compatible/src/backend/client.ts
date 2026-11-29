import type * as Wayluse from '../types/wayluse/index.ts'
import type * as FullDesktop from '../types/full-desktop/index.ts'
import { mkdtemp } from 'node:fs/promises'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import type { MouseButton } from '../types/MouseButton.ts'
import type { Point } from '../types/Point.ts'
import type { FullDesktopComputerUseClient } from '../types/full-desktop/FullDesktopComputerUseClient.ts'
import type { Screenshot } from '../types/full-desktop/Screenshot.ts'
import type { Window } from '../types/full-desktop/Window.ts'
import type { WayluseComputerUseClient } from '../types/wayluse/WayluseComputerUseClient.ts'
import type { DisplayInfo } from '../types/wayluse/Display.ts'
import type { Toplevel } from '../types/wayluse/Focus.ts'
import type { CreatePointerInput, VirtualPointer } from '../types/wayluse/Pointer.ts'
import type { FilePickerEntry } from '../types/wayluse/FilePicker.ts'
import type { Window as WayluseWindow } from '../types/wayluse/Window.ts'
import type { SkyCompatibleOptions } from '../options.ts'
import { ActionSettler } from './action-settler.ts'
import {
  filterAxTree,
  unifiedNodeToAccessibilityNode,
  windowAxTree,
  type DaemonUnifiedNode,
} from './accessibility.ts'
import { startRecording, stopRecording, type ActiveRecording } from './audio.ts'
import { ClipboardStore, wlCopy, wlPaste } from './clipboard.ts'
import { launchApp, listApps } from './desktop-apps.ts'
import { collectScreenPngs, pngToJpeg } from './image.ts'
import { chordKey, parseKeyChord } from './keysym.ts'
import { WayluseClient, runLines, runOk, type WayluseTransport } from './protocol.ts'
import { defaultRunner, defaultSpawn, type CommandRunner, type SpawnFn } from './sys.ts'
import {
  clearFilePickerQueue,
  createPointer,
  deletePointer,
  hidePointer,
  listFilePickerQueue,
  listPointers,
  queueFilePicker,
} from './wayluse-extras.ts'
import {
  activateToplevel,
  listToplevels,
  listWindowEntries,
  parseListOutput,
  queryDisplays,
  queryFocusedToplevel,
  resolveTarget,
  restoreFocus,
  selectorForWindow,
  toplevelMatchesWindow,
  windowId,
  type Deps,
  type ResolvedTarget,
} from './windows.ts'

/** evdev keycodes used for characters `type` cannot deliver. */
const KEY_SPACE = 57
const KEY_TAB = 15
const KEY_ENTER = 28
const KEY_LEFTCTRL = 29
const KEY_C = 46
const KEY_V = 47

export const ELEMENT_ACTION_ERROR =
  'element actions require AT-SPI; wayluse fallback nodes are observation-only'

/** Collaborators behind one FullDesktopComputerUseClient instance. */
export type ClientDeps = {
  transport: WayluseTransport
  runner: CommandRunner
  spawn: SpawnFn
  env: NodeJS.ProcessEnv
  settler: ActionSettler
  pointerId?: number
  tmpDir: string
  desktopAppDirs?: Array<string>
  enableAudio: boolean
}

function sleep(ms: number): Promise<void> {
  return new Promise((resolve) => setTimeout(resolve, ms))
}

function normalizeButton(button: MouseButton | undefined): 'left' | 'right' | 'middle' {
  if (button === undefined || button === 'left' || button === 'l') {
    return 'left'
  }
  if (button === 'right' || button === 'r') return 'right'
  if (button === 'middle' || button === 'm') return 'middle'
  throw new Error(`invalid mouse_button ${JSON.stringify(button)}`)
}

function requireFinite(name: string, value: number): void {
  if (typeof value !== 'number' || !Number.isFinite(value)) {
    throw new Error(`${name} must be a finite number`)
  }
}

function requireInt(name: string, value: number): void {
  requireFinite(name, value)
  if (!Number.isInteger(value)) {
    throw new Error(`${name} must be an integer`)
  }
}

/** Characters `wayluse type` can inject through cp_keycode. */
function isTypeable(ch: string): boolean {
  if (ch === '\t') return true
  if (ch.length !== 1) return false
  const code = ch.charCodeAt(0)
  return code >= 0x20 && code <= 0x7e
}

/**
 * Build a `target: "linux"` client over an explicit dependency set.
 * `createClient()` fills these with real transports/runners; tests
 * inject fakes for the transport, runner, and spawner.
 */
export function buildClient(deps: ClientDeps): FullDesktopComputerUseClient {
  const { transport, runner } = deps
  const settler = deps.settler
  const winDeps: Deps = {
    transport,
    runner,
    env: deps.env,
  }
  const clipboard = new ClipboardStore()
  /** Last injected pointer position per conn, in target-window coords. */
  const pointerPos = new Map<number, { x: number; y: number }>()
  /** Held keyboard chords per selector, in press order. */
  const holds = new Map<string, Array<Array<number>>>()
  let recording: ActiveRecording | undefined

  const pointerSuffix = (override?: number): string => {
    const id = override ?? deps.pointerId
    if (id === undefined) return ''
    if (!Number.isInteger(id) || id < 0 || id > 7) {
      throw new Error('pointer_id must be an integer between 0 and 7')
    }
    return ` --pointer ${id}`
  }

  function pointerOverride(input: unknown): number | undefined {
    if (typeof input !== 'object' || input === null) return undefined
    const value = (input as { pointer_id?: unknown }).pointer_id
    return value === undefined ? undefined : (value as number)
  }

  const send = (line: string): Promise<string> => runOk(transport, line)

  async function pressCodes(sel: string, codes: ReadonlyArray<number>) {
    for (const code of codes) await send(`press ${sel} ${code}`)
  }

  async function releaseCodes(sel: string, codes: ReadonlyArray<number>) {
    for (const code of [...codes].reverse()) {
      await send(`release ${sel} ${code}`)
    }
  }

  /**
   * Type ASCII text into `sel`, splitting around characters that the
   * daemon's `type` command cannot deliver: leading spaces/tabs are
   * stripped server-side so they are sent as `key` events, and
   * line breaks are sent as `key 28` (Return).
   * Returns the number of characters actually injected.
   */
  async function typeInto(sel: string, text: string): Promise<number> {
    let sent = 0
    let chunk = ''
    const flush = async (): Promise<void> => {
      let i = 0
      while (i < chunk.length && (chunk[i] === ' ' || chunk[i] === '\t')) {
        await send(`key ${sel} ${chunk[i] === ' ' ? KEY_SPACE : KEY_TAB}`)
        sent += 1
        i += 1
      }
      const rest = chunk.slice(i)
      chunk = ''
      if (rest === '') return
      await send(`type ${sel} ${rest}`)
      sent += rest.length
    }
    for (const ch of text) {
      if (ch === '\n' || ch === '\r') {
        await flush()
        await send(`key ${sel} ${KEY_ENTER}`)
        sent += 1
      } else if (isTypeable(ch)) {
        chunk += ch
      }
    }
    await flush()
    return sent
  }

  function requireWindow(window: Window | undefined): asserts window is Window {
    if (!window || typeof window.id !== 'number') {
      throw new Error('window is required')
    }
  }

  function keyChord(key: string | undefined): Array<number> | undefined {
    return key === undefined ? undefined : parseKeyChord(key)
  }

  /** Wrap an action in an optional held key chord with finally-release. */
  async function withHeldKey<T>(
    sel: string,
    codes: Array<number> | undefined,
    fn: () => Promise<T>,
  ): Promise<T> {
    if (!codes || codes.length === 0) return fn()
    await pressCodes(sel, codes)
    try {
      return await fn()
    } finally {
      await releaseCodes(sel, codes)
    }
  }

  function rememberPos(target: ResolvedTarget, x: number, y: number): void {
    pointerPos.set(target.conn, { x, y })
  }

  async function listWindowsMethod(): FullDesktop.ListWindows.Return {
    return (await listWindowEntries(winDeps)).map((e) => e.window)
  }

  async function activateWindowMethod(
    input: FullDesktop.ActivateWindow.Input,
  ): FullDesktop.ActivateWindow.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with window is required')
    }
    requireWindow(input.window)
    const conns = parseListOutput(await runLines(transport, 'list'))
    if (!conns.some((c) => windowId(c.conn, c.surface) === input.window.id)) {
      throw new Error(`window ${input.window.id} is no longer open`)
    }
    let toplevels
    try {
      toplevels = await listToplevels(winDeps)
    } catch (err) {
      throw new Error(
        `cannot activate window without compositor toplevel support: ${(err as Error).message}`,
      )
    }
    const top = toplevels.find((t) => toplevelMatchesWindow(t, input.window))
    if (!top) {
      throw new Error(`window ${input.window.id} has no compositor toplevel to activate`)
    }
    await activateToplevel(winDeps, top.id)
    settler.defer()
  }

  async function getWindowStateMethod(
    input: FullDesktop.GetWindowState.Input,
  ): FullDesktop.GetWindowState.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with window is required')
    }
    requireWindow(input.window)
    await settler.wait()
    const entry = (await listWindowEntries(winDeps)).find((e) => e.window.id === input.window.id)
    if (!entry) {
      throw new Error(`window ${input.window.id} is no longer open`)
    }
    let window = entry.window
    const screenshots: Array<Screenshot> = []
    if (input.include_screenshot !== false) {
      const dir = await mkdtemp(join(deps.tmpDir, 'sky-win-'))
      const png = join(dir, `win-${window.id}.png`)
      const tail = await send(`shot ${entry.sel} ${png}`)
      const dims = /^(\d+)x(\d+)$/.exec(tail)
      if (dims && (window.width === 0 || window.height === 0)) {
        window = {
          ...window,
          width: Number.parseInt(dims[1]!, 10),
          height: Number.parseInt(dims[2]!, 10),
        }
      }
      screenshots.push(await pngToJpeg(runner, png))
    }
    if (typeof transport.request === 'function') {
      try {
        const res = await transport.request<{
          envelope?: {
            surface?: { backend?: string }
            tree?: DaemonUnifiedNode
          }
        }>('ax/snapshot', {
          surface: `win:${window.id}`,
          compact: false,
          ...(input.query !== undefined ? { query: input.query } : {}),
          ...(input.deep ? { deep: true } : {}),
        })
        if (res?.envelope?.surface?.backend === 'at_spi' && res.envelope.tree) {
          let axTree = unifiedNodeToAccessibilityNode(res.envelope.tree)
          if (input.query !== undefined) {
            axTree = filterAxTree(axTree, input.query)
          }
          return {
            window,
            ax_tree: axTree,
            ax_tree_source: 'at_spi',
            screenshots,
          }
        }
      } catch {
        // Fall through to condensed window-only tree when daemon AT-SPI is unavailable.
      }
    }
    let axTree = windowAxTree(window, entry.sel)
    if (input.query !== undefined) {
      axTree = filterAxTree(axTree, input.query)
    }
    return {
      window,
      ax_tree: axTree,
      ax_tree_source: 'x11',
      screenshots,
    }
  }

  async function getScreenshotMethod(): FullDesktop.GetScreenshot.Return {
    await settler.wait()
    const dir = await mkdtemp(join(deps.tmpDir, 'sky-screen-'))
    await send(`screen ${join(dir, 'screen.png')}`)
    const pngs = await collectScreenPngs(dir, 'screen')
    const out: Array<Screenshot> = []
    for (const png of pngs) out.push(await pngToJpeg(runner, png))
    return out
  }

  async function clickMethod(input: FullDesktop.Click.Input): FullDesktop.Click.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input is required')
    }
    requireWindow(input.window)
    if ((input.x === undefined) !== (input.y === undefined)) {
      throw new Error('x and y must be provided together')
    }
    const button = normalizeButton(input.mouse_button)
    const count = input.click_count ?? 1
    requireInt('click_count', count)
    if (count < 1) throw new Error('click_count must be at least 1')
    if (input.element_id !== undefined && (input.x === undefined || input.y === undefined)) {
      if (typeof transport.request === 'function') {
        if (typeof input.element_id !== 'string' || input.element_id === '') {
          throw new Error('element_id must be a non-empty string')
        }
        await settler.wait()
        await transport.request('ax/click', {
          surface: `win:${input.window.id}`,
          target: input.element_id,
          button,
          count,
        })
        settler.defer()
        return
      }
      throw new Error('element actions require AT-SPI; specify x and y coordinates')
    }
    if (input.x === undefined || input.y === undefined) {
      throw new Error('window click requires x and y coordinates')
    }
    if (input.duration !== undefined) {
      requireFinite('duration', input.duration)
      if (input.duration < 0) {
        throw new Error('duration must be non-negative')
      }
    }
    if (input.x !== undefined) requireFinite('x', input.x)
    if (input.y !== undefined) requireFinite('y', input.y)
    const codes = keyChord(input.key)
    const suffix = pointerSuffix(pointerOverride(input))
    await settler.wait()
    const target = await resolveTarget(winDeps, { window: input.window, kind: 'pointer' })
    const { x, y } = input
    await withHeldKey(target.sel, codes, async () => {
      if (input.duration !== undefined && input.duration > 0) {
        for (let i = 0; i < count; i++) {
          await send(`down ${target.sel} ${x} ${y} ${button}${suffix}`)
          await sleep(input.duration!)
          await send(`up ${target.sel} ${x} ${y} ${button}${suffix}`)
        }
      } else if (count === 2 && button === 'left') {
        await send(`doubleclick ${target.sel} ${x} ${y} left${suffix}`)
      } else {
        for (let i = 0; i < count; i++) {
          await send(`click ${target.sel} ${x} ${y} ${button}${suffix}`)
        }
      }
    })
    rememberPos(target, x, y)
    settler.defer()
  }

  async function moveMethod(input: FullDesktop.Move.Input): FullDesktop.Move.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with x and y is required')
    }
    requireWindow(input.window)
    requireFinite('x', input.x)
    requireFinite('y', input.y)
    const codes = keyChord(input.key)
    const suffix = pointerSuffix(pointerOverride(input))
    await settler.wait()
    const target = await resolveTarget(winDeps, { window: input.window, kind: 'pointer' })
    const { x, y } = input
    await withHeldKey(target.sel, codes, () => send(`move ${target.sel} ${x} ${y}${suffix}`))
    rememberPos(target, x, y)
    settler.defer()
  }

  async function moveRelativeMethod(
    input: FullDesktop.MoveRelative.Input,
  ): FullDesktop.MoveRelative.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with dx and dy is required')
    }
    requireInt('dx', input.dx)
    requireInt('dy', input.dy)
    if (input.dx < -32768 || input.dx > 32767) {
      throw new Error('dx must be between -32768 and 32767')
    }
    if (input.dy < -32768 || input.dy > 32767) {
      throw new Error('dy must be between -32768 and 32767')
    }
    const codes = keyChord(input.key)
    const suffix = pointerSuffix(pointerOverride(input))
    await settler.wait()
    const target = await resolveTarget(winDeps, {
      ...(input.window ? { window: input.window } : {}),
      kind: 'pointer',
    })
    const win = target.entry?.window
    const last = pointerPos.get(target.conn) ?? {
      x: win && win.width > 0 ? Math.round(win.width / 2) : 0,
      y: win && win.height > 0 ? Math.round(win.height / 2) : 0,
    }
    const x = Math.round(last.x + input.dx)
    const y = Math.round(last.y + input.dy)
    await withHeldKey(target.sel, codes, () => send(`move ${target.sel} ${x} ${y}${suffix}`))
    rememberPos(target, x, y)
    settler.defer()
  }

  async function dragMethod(input: FullDesktop.Drag.Input): FullDesktop.Drag.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with path is required')
    }
    requireWindow(input.window)
    if (!Array.isArray(input.path) || input.path.length < 2) {
      throw new Error('drag path requires at least two points')
    }
    for (const point of input.path) {
      requireFinite('path x', point?.x)
      requireFinite('path y', point?.y)
    }
    const codes = keyChord(input.key)
    const suffix = pointerSuffix(pointerOverride(input))
    await settler.wait()
    const first = input.path[0]!
    const last = input.path[input.path.length - 1]!
    const target = await resolveTarget(winDeps, { window: input.window, kind: 'pointer' })
    await withHeldKey(target.sel, codes, async () => {
      await send(`down ${target.sel} ${first.x} ${first.y} left${suffix}`)
      for (const point of input.path.slice(1, -1)) {
        await send(`move ${target.sel} ${point.x} ${point.y}${suffix}`)
      }
      await send(`up ${target.sel} ${last.x} ${last.y} left${suffix}`)
      rememberPos(target, last.x, last.y)
    })
    settler.defer()
  }

  function dragHandleMethod(
    handleInput: FullDesktop.DragHandle.Input,
  ): FullDesktop.DragHandle.Return {
    type State = 'idle' | 'dragging' | 'ended'
    let state: State = 'idle'
    let target: ResolvedTarget | undefined
    let last: { x: number; y: number } = { x: 0, y: 0 }
    requireWindow(handleInput?.window)
    const suffix = pointerSuffix(handleInput.pointer_id)
    const requireState = (wanted: State): void => {
      if (state === wanted) return
      if (state === 'ended') throw new Error('drag already ended')
      if (wanted === 'dragging' && state === 'idle') {
        throw new Error('drag has not started')
      }
      throw new Error('drag already started')
    }
    return {
      async start(point: Point): Promise<void> {
        requireState('idle')
        requireFinite('x', point?.x)
        requireFinite('y', point?.y)
        await settler.wait()
        target = await resolveTarget(winDeps, {
          window: handleInput.window,
          kind: 'pointer',
        })
        last = { x: point.x, y: point.y }
        await send(`down ${target.sel} ${last.x} ${last.y} left${suffix}`)
        state = 'dragging'
        rememberPos(target, last.x, last.y)
        settler.defer()
      },
      async move_to(point: Point): Promise<void> {
        requireState('dragging')
        requireFinite('x', point?.x)
        requireFinite('y', point?.y)
        await settler.wait()
        last = { x: point.x, y: point.y }
        await send(`move ${target!.sel} ${last.x} ${last.y}${suffix}`)
        rememberPos(target!, last.x, last.y)
        settler.defer()
      },
      async end(): Promise<void> {
        requireState('dragging')
        await settler.wait()
        await send(`up ${target!.sel} ${last.x} ${last.y} left${suffix}`)
        state = 'ended'
        settler.defer()
      },
    }
  }

  async function scrollMethod(input: FullDesktop.Scroll.Input): FullDesktop.Scroll.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with direction is required')
    }
    requireWindow(input.window)
    if ((input.x === undefined) !== (input.y === undefined)) {
      throw new Error('x and y must be provided together')
    }
    const pixels = input.pixels ?? 300
    requireFinite('pixels', pixels)
    if (pixels === 0) throw new Error('pixels must be non-zero')
    const magnitude = Math.abs(pixels)
    let dx = 0
    let dy = 0
    let normalizedDirection: 'up' | 'down' | 'left' | 'right'
    switch (input.direction) {
      case 'up':
      case 'u':
        dy = -magnitude
        normalizedDirection = 'up'
        break
      case 'down':
      case 'd':
        dy = magnitude
        normalizedDirection = 'down'
        break
      case 'left':
      case 'l':
        dx = -magnitude
        normalizedDirection = 'left'
        break
      case 'right':
      case 'r':
        dx = magnitude
        normalizedDirection = 'right'
        break
      default:
        throw new Error(`invalid direction ${JSON.stringify(input.direction)}`)
    }
    if (input.element_id !== undefined && (input.x === undefined || input.y === undefined)) {
      if (typeof transport.request === 'function') {
        if (typeof input.element_id !== 'string' || input.element_id === '') {
          throw new Error('element_id must be a non-empty string')
        }
        await settler.wait()
        await transport.request('ax/scroll', {
          surface: `win:${input.window.id}`,
          target: input.element_id,
          direction: normalizedDirection,
          px: magnitude,
        })
        settler.defer()
        return
      }
      throw new Error('element actions require AT-SPI; specify x and y coordinates')
    }
    const codes = keyChord(input.key)
    const suffix = pointerSuffix(pointerOverride(input))
    await settler.wait()
    const target = await resolveTarget(winDeps, { window: input.window, kind: 'pointer' })
    const last = pointerPos.get(target.conn)
    const x = input.x ?? Math.round(last?.x ?? 0)
    const y = input.y ?? Math.round(last?.y ?? 0)
    await withHeldKey(target.sel, codes, () =>
      send(`scroll ${target.sel} ${x} ${y} ${dx} ${dy}${suffix}`),
    )
    rememberPos(target, x, y)
    settler.defer()
  }

  async function pressKeyMethod(input: FullDesktop.PressKey.Input): FullDesktop.PressKey.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with key is required')
    }
    const codes = parseKeyChord(input.key)
    if (input.duration !== undefined) {
      requireFinite('duration', input.duration)
      if (input.duration < 0) {
        throw new Error('duration must be non-negative')
      }
    }
    await settler.wait()
    const target = await resolveTarget(winDeps, {
      ...(input.window ? { window: input.window } : {}),
      kind: 'keyboard',
    })
    await pressCodes(target.sel, codes)
    try {
      if (input.duration !== undefined && input.duration > 0) {
        await sleep(input.duration)
      }
    } finally {
      await releaseCodes(target.sel, codes)
    }
    settler.defer()
  }

  async function keyDownMethod(input: FullDesktop.KeyDown.Input): FullDesktop.KeyDown.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with key is required')
    }
    const codes = parseKeyChord(input.key)
    await settler.wait()
    const target = await resolveTarget(winDeps, {
      ...(input.window ? { window: input.window } : {}),
      kind: 'keyboard',
    })
    const sel = target.sel
    const held = holds.get(sel) ?? []
    const signature = chordKey(codes)
    if (held.some((chord) => chordKey(chord) === signature)) {
      return // repeated hold for the same target is a no-op
    }
    const pressed = new Map<number, number>()
    for (const chord of held) {
      for (const code of chord) {
        pressed.set(code, (pressed.get(code) ?? 0) + 1)
      }
    }
    for (const code of codes) {
      if ((pressed.get(code) ?? 0) === 0) {
        await send(`press ${sel} ${code}`)
      }
      pressed.set(code, (pressed.get(code) ?? 0) + 1)
    }
    held.push([...codes])
    holds.set(sel, held)
    settler.defer()
  }

  async function keyUpMethod(input: FullDesktop.KeyUp.Input): FullDesktop.KeyUp.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with key is required')
    }
    const codes = parseKeyChord(input.key)
    await settler.wait()
    const target = await resolveTarget(winDeps, {
      ...(input.window ? { window: input.window } : {}),
      kind: 'keyboard',
    })
    const sel = target.sel
    const held = holds.get(sel)
    if (!held) return // absent hold is a no-op
    const signature = chordKey(codes)
    const index = held.findIndex((chord) => chordKey(chord) === signature)
    if (index < 0) return
    held.splice(index, 1)
    const stillHeld = new Map<number, number>()
    for (const chord of held) {
      for (const code of chord) {
        stillHeld.set(code, (stillHeld.get(code) ?? 0) + 1)
      }
    }
    const released = new Map<number, number>()
    for (const code of [...codes].reverse()) {
      const inChord = codes.filter((c) => c === code).length
      const needed = stillHeld.get(code) ?? 0
      const toRelease = Math.max(0, inChord - needed)
      const done = released.get(code) ?? 0
      if (done < toRelease) {
        await send(`release ${sel} ${code}`)
        released.set(code, done + 1)
      }
    }
    settler.defer()
  }

  async function typeCharactersMethod(
    input: FullDesktop.TypeCharacters.Input,
  ): FullDesktop.TypeCharacters.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with window and text is required')
    }
    requireWindow(input.window)
    if (typeof input.text !== 'string') {
      throw new Error('text must be a string')
    }
    if (input.text === '') return 0
    await settler.wait()
    const sel = selectorForWindow(input.window)
    const sent = await typeInto(sel, input.text)
    settler.defer()
    return sent
  }

  async function typeTextMethod(input: FullDesktop.TypeText.Input): FullDesktop.TypeText.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with text is required')
    }
    if (typeof input.text !== 'string') {
      throw new Error('text must be a string')
    }
    if (input.text === '') return
    if (input.element_id !== undefined) {
      if (typeof transport.request === 'function') {
        if (typeof input.element_id !== 'string' || input.element_id === '') {
          throw new Error('element_id must be a non-empty string')
        }
        await settler.wait()
        await transport.request('ax/type', {
          ...(input.window ? { surface: `win:${input.window.id}` } : {}),
          target: input.element_id,
          text: input.text,
        })
        settler.defer()
        return
      }
      throw new Error('element actions require AT-SPI; omit element_id to type')
    }
    await settler.wait()
    const target = await resolveTarget(winDeps, {
      ...(input.window ? { window: input.window } : {}),
      kind: 'keyboard',
    })
    let asciiOnly = true
    for (let i = 0; i < input.text.length; i++) {
      const ch = input.text.charAt(i)
      if (ch !== '\n' && ch !== '\r' && !isTypeable(ch)) {
        asciiOnly = false
        break
      }
    }
    if (asciiOnly) {
      await typeInto(target.sel, input.text)
      settler.defer()
      return
    }
    // Non-ASCII text cannot be key-injected; route it through the
    // Wayland clipboard and a Ctrl+V chord instead.
    let previous: Uint8Array | undefined
    try {
      previous = await wlPaste(runner)
    } catch {
      previous = undefined // clipboard unreadable; nothing to restore
    }
    await wlCopy(runner, new TextEncoder().encode(input.text))
    try {
      await pressCodes(target.sel, [KEY_LEFTCTRL])
      try {
        await send(`key ${target.sel} ${KEY_V}`)
      } finally {
        await releaseCodes(target.sel, [KEY_LEFTCTRL])
      }
    } finally {
      if (previous !== undefined) {
        try {
          await wlCopy(runner, previous)
        } catch {
          /* best-effort restore */
        }
      }
    }
    settler.defer()
  }

  async function clipboardReadMethod(
    input: FullDesktop.ClipboardRead.Input,
  ): FullDesktop.ClipboardRead.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with window is required')
    }
    requireWindow(input.window)
    await settler.wait()
    const sel = selectorForWindow(input.window)
    await pressCodes(sel, [KEY_LEFTCTRL])
    try {
      await send(`key ${sel} ${KEY_C}`)
    } finally {
      await releaseCodes(sel, [KEY_LEFTCTRL])
    }
    // Give the application a moment to publish the selection.
    await sleep(150)
    const data = await wlPaste(runner)
    const handle = clipboard.save(data)
    settler.defer()
    return handle
  }

  async function clipboardWriteMethod(
    input: FullDesktop.ClipboardWrite.Input,
  ): FullDesktop.ClipboardWrite.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with window and handle is required')
    }
    requireWindow(input.window)
    if (typeof input.handle !== 'string' || input.handle === '') {
      throw new Error('handle must be a non-empty clipboard handle')
    }
    const data = clipboard.get(input.handle)
    await settler.wait()
    const sel = selectorForWindow(input.window)
    await wlCopy(runner, data)
    await pressCodes(sel, [KEY_LEFTCTRL])
    try {
      await send(`key ${sel} ${KEY_V}`)
    } finally {
      await releaseCodes(sel, [KEY_LEFTCTRL])
    }
    settler.defer()
  }

  async function clipboardReleaseMethod(
    input: FullDesktop.ClipboardRelease.Input,
  ): FullDesktop.ClipboardRelease.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with handle is required')
    }
    if (typeof input.handle !== 'string' || input.handle === '') {
      throw new Error('handle must be a non-empty clipboard handle')
    }
    clipboard.release(input.handle)
  }

  async function performSecondaryActionMethod(
    input: FullDesktop.PerformSecondaryAction.Input,
  ): FullDesktop.PerformSecondaryAction.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with window, element_id, and action is required')
    }
    requireWindow(input.window)
    if (typeof input.element_id !== 'string' || input.element_id === '') {
      throw new Error('element_id must be a non-empty string')
    }
    if (typeof input.action !== 'string' || input.action === '') {
      throw new Error('action must be a non-empty string')
    }
    if (typeof transport.request === 'function') {
      await settler.wait()
      await transport.request('ax/action', {
        surface: `win:${input.window.id}`,
        target: input.element_id,
        action: input.action,
      })
      settler.defer()
      return
    }
    throw new Error(ELEMENT_ACTION_ERROR)
  }

  async function listAppsMethod(): FullDesktop.ListApps.Return {
    return listApps({ ...winDeps, desktopAppDirs: deps.desktopAppDirs })
  }

  async function launchAppMethod(input: FullDesktop.LaunchApp.Input): FullDesktop.LaunchApp.Return {
    if (!input || typeof input !== 'object') {
      throw new Error('input with app is required')
    }
    await launchApp(
      {
        ...winDeps,
        desktopAppDirs: deps.desktopAppDirs,
        spawn: deps.spawn,
      },
      input,
    )
    settler.defer()
  }

  const client: FullDesktopComputerUseClient = {
    target: 'linux',
    perform_secondary_action: performSecondaryActionMethod,
    click: clickMethod,
    clipboard_read: clipboardReadMethod,
    clipboard_release: clipboardReleaseMethod,
    clipboard_write: clipboardWriteMethod,
    drag: dragMethod,
    drag_handle: dragHandleMethod,
    activate_window: activateWindowMethod,
    get_screenshot: getScreenshotMethod,
    list_apps: listAppsMethod,
    list_windows: listWindowsMethod,
    move: moveMethod,
    move_relative: moveRelativeMethod,
    press_key: pressKeyMethod,
    key_down: keyDownMethod,
    key_up: keyUpMethod,
    scroll: scrollMethod,
    type_characters: typeCharactersMethod,
    type_text: typeTextMethod,
    launch_app: launchAppMethod,
    get_window_state: getWindowStateMethod,
  }

  async function startAudio(
    input?: FullDesktop.StartAudioRecording.Input,
  ): FullDesktop.StartAudioRecording.Return {
    if (recording) {
      throw new Error('audio recording already in progress')
    }
    await settler.wait()
    recording = await startRecording(
      { runner, spawn: deps.spawn, tmpDir: deps.tmpDir },
      input?.max_duration_ms,
    )
  }
  async function stopAudio(): FullDesktop.StopAudioRecording.Return {
    if (!recording) {
      throw new Error('no audio recording in progress')
    }
    await settler.wait()
    const active = recording
    recording = undefined
    return stopRecording(active)
  }

  const audio: {
    start_audio_recording?: typeof startAudio
    stop_audio_recording?: typeof stopAudio
  } = deps.enableAudio ? { start_audio_recording: startAudio, stop_audio_recording: stopAudio } : {}
  return { ...client, ...audio }
}

/**
 * Build a first-class `target: "wayluse"` client over an explicit
 * dependency set. Reuses the Linux-compatible input pipeline
 * (`buildClient`) so `Omit<WayluseComputerUseClient, "target">` stays
 * assignable to `Omit<FullDesktopComputerUseClient, "target">`, then
 * layers the Wayland-native extensions (virtual pointers, focus
 * restore, display discovery, headless file-picker queue) directly on
 * the daemon's framed JSON-RPC control socket.
 */
export function buildWayluseClient(deps: ClientDeps): WayluseComputerUseClient {
  const base = buildClient(deps)
  const winDeps: Deps = {
    transport: deps.transport,
    runner: deps.runner,
    env: deps.env,
  }

  async function getWindowMethod(input: Wayluse.GetWindowInput): Promise<WayluseWindow> {
    if (!input || typeof input !== 'object') {
      throw new Error('input with id is required')
    }
    requireInt('id', input.id)
    const entries = await listWindowEntries(winDeps)
    const entry = entries.find((e) => e.window.id === input.id)
    if (!entry) {
      throw new Error(`window ${input.id} is no longer open`)
    }
    return entry.window
  }

  async function getDisplaysMethod(): Promise<DisplayInfo> {
    return queryDisplays(winDeps)
  }

  async function getFocusedWindowMethod(): Promise<Toplevel | null> {
    return queryFocusedToplevel(winDeps)
  }

  async function restoreFocusMethod(): Promise<void> {
    await restoreFocus(winDeps)
  }

  async function listPointersMethod(): Promise<Array<VirtualPointer>> {
    return listPointers(deps.transport)
  }

  async function createPointerMethod(input?: CreatePointerInput): Promise<VirtualPointer> {
    return createPointer(deps.transport, input ?? {})
  }

  async function hidePointerMethod(input: Wayluse.PointerIdInput): Promise<void> {
    if (!input || typeof input !== 'object') {
      throw new Error('input with pointer_id is required')
    }
    await hidePointer(deps.transport, input.pointer_id)
  }

  async function deletePointerMethod(input: Wayluse.PointerIdInput): Promise<void> {
    if (!input || typeof input !== 'object') {
      throw new Error('input with pointer_id is required')
    }
    await deletePointer(deps.transport, input.pointer_id)
  }

  async function queueFilePickerMethod(input: Wayluse.QueueFilePickerInput): Promise<void> {
    await queueFilePicker(deps.transport, input)
  }

  async function listFilePickerQueueMethod(): Promise<Array<FilePickerEntry>> {
    return listFilePickerQueue(deps.transport)
  }

  async function clearFilePickerQueueMethod(): Promise<void> {
    await clearFilePickerQueue(deps.transport)
  }

  return {
    ...base,
    target: 'wayluse',
    get_window: getWindowMethod,
    get_displays: getDisplaysMethod,
    get_focused_window: getFocusedWindowMethod,
    restore_focus: restoreFocusMethod,
    list_pointers: listPointersMethod,
    create_pointer: createPointerMethod,
    hide_pointer: hidePointerMethod,
    delete_pointer: deletePointerMethod,
    queue_file_picker: queueFilePickerMethod,
    list_file_picker_queue: listFilePickerQueueMethod,
    clear_file_picker_queue: clearFilePickerQueueMethod,
  }
}

function buildDeps(options: SkyCompatibleOptions): ClientDeps {
  if (options.pointerId !== undefined) {
    requireInt('pointerId', options.pointerId)
    if (options.pointerId < 0 || options.pointerId > 7) {
      throw new Error('pointerId must be between 0 and 7')
    }
  }
  const env = process.env
  const transport =
    options.transport ??
    new WayluseClient({
      ...(options.socketPath !== undefined ? { socketPath: options.socketPath } : {}),
      ...(options.socketName !== undefined ? { socketName: options.socketName } : {}),
      ...(options.wayluseBin !== undefined ? { wayluseBin: options.wayluseBin } : {}),
    })
  return {
    transport,
    runner: defaultRunner,
    spawn: defaultSpawn,
    env,
    settler: new ActionSettler(options.post_action_sleep_ms ?? 100),
    ...(options.pointerId !== undefined ? { pointerId: options.pointerId } : {}),
    tmpDir: options.tmpDir ?? tmpdir(),
    ...(options.desktopAppDirs !== undefined ? { desktopAppDirs: options.desktopAppDirs } : {}),
    enableAudio: options.enableAudio ?? env.SKY_ENABLE_AUDIO === '1',
  }
}

/**
 * Create a `target: "wayluse"` computer-use client backed by `wayluse`
 * (default). Pass `{ target: "linux" }` for the explicit `@oai/sky`
 * Linux-compatible `FullDesktopComputerUseClient` view over the same
 * daemon. With no options it connects to
 * `$XDG_RUNTIME_DIR/wayluse.ctl` (or the WAYLUSE_SOCK / WAYCTL_SOCK
 * overrides).
 */
export function createClient(
  options: SkyCompatibleOptions & { target: 'linux' },
): FullDesktopComputerUseClient
export function createClient(
  options?: SkyCompatibleOptions & { target?: 'wayluse' },
): WayluseComputerUseClient
export function createClient(
  options: SkyCompatibleOptions,
): WayluseComputerUseClient | FullDesktopComputerUseClient
export function createClient(
  options: SkyCompatibleOptions = {},
): WayluseComputerUseClient | FullDesktopComputerUseClient {
  if (options.target !== undefined && options.target !== 'linux' && options.target !== 'wayluse') {
    throw new Error(
      `unsupported target ${JSON.stringify(options.target)} (only "wayluse" and "linux" are available)`,
    )
  }
  if (options.target === 'linux') {
    return buildClient(buildDeps(options))
  }
  return buildWayluseClient(buildDeps(options))
}

/**
 * Create an explicit `target: "linux"` client for `@oai/sky`
 * compatibility. Same daemon, same JSON-RPC protocol, `FullDesktop` types
 * only.
 */
export function createLinuxClient(
  options: Omit<SkyCompatibleOptions, 'target'> = {},
): FullDesktopComputerUseClient {
  return buildClient(buildDeps({ ...options, target: 'linux' }))
}

/**
 * Create an explicit `target: "wayluse"` client with virtual-pointer,
 * focus, display, and file-picker extensions.
 */
export function createWayluseClient(
  options: Omit<SkyCompatibleOptions, 'target'> = {},
): WayluseComputerUseClient {
  return buildWayluseClient(buildDeps({ ...options, target: 'wayluse' }))
}
