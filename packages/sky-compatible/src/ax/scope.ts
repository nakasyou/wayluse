import type { AccessibilityNode } from '../types/full-desktop/WindowState.ts'
import type { WayluseComputerUseClient } from '../types/wayluse/WayluseComputerUseClient.ts'
import type { FullDesktopComputerUseClient } from '../types/full-desktop/FullDesktopComputerUseClient.ts'
import type { SkyCompatibleOptions } from '../options.ts'
import { createWayluseClient } from '../backend/client.ts'
import { WayluseClient } from '../backend/protocol.ts'
import {
  buildJsDialogModal,
  buildUnifiedTreeFromCdp,
  type CdpAxNode,
  type JsDialogInfo,
} from './cdp-bridge.ts'
import {
  assignSnapshotRefs,
  decorateSnapshotEnvelope,
  nextSnapshotId,
  parseRef,
  resolveAxTarget,
  SnapshotStore,
  transformTree,
} from './tree.ts'
import {
  AxError,
  type ActionResult,
  type AxBounds,
  type AxScope,
  type AxState,
  type AxTarget,
  type ConsoleLogsOptions,
  type ConsoleLogsResult,
  type NetworkSearchOptions,
  type NetworkSearchResult,
  type NetworkStopResult,
  type SnapshotEnvelope,
  type SnapshotOptions,
  type SurfaceInfo,
  type UnifiedAxNode,
} from './types.ts'

export interface BrowserTabSummary {
  id: string
  title?: string
  url?: string
  active?: boolean
}

/**
 * Minimal transport contract satisfied by `@repo/browser-extension-client`'s
 * `BrowserExtensionClient` (or any test double).
 */
export interface BrowserBridgeLike {
  getTabs?(): Promise<Array<{ id?: number; title?: string; url?: string; active?: boolean }>>
  getUserTabs?(): Promise<Array<{ id?: number; title?: string; url?: string; active?: boolean }>>
  createTab?(params?: {
    preferredWindowId?: number
  }): Promise<{ id?: number; url?: string; title?: string }>
  claimUserTab?(tabId: number): Promise<{ id?: number; url?: string; title?: string }>
  executeCdp<T = unknown>(
    tabId: number,
    method: string,
    params?: Record<string, unknown>,
  ): Promise<T>
  moveMouse?(tabId: number, x: number, y: number, waitForArrival?: boolean): Promise<unknown>
  startNetworkCapture?(tabId: number): Promise<{ tabId: number }>
  stopNetworkCapture?(tabId: number): Promise<NetworkStopResult>
  searchNetworkRequests?(
    tabId: number,
    filters?: NetworkSearchOptions,
  ): Promise<NetworkSearchResult>
  getNetworkRequest?(tabId: number, id: string): Promise<Record<string, unknown>>
  sendCommand(command: { type: string; [k: string]: unknown }): Promise<unknown>
}

function mapDesktopNode(node: AccessibilityNode): UnifiedAxNode {
  const ext = node as AccessibilityNode & { bounds?: AxBounds; subsurface?: string }
  return {
    role: node.role,
    ...(node.name !== undefined ? { name: node.name } : {}),
    ...(node.value !== undefined ? { value: node.value } : {}),
    ...(node.description !== undefined ? { description: node.description } : {}),
    ...(node.states ? { states: node.states as AxState[] } : {}),
    ...(node.actions ? { actions: node.actions } : {}),
    ...(ext.bounds ? { bounds: ext.bounds } : {}),
    ...(ext.subsurface ? { subsurface: ext.subsurface } : {}),
    nativeId: node.native_id ?? node.id,
    children: node.children.map(mapDesktopNode),
  }
}

function centerOf(bounds?: AxBounds): { x: number; y: number } {
  if (!bounds) {
    throw new AxError('NOT_ACTIONABLE', 'Element has no bounding box for pointer fallback')
  }
  return {
    x: Math.round(bounds.x + bounds.width / 2),
    y: Math.round(bounds.y + bounds.height / 2),
  }
}

/**
 * Desktop `AxScope` backed by Wayluse (`FullDesktopComputerUseClient` or
 * `WayluseComputerUseClient`). Executes semantic AT-SPI actions first when
 * available and falls back to Wayluse background virtual pointer / keyboard
 * input without stealing compositor focus.
 */
export class DesktopAxScope implements AxScope {
  readonly surfaceId: string
  private readonly store: SnapshotStore
  private readonly client: FullDesktopComputerUseClient | WayluseComputerUseClient
  private readonly windowSelector: string | number

  constructor(
    client: FullDesktopComputerUseClient | WayluseComputerUseClient,
    windowSelector: string | number,
    store: SnapshotStore = new SnapshotStore(),
  ) {
    this.client = client
    this.windowSelector = windowSelector
    this.surfaceId = `win:${windowSelector}`
    this.store = store
  }

  private async resolveWindow() {
    const windows = await this.client.list_windows()
    const match = windows.find((w) => {
      if (typeof this.windowSelector === 'number') return w.id === this.windowSelector
      return (
        String(w.id) === this.windowSelector ||
        w.app.toLowerCase() === this.windowSelector.toLowerCase() ||
        w.title?.toLowerCase().includes(this.windowSelector.toLowerCase())
      )
    })
    if (!match) {
      throw new AxError('SURFACE_NOT_FOUND', `Desktop window ${this.windowSelector} not found`)
    }
    return match
  }

