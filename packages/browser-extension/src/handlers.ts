/**
 * SessionApi — the extension-side handler object (the pE equivalent in the
 * ChatGPT extension). Methods receive params with session fields merged in
 * ({...methodParams, session_id, turn_id, ...}).
 */
import type {
  BrowserRuntimeInfo,
  CapabilityInfo,
  Command,
  CommandType,
  SessionParams,
} from './protocol/index.ts'
import type { CdpManager } from './cdp.ts'
import { CommandExecutor } from './commands.ts'
import type { CursorOverlay } from './cursor-overlay.ts'
import { NetworkCapture } from './network-capture.ts'
import type { SessionRegistry } from './sessions.ts'

const EXTENSION_VERSION = '0.1.0'

const BROWSER_CAPABILITIES: CapabilityInfo[] = [
  { id: 'visibility', description: 'Query or change window visibility of browser-owned tabs' },
  { id: 'viewport', description: 'Set or reset the viewport size of browser-owned windows' },
  { id: 'management', description: 'Manage other extensions for automation' },
]
const TAB_CAPABILITIES: CapabilityInfo[] = [
  { id: 'webmcp', description: 'WebMCP tool listing and invocation' },
]

function params<T extends object>(p: unknown): T & SessionParams {
  return (p ?? {}) as T & SessionParams
}

export class SessionApi {
  private nextCursorMoveSequence = 1
  private networkCapture = new NetworkCapture()

  constructor(
    private cdp: CdpManager,
    private sessions: SessionRegistry,
    private executor: CommandExecutor,
    private cursor: CursorOverlay,
  ) {}

  startNetworkCapture(p: unknown) {
    return this.networkCapture.start(p)
  }

  stopNetworkCapture(p: unknown) {
    return this.networkCapture.stop(p)
  }

  searchNetworkRequests(p: unknown) {
    return this.networkCapture.search(p)
  }

  getNetworkRequest(p: unknown) {
    return this.networkCapture.get(p)
  }

  // -- transport/session basics ------------------------------------------------

  ping(): 'pong' {
    return 'pong'
  }

  getInfo(): BrowserRuntimeInfo {
    return {
      family: 'chromium',
      name: 'wayluse Browser Bridge',
      version: EXTENSION_VERSION,
      type: 'extension',
      apiSupportOverrides: {},
      agentRequestHeaderEnabled: false,
      requestHeadersVersion: 1,
      capabilities: {
        browser: BROWSER_CAPABILITIES.map((info) => ({
          ...info,
          commands: [
            `browser_${info.id === 'visibility' ? 'visibility_get' : info.id === 'viewport' ? 'viewport_set' : 'management_call'}`,
          ],
        })),
        tab: TAB_CAPABILITIES,
      },
      metadata: {
        extensionId: chrome.runtime.id,
        extensionInstanceId: `wayluse-${chrome.runtime.id}`,
      },
    }
  }

  private resolveSession(p: SessionParams): void {
    if (typeof p.session_id !== 'string' || p.session_id.length === 0) {
      throw new Error('Missing required browser session_id')
    }
    if (typeof p.turn_id !== 'string' || p.turn_id.length === 0) {
      throw new Error('Missing required browser turn_id')
    }
    this.sessions.resolve(p.session_id, p.turn_id, p.session_context ?? 'live')
  }

  // -- tabs ---------------------------------------------------------------------

  async getTabs(p: unknown): Promise<chrome.tabs.Tab[]> {
    this.resolveSession(params(p))
    return chrome.tabs.query({})
  }

  async getUserTabs(p: unknown): Promise<chrome.tabs.Tab[]> {
    const { query, limit } = params<{ query?: string; limit?: number }>(p)
    let tabs = await chrome.tabs.query({})
    if (query) {
      const q = query.toLowerCase()
      tabs = tabs.filter(
        (t) => t.title?.toLowerCase().includes(q) || t.url?.toLowerCase().includes(q),
      )
    }
    if (limit != null) tabs = tabs.slice(0, limit)
    return tabs
  }

  async getUserHistory(p: unknown): Promise<{ items: unknown[] }> {
    const { queries, limit, from, to } = params<{
      queries?: string[]
      limit?: number
      from?: string
      to?: string
    }>(p)
    const texts = queries?.length ? queries : ['']
    const items: unknown[] = []
    for (const text of texts) {
      const results = await chrome.history.search({
        text,
        maxResults: limit ?? 100,
        startTime: from != null ? Date.parse(from) : 0,
        endTime: to != null ? Date.parse(to) : undefined,
      })
      for (const item of results) items.push(item)
    }
    return { items }
  }

