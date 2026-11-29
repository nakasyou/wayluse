/**
 * NativeTransport — MessageTransport backed by
 * `chrome.runtime.connectNative(name)` with the same reconnect behavior as the
 * ChatGPT extension's GE class: retry every 5s, chrome.alarms keepalive, error
 * classification.
 */
import type { JsonRpcMessage, MessageTransport } from './protocol/index.ts'

const RECONNECT_INTERVAL_MS = 5_000
const KEEPALIVE_ALARM = 'wayluse-keepalive'
const KEEPALIVE_PERIOD_MIN = 0.4

export type NativeHostErrorKind = 'NativeHostRequestError' | 'TimeoutError' | 'ConnectionError'

export class NativeHostError extends Error {
  constructor(
    message: string,
    readonly kind: NativeHostErrorKind,
  ) {
    super(message)
    this.name = kind
  }
}

export class NativeTransport implements MessageTransport {
  private port: chrome.runtime.Port | undefined
  private callback: ((message: JsonRpcMessage) => void) | undefined
  private closeListeners = new Set<(error?: Error, permanent?: boolean) => void>()
  private reconnectTimer: ReturnType<typeof setTimeout> | undefined
  private queue: JsonRpcMessage[] = []
  private closed = false

  constructor(private nativeAppName: string) {
    void chrome.alarms?.create(KEEPALIVE_ALARM, { periodInMinutes: KEEPALIVE_PERIOD_MIN })
    chrome.alarms?.onAlarm.addListener((alarm) => {
      if (alarm.name === KEEPALIVE_ALARM && this.port == null && !this.closed) this.connect()
    })
    this.connect()
  }

  private connect(): void {
    if (this.closed) return
    let port: chrome.runtime.Port
    try {
      port = chrome.runtime.connectNative(this.nativeAppName)
    } catch (error) {
      this.scheduleReconnect(
        new NativeHostError(
          error instanceof Error ? error.message : String(error),
          'ConnectionError',
        ),
      )
      return
    }
    this.port = port
    port.onMessage.addListener((message: JsonRpcMessage) => {
      this.callback?.(message)
    })
    port.onDisconnect.addListener(() => {
      this.port = undefined
      const lastError = chrome.runtime.lastError
      this.scheduleReconnect(
        new NativeHostError(lastError?.message ?? 'native host disconnected', 'ConnectionError'),
      )
    })
    // Flush messages queued while disconnected.
    const pending = this.queue.splice(0)
    for (const message of pending) this.sendMessage(message)
  }

  private scheduleReconnect(error: Error): void {
    for (const listener of this.closeListeners) listener(error, this.closed)
    if (this.closed || this.reconnectTimer != null) return
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = undefined
      this.connect()
    }, RECONNECT_INTERVAL_MS)
  }

  sendMessage(message: JsonRpcMessage): void {
    if (this.closed) return
    const port = this.port
    if (port == null) {
      this.queue.push(message)
      return
    }
    try {
      port.postMessage(message)
    } catch {
      this.queue.push(message)
    }
  }

  setMessageCallback(callback: (message: JsonRpcMessage) => void): void {
    this.callback = callback
  }

  addCloseListener(listener: (error?: Error, permanent?: boolean) => void): () => void {
    this.closeListeners.add(listener)
    return () => {
      this.closeListeners.delete(listener)
    }
  }

  close(): void {
    if (this.closed) return
    this.closed = true
    if (this.reconnectTimer != null) {
      clearTimeout(this.reconnectTimer)
      this.reconnectTimer = undefined
    }
    const port = this.port
    this.port = undefined
    if (port != null) {
      // onDisconnect → scheduleReconnect notifies close listeners as permanent.
      port.disconnect()
    } else {
      for (const listener of this.closeListeners) listener(undefined, true)
    }
  }
}