  async snapshot(opts: SnapshotOptions = {}): Promise<SnapshotEnvelope> {
    const win = await this.resolveWindow()
    const state = await this.client.get_window_state({
      window: win,
      include_screenshot: Boolean(opts.screenshot),
      ...(opts.query ? { query: opts.query } : {}),
      ...(opts.deep ? { deep: true } : {}),
    })

    const snapId = nextSnapshotId()
    const rawUnified = mapDesktopNode(state.ax_tree)
    const withRefs = assignSnapshotRefs(rawUnified, snapId)
    const previous = this.store.latestForSurface(this.surfaceId)
    const tree = transformTree(withRefs, opts, previous?.tree)

    const surface: SurfaceInfo = {
      id: this.surfaceId,
      kind: 'window',
      backend: state.ax_tree_source === 'at_spi' ? 'at_spi' : 'wayluse_fallback',
      title: win.title ?? win.app,
      app: win.app,
      viewport: { width: win.width, height: win.height },
      epoch: `win-${win.id}-${win.width}x${win.height}`,
    }

    this.store.record(surface, snapId, withRefs, [])

    const firstShot = state.screenshots[0]
    return decorateSnapshotEnvelope({
      ok: true,
      surface,
      snapshot_id: snapId,
      ...(opts.diff && previous ? { diff_from: previous.snapshotId } : {}),
      modals: [],
      tree,
      ...(firstShot
        ? {
            screenshot: {
              path: firstShot.filepath,
              dataBase64: Buffer.from(firstShot.bytes).toString('base64'),
              annotated: false,
            },
          }
        : {}),
    })
  }

  private async resolveForAction(target: AxTarget) {
    const win = await this.resolveWindow()
    const epoch = `win-${win.id}-${win.width}x${win.height}`
    return {
      win,
      resolved: resolveAxTarget(this.store, target, this.surfaceId, epoch),
    }
  }

  async click(
    target: AxTarget,
    opts: {
      button?: 'left' | 'right' | 'middle'
      count?: number
      key?: string
      durationMs?: number
      pointerId?: number
    } = {},
  ): Promise<ActionResult> {
    const { win, resolved } = await this.resolveForAction(target)
    if (resolved.kind === 'point') {
      await this.client.click({
        window: win,
        x: resolved.x,
        y: resolved.y,
        mouse_button: opts.button ?? 'left',
        click_count: opts.count ?? 1,
        ...(opts.key ? { key: opts.key } : {}),
        ...(opts.durationMs !== undefined ? { duration: opts.durationMs / 1000 } : {}),
        ...(opts.pointerId !== undefined ? { pointer_id: opts.pointerId } : {}),
      })
      return { ok: true, settled: true, backend_used: 'wayluse_pointer' }
    }

    const node = resolved.entry.node
    if (
      (opts.button === undefined || opts.button === 'left') &&
      (opts.count === undefined || opts.count === 1) &&
      node.nativeId &&
      node.actions?.includes('click')
    ) {
      try {
        await this.client.perform_secondary_action({
          window: win,
          element_id: node.nativeId,
          action: 'click',
        })
        return { ok: true, settled: true, backend_used: 'ax_semantic' }
      } catch {
        // Fall through to Wayluse background pointer click when bounds exist
      }
    }

    const pt = centerOf(node.bounds)
    await this.client.click({
      window: win,
      x: pt.x,
      y: pt.y,
      mouse_button: opts.button ?? 'left',
      click_count: opts.count ?? 1,
      ...(opts.key ? { key: opts.key } : {}),
      ...(opts.durationMs !== undefined ? { duration: opts.durationMs / 1000 } : {}),
      ...(opts.pointerId !== undefined ? { pointer_id: opts.pointerId } : {}),
    })
    return { ok: true, settled: true, backend_used: 'wayluse_pointer' }
  }

  async fill(target: AxTarget, value: string): Promise<ActionResult> {
    const { win, resolved } = await this.resolveForAction(target)
    if (resolved.kind === 'node') {
      const pt = centerOf(resolved.entry.node.bounds)
      await this.client.click({
        window: win,
        x: pt.x,
        y: pt.y,
        mouse_button: 'left',
        click_count: 1,
      })
    }
    await this.client.press_key({ window: win, key: 'Control+a' })
    await this.client.press_key({ window: win, key: 'BackSpace' })
    if (value.length > 0) {
      await this.client.type_text({ window: win, text: value })
    }
    return { ok: true, settled: true, backend_used: 'wayluse_pointer' }
  }

  async type(target: AxTarget | null, text: string): Promise<ActionResult> {
    const win = await this.resolveWindow()
    if (target !== null) {
      await this.click(target)
    }
    await this.client.type_text({ window: win, text })
    return { ok: true, settled: true, backend_used: 'wayluse_pointer' }
  }

  async paste(
    target: AxTarget | null,
    text: string,
    _opts?: { format?: 'text' | 'html' | 'md' },
  ): Promise<ActionResult> {
    const win = await this.resolveWindow()
    if (target !== null) {
      await this.click(target)
    }
    await this.client.type_text({ window: win, text })
    return { ok: true, settled: true, backend_used: 'wayluse_pointer' }
  }

  async press(
    target: AxTarget | null,
    key: string,
    opts?: { durationMs?: number },
  ): Promise<ActionResult> {
    const win = await this.resolveWindow()
    if (target !== null) {
      await this.click(target)
    }
    await this.client.press_key({
      window: win,
      key,
      ...(opts?.durationMs !== undefined ? { duration: opts.durationMs / 1000 } : {}),
    })
    return { ok: true, settled: true, backend_used: 'wayluse_pointer' }
  }