  async getTabContext(p: unknown): Promise<unknown> {
    const { tabId } = params<{ tabId?: number }>(p)
    const tab =
      tabId != null
        ? await chrome.tabs.get(tabId)
        : (await chrome.tabs.query({ active: true, currentWindow: true }))[0]
    if (tab == null) throw new Error('No active tab')
    return {
      kind: 'text',
      text: `${tab.title ?? ''}\n${tab.url ?? ''}`,
      title: tab.title ?? '',
      truncated: false,
      url: tab.url ?? '',
    }
  }

  async executeTabRead(p: unknown): Promise<unknown> {
    const { tabId } = params<{ tabId: number }>(p)
    const [result] = await chrome.scripting.executeScript({
      target: { tabId },
      func: () => document.documentElement.innerText,
    })
    return { text: result?.result ?? '' }
  }

  async getBookmarks(): Promise<unknown> {
    return { bookmarks: await chrome.bookmarks.getTree() }
  }

  async getRecentlyClosedSessions(p: unknown): Promise<unknown> {
    const { limit } = params<{ limit?: number }>(p)
    return { sessions: await chrome.sessions.getRecentlyClosed({ maxResults: limit ?? 25 }) }
  }

  async getTopSites(): Promise<unknown> {
    return { sites: await chrome.topSites.get() }
  }

  async createNotification(p: unknown): Promise<{ notificationId: string }> {
    const n = params<{
      title: string
      message: string
      iconUrl?: string
      buttons?: Array<{ title: string }>
    }>(p)
    const notificationId = await chrome.notifications.create({
      type: 'basic',
      iconUrl: n.iconUrl ?? 'icon.png',
      title: n.title,
      message: n.message,
      buttons: n.buttons,
    })
    return { notificationId }
  }

  async createTab(p: unknown): Promise<chrome.tabs.Tab> {
    const parsed = params<{ preferredWindowId?: number; url?: string }>(p)
    this.resolveSession(parsed)
    const tab = await chrome.tabs.create({
      windowId: parsed.preferredWindowId,
      url: parsed.url ?? 'about:blank',
      active: false,
    })
    this.claim(tab, parsed)
    return tab
  }

  async claimUserTab(p: unknown): Promise<chrome.tabs.Tab> {
    const parsed = params<{ tabId: number }>(p)
    this.resolveSession(parsed)
    const tab = await chrome.tabs.get(parsed.tabId)
    this.claim(tab, parsed)
    return tab
  }

  private claim(tab: chrome.tabs.Tab, p: SessionParams): void {
    if (tab.id == null) return
    const turn = this.sessions.turn(p.session_id!, p.turn_id!)
    turn?.claimedTabs.set(tab.id, { tabId: tab.id })
  }

  async markTab(p: unknown): Promise<Record<string, never>> {
    const parsed = params<{ tabId: number; status: 'handoff' | 'deliverable' }>(p)
    this.resolveSession(parsed)
    const turn = this.sessions.turn(parsed.session_id!, parsed.turn_id!)
    const claimed = turn?.claimedTabs.get(parsed.tabId) ?? { tabId: parsed.tabId }
    claimed.status = parsed.status
    turn?.claimedTabs.set(parsed.tabId, claimed)
    return {}
  }

  async finalizeTabs(p: unknown): Promise<Record<string, never>> {
    const parsed = params<{ keep: number[] }>(p)
    this.resolveSession(parsed)
    const keep = new Set(parsed.keep)
    for (const tabId of this.sessions.claimedTabIds(parsed.session_id!, parsed.turn_id!)) {
      if (!keep.has(tabId)) {
        try {
          await chrome.tabs.remove(tabId)
        } catch {}
      }
    }
    return {}
  }

  async nameSession(p: unknown): Promise<Record<string, never>> {
    const parsed = params<{ name: string }>(p)
    if (typeof parsed.session_id !== 'string')
      throw new Error('Missing required browser session_id')
    this.sessions.nameSession(parsed.session_id, parsed.name)
    return {}
  }

  async turnEnded(p: unknown): Promise<Record<string, never>> {
    const parsed = params(p)
    if (parsed.session_id != null && parsed.turn_id != null) {
      this.sessions.endTurn(parsed.session_id, parsed.turn_id)
    }
    return {}
  }

  async focusTab(p: unknown): Promise<boolean> {
    const { tabId } = params<{ tabId: number }>(p)
    const tab = await chrome.tabs.get(tabId)
    if (tab.windowId != null) {
      await chrome.windows.update(tab.windowId, { focused: true })
    }
    await chrome.tabs.update(tabId, { active: true })
    return true
  }

  async getCommittedTabUrl(p: unknown): Promise<string> {
    const { tabId } = params<{ tabId: number }>(p)
    const tab = await chrome.tabs.get(tabId)
    if (tab.url == null || tab.url.length === 0) throw new Error('No committed URL')
    if (tab.url.startsWith('chrome-error://')) throw new Error('Tab is on an error page')
    return tab.url
  }

