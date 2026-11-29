/**
 * JSON-RPC 2.0 peer over a message transport — mirrors the RpcPeer used by the
 * OpenAI browser extension and app-server bridge.
 *
 * Wire shapes:
 *   request      {"jsonrpc":"2.0","id":<int>,"method":<str>,"params":<obj>}
 *   notification {"jsonrpc":"2.0","method":<str>,"params":<obj>}      (no id)
 *   result       {"jsonrpc":"2.0","id":<int>,"result":<any>}
 *   error        {"jsonrpc":"2.0","id":<int>,"error":{"code":<-1|1>,"message":<str>,"data"?}}
 *
 * - Requests sent by this peer use incrementing integer ids starting at 1.
 * - Transport-level host requests use string ids "native-host:<n>" (see
 *   native-host.ts) and are kept out of this peer's id space.
 * - Incoming messages with `method` and no `id` are events; messages with `id`
 *   and no `method` are responses.
 */
export interface JsonRpcRequest {
  jsonrpc: '2.0'
  id: number | string
  method: string
  params?: unknown
  type?: 'control'
}

export interface JsonRpcNotification {
  jsonrpc: '2.0'
  method: string
  params?: unknown
  type?: 'control'
}

export interface JsonRpcSuccess {
  jsonrpc: '2.0'
  id: number | string
  result: unknown
}

export interface JsonRpcFailure {
  jsonrpc: '2.0'
  id: number | string
  error: { code: number; message: string; data?: unknown }
}

export type JsonRpcMessage = JsonRpcRequest | JsonRpcNotification | JsonRpcSuccess | JsonRpcFailure

export interface MessageTransport {
  sendMessage(message: JsonRpcMessage): void
  setMessageCallback(callback: (message: JsonRpcMessage) => void): void
  /**
   * `permanent` distinguishes a final close (true) from a transient drop the
   * transport will recover from on its own (false). Transports that never
   * reconnect may omit the flag — it is treated as a permanent close.
   */
  addCloseListener?(listener: (error?: Error, permanent?: boolean) => void): () => void
  close?(): void | Promise<void>
}

export const NO_HANDLER = -1
export const HANDLER_ERROR = 1

interface PendingRequest {
  resolve: (result: unknown) => void
  reject: (error: unknown) => void
}

type RequestHandler = (params: unknown) => unknown
type EventListener = (params: unknown) => void

export class JsonRpcPeer {
  closed = false
  protected nextId = 1
  protected pendingRequests = new Map<number, PendingRequest>()
  protected requestHandlers = new Map<string, RequestHandler>()
  protected eventHandlers = new Map<string, EventListener[]>()

  constructor(protected transport: MessageTransport) {
    this.transport.setMessageCallback((message) => {
      void this.handleIncomingMessage(message)
    })
    this.transport.addCloseListener?.((error, permanent) => {
      if (permanent !== false) this.closed = true
      this.rejectPendingRequests(error?.message ?? 'transport closed before response')
    })
  }

  registerRequestHandlerObject(target: object): void {
    const names = [
      ...Object.getOwnPropertyNames(target),
      ...Object.getOwnPropertyNames(Object.getPrototypeOf(target)),
    ]
    for (const name of names) {
      if (name === 'constructor') continue
      const value = (target as Record<string, unknown>)[name]
      if (typeof value === 'function') {
        this.registerRequestHandler(name, (value as RequestHandler).bind(target))
      }
    }
  }

  registerRequestHandler(method: string, handler: RequestHandler): void {
    this.requestHandlers.set(method, handler)
  }

  addEventListener(method: string, listener: EventListener): void {
    const key = method.toString()
    const listeners = this.eventHandlers.get(key) ?? []
    listeners.push(listener)
    this.eventHandlers.set(key, listeners)
  }

  removeEventListener(method: string, listener: EventListener): void {
    const key = method.toString()
    const listeners = this.eventHandlers.get(key) ?? []
    this.eventHandlers.set(
      key,
      listeners.filter((entry) => entry !== listener),
    )
  }

  sendNotification(method: string, params?: unknown): void {
    this.transport.sendMessage({
      jsonrpc: '2.0',
      method,
      ...(params === undefined ? {} : { params }),
    })
  }

  sendRequest(method: string, params?: unknown): Promise<unknown> {
    if (this.closed) return Promise.reject(new Error('peer closed'))
    const id = this.nextId++
    return new Promise((resolve, reject) => {
      this.pendingRequests.set(id, { resolve, reject })
      try {
        this.transport.sendMessage({
          jsonrpc: '2.0',
          id,
          method: method.toString(),
          ...(params === undefined ? {} : { params }),
        })
      } catch (error) {
        this.pendingRequests.delete(id)
        reject(error instanceof Error ? error : new Error(String(error)))
      }
    })
  }

  async handleIncomingMessage(message: JsonRpcMessage): Promise<void> {
    if ('method' in message) {
      await this.handleIncomingRequest(message as JsonRpcRequest | JsonRpcNotification)
      return
    }
    if (!('id' in message) || message.id === undefined) return
    const pending = this.pendingRequests.get(message.id as number)
    if (!pending) return
    this.pendingRequests.delete(message.id as number)
    if ('error' in message) {
      pending.reject(message.error?.message ?? 'Something went wrong')
      return
    }
    pending.resolve((message as JsonRpcSuccess).result)
  }

  protected rejectPendingRequests(message: string): void {
    for (const pending of this.pendingRequests.values()) pending.reject(message)
    this.pendingRequests.clear()
  }

  protected async handleIncomingRequest(
    message: JsonRpcRequest | JsonRpcNotification,
  ): Promise<void> {
    if (!('id' in message) || message.id === undefined) {
      const listeners = this.eventHandlers.get(message.method ?? '') ?? []
      for (const listener of listeners) listener(message.params)
      return
    }
    const handler = this.requestHandlers.get(message.method ?? '')
    if (!handler) {
      this.transport.sendMessage({
        jsonrpc: '2.0',
        id: message.id,
        error: { code: NO_HANDLER, message: `No handler registered for method: ${message.method}` },
      })
      return
    }
    try {
      const result = await handler(message.params)
      if (this.closed) return
      this.transport.sendMessage({ jsonrpc: '2.0', id: message.id, result })
    } catch (error) {
      if (this.closed) return
      this.transport.sendMessage({
        jsonrpc: '2.0',
        id: message.id,
        error: {
          code: HANDLER_ERROR,
          message: error instanceof Error ? error.message : String(error),
        },
      })
    }
  }
}

/**
 * Splits one transport into a "browser" channel and a "control" channel.
 * Outgoing control messages are stamped with `"type":"control"`; incoming
 * messages are routed by the presence of that member.
 */
export function demuxChannels(transport: MessageTransport): {
  browserTransport: MessageTransport
  controlTransport: MessageTransport
} {
  const callbacks: Partial<Record<'browser' | 'control', (m: JsonRpcMessage) => void>> = {}
  const wrap = (channel: 'browser' | 'control'): MessageTransport => ({
    addCloseListener: transport.addCloseListener?.bind(transport),
    close: transport.close?.bind(transport),
    sendMessage: (message) =>
      transport.sendMessage(channel === 'control' ? { ...message, type: 'control' } : message),
    setMessageCallback(callback) {
      callbacks[channel] = callback
    },
  })
  transport.setMessageCallback((message) => {
    callbacks[(message as { type?: string }).type === 'control' ? 'control' : 'browser']?.(message)
  })
  return { browserTransport: wrap('browser'), controlTransport: wrap('control') }
}