  async scroll(
    target: AxTarget | null,
    direction: 'up' | 'down' | 'left' | 'right',
    opts: { pages?: number; px?: number } = {},
  ): Promise<ActionResult> {
    const win = await this.resolveWindow()
    let pt = { x: Math.round(win.width / 2), y: Math.round(win.height / 2) }
    if (target !== null) {
      const resolved = resolveAxTarget(
        this.store,
        target,
        this.surfaceId,
        `win-${win.id}-${win.width}x${win.height}`,
      )
      pt = resolved.kind === 'point' ? resolved : centerOf(resolved.entry.node.bounds)
    }
    await this.client.scroll({
      window: win,
      x: pt.x,
      y: pt.y,
      direction,
      pixels: opts.px ?? Math.round((opts.pages ?? 1) * 300),
    })
    return { ok: true, settled: true, backend_used: 'wayluse_pointer' }
  }

  async select(_target: AxTarget, _value: string | string[]): Promise<ActionResult> {
    throw new AxError(
      'UNSUPPORTED_SEMANTIC_ACTION',
      'select() on desktop requires AT-SPI Value/Selection backend',
    )
  }

  async selectText(
    _target: AxTarget,
    _text: string,
    _opts?: { prefix?: string; suffix?: string; mode?: 'text' | 'cursor_before' | 'cursor_after' },
  ): Promise<ActionResult> {
    throw new AxError(
      'UNSUPPORTED_SEMANTIC_ACTION',
      'selectText() on desktop requires AT-SPI Text backend',
    )
  }

  async drag(from: AxTarget, to: AxTarget): Promise<ActionResult> {
    const { win, resolved: fromRes } = await this.resolveForAction(from)
    const { resolved: toRes } = await this.resolveForAction(to)
    const fromPt = fromRes.kind === 'point' ? fromRes : centerOf(fromRes.entry.node.bounds)
    const toPt = toRes.kind === 'point' ? toRes : centerOf(toRes.entry.node.bounds)
    await this.client.drag({
      window: win,
      path: [fromPt, toPt],
    })
    return { ok: true, settled: true, backend_used: 'wayluse_pointer' }
  }

  async action(target: AxTarget, actionName: string): Promise<ActionResult> {
    const { win, resolved } = await this.resolveForAction(target)
    if (resolved.kind !== 'node' || !resolved.entry.node.nativeId) {
      throw new AxError('INVALID_ARGS', 'action() requires a valid element @ref')
    }
    await this.client.perform_secondary_action({
      window: win,
      element_id: resolved.entry.node.nativeId,
      action: actionName,
    })
    return { ok: true, settled: true, backend_used: 'ax_semantic' }
  }
}

/**
 * Browser `AxScope` backed by `@repo/browser-extension-client` (or any
 * CDP-capable `BrowserBridgeLike`).
 *
 * Implements Sky's `documentKey` provenance checks, `waitForAXQuiet` settle,
 * JS Dialog modal synthesis, and `agent-browser` / `agent-desktop` unified refs.
 */
export class BrowserAxScope implements AxScope {
  readonly surfaceId: string
  readonly tabId: number
  private readonly bridge: BrowserBridgeLike
  private readonly store: SnapshotStore
  private readonly browserId: string

  constructor(
    bridge: BrowserBridgeLike,
    tabId: number,
    store: SnapshotStore = new SnapshotStore(),
    browserId = 'default',
  ) {
    this.bridge = bridge
    this.tabId = tabId
    this.store = store
    this.browserId = browserId
    this.surfaceId = `tab:${tabId}`
  }

  private async getDocumentEpoch(): Promise<{ epoch: string; url: string; title: string }> {
    const tab = (await this.bridge.sendCommand({
      type: 'get_tab',
      browser_id: this.browserId,
      tab_id: String(this.tabId),
    })) as { id: string; url?: string; title?: string }

    let epoch = `tab-${this.tabId}`
    try {
      const ft = (await this.bridge.executeCdp(this.tabId, 'Page.getFrameTree', {})) as {
        frameTree?: { frame?: { id?: string; loaderId?: string; url?: string } }
      }
      const f = ft.frameTree?.frame
      if (f?.id || f?.loaderId) {
        epoch = `${f.id ?? ''}:${f.loaderId ?? ''}`
      }
    } catch {
      // Fallback when Page domain isn't attached yet
    }

    return {
      epoch,
      url: tab?.url ?? '',
      title: tab?.title ?? '',
    }
  }

  private async getActiveDialog(): Promise<JsDialogInfo | undefined> {
    try {
      const res = (await this.bridge.sendCommand({
        type: 'tab_get_js_dialog',
        browser_id: this.browserId,
        tab_id: String(this.tabId),
      })) as { dialog?: JsDialogInfo }
      return res?.dialog
    } catch {
      return undefined
    }
  }

  async waitForQuiet(timeoutMs = 1000): Promise<boolean> {
    const start = Date.now()
    let lastCount = -1
    let stableRounds = 0
    while (Date.now() - start < timeoutMs) {
      const dialog = await this.getActiveDialog()
      if (dialog) return true
      try {
        const res = (await this.bridge.executeCdp(this.tabId, 'Accessibility.getFullAXTree', {
          depth: 3,
        })) as { nodes?: unknown[] }
        const count = res?.nodes?.length ?? 0
        if (count === lastCount) {
          stableRounds += 1
          if (stableRounds >= 2) return true
        } else {
          lastCount = count
          stableRounds = 0
        }
      } catch {
        return false
      }
      await new Promise((r) => setTimeout(r, 60))
    }
    return false
  }