  // -- CDP -----------------------------------------------------------------------

  async executeCdp(p: unknown): Promise<unknown> {
    const parsed = params<{
      tabId: number
      method: string
      commandParams?: Record<string, unknown>
      targetId?: string
    }>(p)
    const sessionId =
      parsed.targetId != null ? this.cdp.sessionIdFor(parsed.tabId, parsed.targetId) : undefined
    return this.cdp.sendCommand(parsed.tabId, parsed.method, parsed.commandParams ?? {}, sessionId)
  }

  async attach(p: unknown): Promise<Record<string, never>> {
    await this.cdp.attach(params<{ tabId: number }>(p).tabId)
    return {}
  }

  async attachTarget(p: unknown): Promise<{ sessionId: string }> {
    const parsed = params<{ tabId: number; targetId: string }>(p)
    return { sessionId: await this.cdp.attachTarget(parsed.tabId, parsed.targetId) }
  }

  async detach(p: unknown): Promise<Record<string, never>> {
    await this.cdp.detach(params<{ tabId: number }>(p).tabId)
    return {}
  }

  async detachTarget(p: unknown): Promise<Record<string, never>> {
    const parsed = params<{ tabId: number; targetId: string }>(p)
    await this.cdp.detachTarget(parsed.tabId, parsed.targetId)
    return {}
  }

  async attachBrowserUseNetworkPolicy(): Promise<Record<string, never>> {
    return {}
  }

  async detachBrowserUseNetworkPolicy(): Promise<Record<string, never>> {
    return {}
  }

  // -- misc ----------------------------------------------------------------------

  /**
   * moveMouse — the virtual agent pointer. Params mirror the real extension:
   * {tabId, x, y, waitForArrival?, session_id, turn_id}. The content overlay
   * springs toward the point and reports AGENT_CURSOR_ARRIVED with the
   * moveSequence; when waitForArrival !== false we hold the response until
   * arrival (or timeout).
   */
  async moveMouse(p: unknown): Promise<Record<string, never>> {
    const parsed = params<{
      tabId: number
      x: number
      y: number
      waitForArrival?: boolean
      animateMovement?: boolean
    }>(p)
    this.resolveSession(parsed)
    const moveSequence = this.nextCursorMoveSequence++
    const waiter =
      parsed.waitForArrival !== false
        ? this.cursor.createArrivalWaiter(
            parsed.tabId,
            moveSequence,
            parsed.session_id!,
            parsed.turn_id!,
          )
        : null
    const delivered = await this.cursor.setState(parsed.tabId, {
      cursor: {
        visible: true,
        x: parsed.x,
        y: parsed.y,
        moveSequence,
      },
      isVisible: true,
      sessionId: parsed.session_id ?? null,
      turnId: parsed.turn_id ?? null,
      animateMovement: parsed.animateMovement !== false,
    })
    if (waiter != null) {
      if (!delivered) {
        waiter.cancel()
      } else {
        try {
          await waiter.promise
        } catch {}
      }
    }
    return {}
  }

  /** notifyCursorArrived — resolves any pending moveMouse arrival waiter. */
  async notifyCursorArrived(p: unknown): Promise<Record<string, never>> {
    const parsed = params<{
      moveSequence: number
      sessionId: string
      turnId: string
    }>(p)
    if (Number.isInteger(parsed.moveSequence)) {
      this.cursor.resolveArrival(parsed.moveSequence, parsed.sessionId, parsed.turnId)
    }
    return {}
  }

  async allowDownload(): Promise<Record<string, never>> {
    return {}
  }

  async setBlobDownloadOrigin(): Promise<Record<string, never>> {
    return {}
  }

  async browserAuthNewTargetProtection(): Promise<Record<string, never>> {
    return {}
  }

  /** Capability commands (browser_visibility_*, viewport, management, webmcp). */
  async executeUnhandledCommand(p: unknown): Promise<unknown> {
    const command = params<Record<string, unknown> & { type: CommandType }>(p)
    return this.executor.execute(command as Command)
  }

  /** Generic command entrypoint for the 94-command surface. */
  async command(p: unknown): Promise<unknown> {
    const command = params<Record<string, unknown> & { type: CommandType }>(p)
    return this.executor.execute(command as Command)
  }

  // -- SIWC grants (unsupported in this implementation) --------------------------

  async getSiwcAccountContext(): Promise<never> {
    throw new Error('SIWC grants are not supported by this extension')
  }

  async issueSiwcBrowserGrant(): Promise<never> {
    throw new Error('SIWC grants are not supported by this extension')
  }

  async installSiwcBrowserGrantCookie(): Promise<never> {
    throw new Error('SIWC grants are not supported by this extension')
  }
}
