/** chrome.debugger-backed CDP manager, mirroring the extension's CDP plumbing.
 *  Forwards debugger events to the host as onCDPEvent/onCDPDetach. */
import type { JsonRpcPeer, OnCdpEventParams } from './protocol/index.ts'

const DEBUGGER_PROTOCOL_VERSION = '1.3'

export class CdpManager {
  private attached = new Map<number, Promise<void>>()
  /** tabId → (targetId → sessionId) for flattened sub-target sessions */
  private sessions = new Map<number, Map<string, string>>()

  constructor(private emitEvent: (method: string, params: unknown) => void) {
    chrome.debugger.onEvent.addListener((source, method, params) => {
      const tabId = source.tabId
      if (method === 'Target.receivedMessageFromTarget') {
        const inner = params as { sessionId?: string; message?: string }
        let parsed: { method?: string; params?: unknown } | undefined
        try {
          parsed = JSON.parse(inner.message ?? '{}') as typeof parsed
        } catch {}
        if (parsed?.method) {
          this.emitEvent('onCDPEvent', {
            source: { tabId, sessionId: inner.sessionId },
            method: parsed.method,
            params: parsed.params,
          } satisfies OnCdpEventParams)
          return
        }
      }
      this.emitEvent('onCDPEvent', {
        source: { tabId },
        method,
        params,
      } satisfies OnCdpEventParams)
    })
    chrome.debugger.onDetach.addListener((source) => {
      const tabId = source.tabId
      if (tabId != null) {
        this.attached.delete(tabId)
        this.sessions.delete(tabId)
      }
      this.emitEvent('onCDPDetach', { source: { tabId } })
    })
  }

  async attach(tabId: number): Promise<void> {
    const existing = this.attached.get(tabId)
    if (existing) return existing
    const promise = chrome.debugger.attach({ tabId }, DEBUGGER_PROTOCOL_VERSION).then(async () => {
      if (typeof chrome.debugger.sendCommand === 'function') {
        await Promise.allSettled([
          chrome.debugger.sendCommand({ tabId }, 'Runtime.enable', {}),
          chrome.debugger.sendCommand({ tabId }, 'Log.enable', {}),
        ])
      }
    })
    this.attached.set(tabId, promise)
    try {
      await promise
    } catch (error) {
      this.attached.delete(tabId)
      throw error
    }
  }

  async detach(tabId: number): Promise<void> {
    this.sessions.delete(tabId)
    if (!this.attached.has(tabId)) return
    this.attached.delete(tabId)
    try {
      await chrome.debugger.detach({ tabId })
    } catch {}
  }

  isAttached(tabId: number): boolean {
    return this.attached.has(tabId)
  }

  async sendCommand<T = unknown>(
    tabId: number,
    method: string,
    commandParams: Record<string, unknown> = {},
    sessionId?: string,
  ): Promise<T> {
    await this.attach(tabId)
    if (sessionId != null) {
      // Route through the flattened session.
      await chrome.debugger.sendCommand({ tabId }, 'Target.sendMessageToTarget', {
        sessionId,
        message: JSON.stringify({ id: 1, method, params: commandParams }),
      })
      return undefined as T
    }
    return (await chrome.debugger.sendCommand({ tabId }, method, commandParams)) as T
  }

  async attachTarget(tabId: number, targetId: string): Promise<string> {
    await this.attach(tabId)
    const result = (await chrome.debugger.sendCommand({ tabId }, 'Target.attachToTarget', {
      targetId,
      flatten: true,
    })) as { sessionId: string }
    let map = this.sessions.get(tabId)
    if (!map) {
      map = new Map()
      this.sessions.set(tabId, map)
    }
    map.set(targetId, result.sessionId)
    return result.sessionId
  }

  async detachTarget(tabId: number, targetId: string): Promise<void> {
    const sessionId = this.sessions.get(tabId)?.get(targetId)
    this.sessions.get(tabId)?.delete(targetId)
    if (sessionId != null) {
      try {
        await chrome.debugger.sendCommand({ tabId }, 'Target.detachFromTarget', { sessionId })
      } catch {}
    }
  }

  sessionIdFor(tabId: number, targetId: string): string | undefined {
    return this.sessions.get(tabId)?.get(targetId)
  }
}

/** Wire a JsonRpcPeer to forward CDP notifications. */
export function bindCdpEvents(peer: JsonRpcPeer): (method: string, params: unknown) => void {
  return (method, params) => {
    if (!peer.closed) peer.sendNotification(method, params)
  }
}