  async snapshot(opts: SnapshotOptions = {}): Promise<SnapshotEnvelope> {
    const [{ epoch, url, title }, dialog] = await Promise.all([
      this.getDocumentEpoch(),
      this.getActiveDialog(),
    ])

    let cdpNodes: CdpAxNode[] = []
    try {
      const res = (await this.bridge.executeCdp(this.tabId, 'Accessibility.getFullAXTree', {})) as {
        nodes?: CdpAxNode[]
      }
      cdpNodes = res?.nodes ?? []
    } catch {
      await this.bridge.executeCdp(this.tabId, 'Accessibility.enable', {})
      const res = (await this.bridge.executeCdp(this.tabId, 'Accessibility.getFullAXTree', {})) as {
        nodes?: CdpAxNode[]
      }
      cdpNodes = res?.nodes ?? []
    }

    let viewport = { width: 1280, height: 800 }
    try {
      const metrics = (await this.bridge.executeCdp(this.tabId, 'Page.getLayoutMetrics', {})) as {
        cssLayoutViewport?: { clientWidth?: number; clientHeight?: number }
      }
      if (metrics?.cssLayoutViewport?.clientWidth && metrics.cssLayoutViewport.clientHeight) {
        viewport = {
          width: metrics.cssLayoutViewport.clientWidth,
          height: metrics.cssLayoutViewport.clientHeight,
        }
      }
    } catch {
      // Optional
    }

    const snapId = nextSnapshotId()
    const rawTree = buildUnifiedTreeFromCdp(cdpNodes)
    const withRefs = assignSnapshotRefs(rawTree, snapId)
    const modals = dialog ? [buildJsDialogModal(dialog, snapId)] : []

    const previous = this.store.latestForSurface(this.surfaceId)
    const tree = transformTree(withRefs, opts, previous?.tree)

    const surface: SurfaceInfo = {
      id: this.surfaceId,
      kind: 'tab',
      backend: 'cdp',
      title,
      url,
      viewport,
      epoch,
    }

    this.store.record(surface, snapId, withRefs, modals)

    let screenshot: SnapshotEnvelope['screenshot']
    if (opts.screenshot) {
      const fullPage =
        typeof opts.screenshot === 'object' ? Boolean(opts.screenshot.fullPage) : false
      const shot = (await this.bridge.sendCommand({
        type: 'tab_screenshot',
        browser_id: this.browserId,
        tab_id: String(this.tabId),
        fullPage,
      })) as { data?: string }
      if (shot?.data) {
        screenshot = {
          dataBase64: shot.data,
          annotated:
            typeof opts.screenshot === 'object' ? Boolean(opts.screenshot.annotate) : false,
        }
      }
    }

    return decorateSnapshotEnvelope({
      ok: true,
      surface,
      snapshot_id: snapId,
      ...(opts.diff && previous ? { diff_from: previous.snapshotId } : {}),
      modals,
      tree,
      ...(screenshot ? { screenshot } : {}),
    })
  }

  private async resolveNodePoint(backendDOMNodeId: number): Promise<{ x: number; y: number }> {
    await this.bridge.executeCdp(this.tabId, 'DOM.enable', {})
    try {
      await this.bridge.executeCdp(this.tabId, 'DOM.scrollIntoViewIfNeeded', {
        backendNodeId: backendDOMNodeId,
      })
    } catch {
      // Ignore if node cannot scroll
    }
    const box = (await this.bridge.executeCdp(this.tabId, 'DOM.getContentQuads', {
      backendNodeId: backendDOMNodeId,
    })) as { quads?: number[][] }
    const quad = box.quads?.[0]
    if (!quad || quad.length < 8) {
      throw new AxError(
        'NOT_ACTIONABLE',
        `Element has no visible layout box (backendDOMNodeId=${backendDOMNodeId})`,
      )
    }
    return {
      x: (quad[0]! + quad[2]! + quad[4]! + quad[6]!) / 4,
      y: (quad[1]! + quad[3]! + quad[5]! + quad[7]!) / 4,
    }
  }

  private async focusBackendNode(backendDOMNodeId: number): Promise<void> {
    await this.bridge.executeCdp(this.tabId, 'DOM.enable', {})
    await this.bridge.executeCdp(this.tabId, 'DOM.focus', {
      backendNodeId: backendDOMNodeId,
    })
  }

  private async checkModalOrResolve(target: AxTarget) {
    const { epoch } = await this.getDocumentEpoch()
    const resolved = resolveAxTarget(this.store, target, this.surfaceId, epoch)
    const activeDialog = await this.getActiveDialog()
    if (
      activeDialog &&
      resolved.kind === 'node' &&
      !resolved.entry.node.nativeId?.startsWith('js-dialog:')
    ) {
      throw new AxError(
        'INTERRUPTED_BY_MODAL',
        `A JavaScript ${activeDialog.type} dialog ("${activeDialog.message ?? ''}") is blocking the page; handle the dialog before acting on page elements`,
        { retryable: false, action_may_have_fired: false },
      )
    }
    return resolved
  }

  async click(
    target: AxTarget,
    opts: {
      button?: 'left' | 'right' | 'middle'
      count?: number
      key?: string
      durationMs?: number
    } = {},
  ): Promise<ActionResult> {
    const resolved = await this.checkModalOrResolve(target)
    if (resolved.kind === 'node' && resolved.entry.node.nativeId?.startsWith('js-dialog:')) {
      const parts = resolved.entry.node.nativeId.split(':')
      const action = parts[2] === 'dismiss' ? 'dismiss' : 'accept'
      await this.bridge.sendCommand({
        type: 'tab_handle_js_dialog',
        browser_id: this.browserId,
        tab_id: String(this.tabId),
        dialog_id: parts[1] ?? '',
        action,
      })
      return { ok: true, settled: true, backend_used: 'js_dialog' }
    }

    if (resolved.kind === 'node' && resolved.entry.node.states?.includes('disabled')) {
      throw new AxError('NOT_ACTIONABLE', `Element ${resolved.entry.node.ref} is disabled`)
    }

    const pt =
      resolved.kind === 'point'
        ? resolved
        : resolved.entry.node.backendDOMNodeId !== undefined
          ? await this.resolveNodePoint(resolved.entry.node.backendDOMNodeId)
          : centerOf(resolved.entry.node.bounds)

    const button = opts.button ?? 'left'
    const clickCount = opts.count ?? 1

    await this.bridge.moveMouse?.(this.tabId, pt.x, pt.y, false).catch(() => undefined)
    await this.bridge.executeCdp(this.tabId, 'Input.dispatchMouseEvent', {
      type: 'mouseMoved',
      x: pt.x,
      y: pt.y,
    })
    for (let i = 1; i <= clickCount; i += 1) {
      await this.bridge.executeCdp(this.tabId, 'Input.dispatchMouseEvent', {
        type: 'mousePressed',
        x: pt.x,
        y: pt.y,
        button,
        clickCount: i,
      })
      if (opts.durationMs && opts.durationMs > 0) {
        await new Promise((r) => setTimeout(r, opts.durationMs))
      }
      await this.bridge.executeCdp(this.tabId, 'Input.dispatchMouseEvent', {
        type: 'mouseReleased',
        x: pt.x,
        y: pt.y,
        button,
        clickCount: i,
      })
    }

    const settled = await this.waitForQuiet(600)
    const modal = await this.getActiveDialog()
    return {
      ok: true,
      settled,
      backend_used: 'cdp_input',
      ...(modal ? { modal: buildJsDialogModal(modal, nextSnapshotId()) } : {}),
    }
  }

  async fill(target: AxTarget, value: string): Promise<ActionResult> {
    const resolved = await this.checkModalOrResolve(target)
    if (resolved.kind !== 'node' || resolved.entry.node.backendDOMNodeId === undefined) {
      throw new AxError('INVALID_ARGS', 'fill() requires a DOM-backed @ref')
    }
    const backendNodeId = resolved.entry.node.backendDOMNodeId
    const { object } = (await this.bridge.executeCdp(this.tabId, 'DOM.resolveNode', {
      backendNodeId,
    })) as { object?: { objectId?: string } }
    if (!object?.objectId) {
      throw new AxError('STALE_REF', 'Could not resolve DOM node for fill()')
    }
    await this.bridge.executeCdp(this.tabId, 'Runtime.callFunctionOn', {
      objectId: object.objectId,
      functionDeclaration: `function(val) {
        this.focus();
        const proto = this.tagName === 'TEXTAREA'
          ? HTMLTextAreaElement.prototype
          : this.tagName === 'SELECT'
            ? HTMLSelectElement.prototype
            : HTMLInputElement.prototype;
        const desc = Object.getOwnPropertyDescriptor(proto, 'value');
        if (desc && desc.set) desc.set.call(this, val);
        else if ('value' in this) this.value = val;
        else if (this.isContentEditable) this.textContent = val;
        this.dispatchEvent(new Event('input', { bubbles: true }));
        this.dispatchEvent(new Event('change', { bubbles: true }));
      }`,
      arguments: [{ value }],
    })
    const settled = await this.waitForQuiet(400)
    return { ok: true, settled, backend_used: 'cdp_input' }
  }

  async type(target: AxTarget | null, text: string): Promise<ActionResult> {
    if (target !== null) {
      const resolved = await this.checkModalOrResolve(target)
      if (resolved.kind === 'node' && resolved.entry.node.backendDOMNodeId !== undefined) {
        await this.focusBackendNode(resolved.entry.node.backendDOMNodeId)
      }
    }
    await this.bridge.executeCdp(this.tabId, 'Input.insertText', { text })
    const settled = await this.waitForQuiet(300)
    return { ok: true, settled, backend_used: 'cdp_input' }
  }

  async paste(
    target: AxTarget | null,
    text: string,
    _opts?: { format?: 'text' | 'html' | 'md' },
  ): Promise<ActionResult> {
    return this.type(target, text)
  }

  async press(
    target: AxTarget | null,
    key: string,
    _opts?: { durationMs?: number },
  ): Promise<ActionResult> {
    if (target !== null) {
      const resolved = await this.checkModalOrResolve(target)
      if (resolved.kind === 'node' && resolved.entry.node.backendDOMNodeId !== undefined) {
        await this.focusBackendNode(resolved.entry.node.backendDOMNodeId)
      }
    }
    await this.bridge.sendCommand({
      type: 'cua_keypress',
      browser_id: this.browserId,
      tab_id: String(this.tabId),
      keys: key.split('+'),
    })
    const settled = await this.waitForQuiet(500)
    return { ok: true, settled, backend_used: 'cdp_input' }
  }

  async scroll(
    target: AxTarget | null,
    direction: 'up' | 'down' | 'left' | 'right',
    opts: { pages?: number; px?: number } = {},
  ): Promise<ActionResult> {
    const px = opts.px ?? Math.round((opts.pages ?? 1) * 500)
    const dx = direction === 'left' ? -px : direction === 'right' ? px : 0
    const dy = direction === 'up' ? -px : direction === 'down' ? px : 0
    let x = 400
    let y = 300
    if (target !== null) {
      const resolved = await this.checkModalOrResolve(target)
      const pt =
        resolved.kind === 'point'
          ? resolved
          : resolved.entry.node.backendDOMNodeId !== undefined
            ? await this.resolveNodePoint(resolved.entry.node.backendDOMNodeId)
            : centerOf(resolved.entry.node.bounds)
      x = pt.x
      y = pt.y
    }
    await this.bridge.executeCdp(this.tabId, 'Input.dispatchMouseEvent', {
      type: 'mouseWheel',
      x,
      y,
      deltaX: dx,
      deltaY: dy,
    })
    return { ok: true, settled: true, backend_used: 'cdp_input' }
  }

  async select(target: AxTarget, value: string | string[]): Promise<ActionResult> {
    const resolved = await this.checkModalOrResolve(target)
    if (resolved.kind !== 'node' || resolved.entry.node.backendDOMNodeId === undefined) {
      throw new AxError('INVALID_ARGS', 'select() requires a DOM-backed @ref')
    }
    const { object } = (await this.bridge.executeCdp(this.tabId, 'DOM.resolveNode', {
      backendNodeId: resolved.entry.node.backendDOMNodeId,
    })) as { object?: { objectId?: string } }
    if (!object?.objectId) throw new AxError('STALE_REF', 'Could not resolve <select> node')
    const values = Array.isArray(value) ? value : [value]
    await this.bridge.executeCdp(this.tabId, 'Runtime.callFunctionOn', {
      objectId: object.objectId,
      functionDeclaration: `function(vals) {
        if (this.tagName !== 'SELECT') throw new Error('Target is not a <select> element');
        for (const opt of this.options) {
          opt.selected = vals.includes(opt.value) || vals.includes(opt.textContent?.trim() ?? '');
        }
        this.dispatchEvent(new Event('input', { bubbles: true }));
        this.dispatchEvent(new Event('change', { bubbles: true }));
      }`,
      arguments: [{ value: values }],
    })
    return { ok: true, settled: true, backend_used: 'cdp_input' }
  }

  async selectText(
    target: AxTarget,
    text: string,
    opts: {
      prefix?: string
      suffix?: string
      mode?: 'text' | 'cursor_before' | 'cursor_after'
    } = {},
  ): Promise<ActionResult> {
    const resolved = await this.checkModalOrResolve(target)
    if (resolved.kind !== 'node' || resolved.entry.node.backendDOMNodeId === undefined) {
      throw new AxError('INVALID_ARGS', 'selectText() requires a DOM-backed @ref')
    }
    const { object } = (await this.bridge.executeCdp(this.tabId, 'DOM.resolveNode', {
      backendNodeId: resolved.entry.node.backendDOMNodeId,
    })) as { object?: { objectId?: string } }
    if (!object?.objectId) throw new AxError('STALE_REF', 'Could not resolve node for selectText')
    await this.bridge.executeCdp(this.tabId, 'Runtime.callFunctionOn', {
      objectId: object.objectId,
      functionDeclaration: `function(needle, prefix, suffix, mode) {
        const hay = this.value ?? this.textContent ?? '';
        const pattern = (prefix ?? '') + needle + (suffix ?? '');
        const idx = hay.indexOf(pattern);
        if (idx < 0) throw new Error('Text not found in element');
        const start = idx + (prefix ?? '').length;
        const end = start + needle.length;
        if (typeof this.setSelectionRange === 'function') {
          this.focus();
          if (mode === 'cursor_before') this.setSelectionRange(start, start);
          else if (mode === 'cursor_after') this.setSelectionRange(end, end);
          else this.setSelectionRange(start, end);
        }
      }`,
      arguments: [
        { value: text },
        { value: opts.prefix ?? '' },
        { value: opts.suffix ?? '' },
        { value: opts.mode ?? 'text' },
      ],
    })
    return { ok: true, settled: true, backend_used: 'cdp_input' }
  }

  async drag(from: AxTarget, to: AxTarget): Promise<ActionResult> {
    const fromRes = await this.checkModalOrResolve(from)
    const toRes = await this.checkModalOrResolve(to)
    const p1 =
      fromRes.kind === 'point'
        ? fromRes
        : await this.resolveNodePoint(fromRes.entry.node.backendDOMNodeId!)
    const p2 =
      toRes.kind === 'point'
        ? toRes
        : await this.resolveNodePoint(toRes.entry.node.backendDOMNodeId!)
    const path = Array.from({ length: 8 }, (_, i) => ({
      x: p1.x + ((p2.x - p1.x) * (i + 1)) / 8,
      y: p1.y + ((p2.y - p1.y) * (i + 1)) / 8,
    }))
    await this.bridge.sendCommand({
      type: 'cua_drag',
      browser_id: this.browserId,
      tab_id: String(this.tabId),
      path: [p1, ...path],
    })
    return { ok: true, settled: true, backend_used: 'cdp_input' }
  }

  async action(target: AxTarget, actionName: string): Promise<ActionResult> {
    if (actionName === 'click') return this.click(target)
    if (actionName === 'toggle') return this.click(target)
    throw new AxError(
      'UNSUPPORTED_SEMANTIC_ACTION',
      `Unsupported browser secondary action: ${actionName}`,
    )
  }

  async handleDialog(action: 'accept' | 'dismiss', promptText?: string): Promise<ActionResult> {
    const dialog = await this.getActiveDialog()
    if (!dialog) {
      throw new AxError('NOT_ACTIONABLE', 'No active JavaScript dialog on this tab')
    }
    await this.bridge.sendCommand({
      type: 'tab_handle_js_dialog',
      browser_id: this.browserId,
      tab_id: String(this.tabId),
      dialog_id: dialog.id,
      action,
      ...(promptText !== undefined ? { prompt_text: promptText } : {}),
    })
    return { ok: true, settled: true, backend_used: 'js_dialog' }
  }

  async startNetworkCapture(): Promise<{ tabId: number }> {
    if (!this.bridge.startNetworkCapture) {
      throw new AxError('BACKGROUND_UNAVAILABLE', 'Browser bridge does not support network capture')
    }
    return this.bridge.startNetworkCapture(this.tabId)
  }

  async stopNetworkCapture(): Promise<NetworkStopResult> {
    if (!this.bridge.stopNetworkCapture) {
      throw new AxError('BACKGROUND_UNAVAILABLE', 'Browser bridge does not support network capture')
    }
    return this.bridge.stopNetworkCapture(this.tabId)
  }

  async networkRequests(opts: NetworkSearchOptions = {}): Promise<NetworkSearchResult> {
    if (!this.bridge.searchNetworkRequests) {
      throw new AxError('BACKGROUND_UNAVAILABLE', 'Browser bridge does not support network capture')
    }
    return this.bridge.searchNetworkRequests(this.tabId, opts)
  }

  async networkRequest(id: string): Promise<Record<string, unknown>> {
    if (!this.bridge.getNetworkRequest) {
      throw new AxError('BACKGROUND_UNAVAILABLE', 'Browser bridge does not support network capture')
    }
    return this.bridge.getNetworkRequest(this.tabId, id)
  }

  async consoleLogs(opts: ConsoleLogsOptions = {}): Promise<ConsoleLogsResult> {
    return (await this.bridge.sendCommand({
      type: 'tab_dev_logs',
      browser_id: this.browserId,
      tab_id: String(this.tabId),
      ...(opts.filter !== undefined ? { filter: opts.filter } : {}),
      ...(opts.levels !== undefined ? { levels: opts.levels } : {}),
      ...(opts.limit !== undefined ? { limit: opts.limit } : {}),
      ...(opts.clear ? { clear: true } : {}),
    })) as ConsoleLogsResult
  }

  async clearConsoleLogs(): Promise<ConsoleLogsResult> {
    return this.consoleLogs({ clear: true })
  }
}

export interface UnifiedSurfaceEntry {
  id: string
  kind: 'window' | 'tab'
  title: string
  app?: string
  url?: string
  backend: string
}

/**
 * Unified control plane routing both Wayluse desktop windows (`win:*`) and
 * browser extension / CDP tabs (`tab:*`) through one `SnapshotStore` and one
 * `AxScope` contract.
 */
export class UnifiedControlPlane {
  readonly store = new SnapshotStore()
  readonly desktop?: FullDesktopComputerUseClient | WayluseComputerUseClient
  readonly browser?: BrowserBridgeLike

  constructor(deps: {
    desktop?: FullDesktopComputerUseClient | WayluseComputerUseClient
    browser?: BrowserBridgeLike
  }) {
    this.desktop = deps.desktop
    this.browser = deps.browser
  }

  async surfaces(): Promise<UnifiedSurfaceEntry[]> {
    const out: UnifiedSurfaceEntry[] = []
    if (this.desktop) {
      const wins = await this.desktop.list_windows()
      for (const w of wins) {
        out.push({
          id: `win:${w.id}`,
          kind: 'window',
          title: w.title ?? w.app,
          app: w.app,
          backend: 'wayluse',
        })
      }
    }
    if (this.browser) {
      const tabs = this.browser.getTabs
        ? await this.browser.getTabs()
        : this.browser.getUserTabs
          ? await this.browser.getUserTabs()
          : []
      for (const t of tabs) {
        if (t.id == null) continue
        out.push({
          id: `tab:${t.id}`,
          kind: 'tab',
          title: t.title ?? '',
          url: t.url,
          backend: 'browser-extension',
        })
      }
    }
    return out
  }

  window(selector: string | number): DesktopAxScope {
    if (!this.desktop) {
      throw new AxError('SURFACE_NOT_FOUND', 'Desktop backend is not connected')
    }
    return new DesktopAxScope(this.desktop, selector, this.store)
  }

  tab(tabId: number): BrowserAxScope {
    if (!this.browser) {
      throw new AxError('SURFACE_NOT_FOUND', 'Browser backend is not connected')
    }
    return new BrowserAxScope(this.browser, tabId, this.store)
  }

  /** Resolve a `win:...`, `tab:...`, or `@<snap>:<id>` ref into its `AxScope`. */
  scopeFor(targetOrSurface: string): AxScope {
    if (targetOrSurface.startsWith('@')) {
      const parsed = parseRef(targetOrSurface)
      if (!parsed?.snapshotId) {
        throw new AxError(
          'INVALID_ARGS',
          `Cannot infer surface from bare ref ${targetOrSurface}; pass -t <surface> or use @<snap>:<id>`,
        )
      }
      const surfaceId = this.store.surfaceForSnapshot(parsed.snapshotId)
      if (!surfaceId) {
        throw new AxError('STALE_REF', `Unknown snapshot ${parsed.snapshotId}`, { retryable: true })
      }
      return this.scopeFor(surfaceId)
    }

    if (targetOrSurface.startsWith('tab:')) {
      const id = Number(targetOrSurface.slice(4))
      if (!Number.isSafeInteger(id)) {
        throw new AxError('INVALID_ARGS', `Invalid tab surface id: ${targetOrSurface}`)
      }
      return this.tab(id)
    }

    const winSel = targetOrSurface.startsWith('win:') ? targetOrSurface.slice(4) : targetOrSurface
    const numeric = Number(winSel)
    return this.window(Number.isSafeInteger(numeric) && winSel !== '' ? numeric : winSel)
  }

  async open(
    url: string,
    opts: { claimTabId?: number; captureNetwork?: boolean } = {},
  ): Promise<BrowserAxScope> {
    if (!this.browser) {
      throw new AxError('SURFACE_NOT_FOUND', 'Browser backend is not connected')
    }
    const tab =
      opts.claimTabId !== undefined && this.browser.claimUserTab
        ? await this.browser.claimUserTab(opts.claimTabId)
        : this.browser.createTab
          ? await this.browser.createTab()
          : undefined
    const tabId = tab?.id
    if (tabId == null) {
      throw new AxError('SURFACE_NOT_FOUND', 'Failed to allocate browser tab')
    }
    if (opts.captureNetwork && this.browser.startNetworkCapture) {
      await this.browser.startNetworkCapture(tabId)
    }
    await this.browser.sendCommand({
      type: 'navigate_tab_url',
      browser_id: 'default',
      tab_id: String(tabId),
      url,
    })
    const scope = this.tab(tabId)
    await scope.waitForQuiet(1200)
    return scope
  }

  async pickerNext(paths: string[]): Promise<void> {
    if (this.desktop && 'queue_file_picker' in this.desktop) {
      await this.desktop.queue_file_picker({ paths })
      return
    }
    throw new AxError(
      'BACKGROUND_UNAVAILABLE',
      'Wayluse file-picker queue requires target="wayluse"',
    )
  }
}

/**
 * BrowserBridgeLike routed exclusively through `wayluse connect`
 * (`WayluseClient.request('browser/request' | 'browser/command')`), never
 * opening a direct Unix socket from Node/Bun.
 */
export class ConnectBrowserBridge implements BrowserBridgeLike {
  private readonly client: WayluseClient

  constructor(client: WayluseClient) {
    this.client = client
  }

  getTabs(): Promise<Array<{ id?: number; title?: string; url?: string; active?: boolean }>> {
    return this.client.request('browser/request', {
      method: 'getTabs',
      params: {},
      includeSession: true,
    })
  }

  getUserTabs(): Promise<Array<{ id?: number; title?: string; url?: string; active?: boolean }>> {
    return this.client.request('browser/request', {
      method: 'getUserTabs',
      params: {},
      includeSession: false,
    })
  }

  createTab(params?: {
    preferredWindowId?: number
  }): Promise<{ id?: number; url?: string; title?: string }> {
    return this.client.request('browser/request', {
      method: 'createTab',
      params: params ?? {},
      includeSession: true,
    })
  }

  claimUserTab(tabId: number): Promise<{ id?: number; url?: string; title?: string }> {
    return this.client.request('browser/request', {
      method: 'claimUserTab',
      params: { tabId },
      includeSession: true,
    })
  }

  executeCdp<T = unknown>(
    tabId: number,
    method: string,
    commandParams: Record<string, unknown> = {},
  ): Promise<T> {
    return this.client.request<T>('browser/request', {
      method: 'executeCdp',
      params: { tabId, method, commandParams },
      includeSession: true,
    })
  }

  moveMouse(tabId: number, x: number, y: number, waitForArrival = false): Promise<unknown> {
    return this.client.request('browser/request', {
      method: 'moveMouse',
      params: { tabId, x, y, waitForArrival },
      includeSession: true,
    })
  }

  startNetworkCapture(tabId: number): Promise<{ tabId: number }> {
    return this.client.request('browser/request', {
      method: 'startNetworkCapture',
      params: { tabId },
      includeSession: false,
    })
  }

  stopNetworkCapture(tabId: number): Promise<NetworkStopResult> {
    return this.client.request('browser/request', {
      method: 'stopNetworkCapture',
      params: { tabId },
      includeSession: false,
    })
  }

  searchNetworkRequests(
    tabId: number,
    filters: NetworkSearchOptions = {},
  ): Promise<NetworkSearchResult> {
    return this.client.request('browser/request', {
      method: 'searchNetworkRequests',
      params: { tabId, ...filters },
      includeSession: false,
    })
  }

  getNetworkRequest(tabId: number, id: string): Promise<Record<string, unknown>> {
    return this.client.request('browser/request', {
      method: 'getNetworkRequest',
      params: { tabId, id },
      includeSession: false,
    })
  }

  sendCommand(command: { type: string; [k: string]: unknown }): Promise<unknown> {
    return this.client.request('browser/command', { command })
  }
}

/**
 * Create a UnifiedControlPlane backed strictly by `wayluse connect` (both
 * desktop windows and browser tabs share one stdio JSON-RPC connection to
 * `wayluse-daemon`).
 */
export function createUnifiedClient(
  options: Omit<SkyCompatibleOptions, 'target'> = {},
): UnifiedControlPlane & { client: WayluseClient; close(): void } {
  const client = new WayluseClient({
    ...(options.socketPath !== undefined ? { socketPath: options.socketPath } : {}),
    ...(options.socketName !== undefined ? { socketName: options.socketName } : {}),
    ...(options.wayluseBin !== undefined ? { wayluseBin: options.wayluseBin } : {}),
  })
  const desktop = createWayluseClient({ ...options, transport: client })
  const browser = new ConnectBrowserBridge(client)
  const plane = new UnifiedControlPlane({ desktop, browser })
  return Object.assign(plane, {
    client,
    close: () => client.close(),
  })
}
