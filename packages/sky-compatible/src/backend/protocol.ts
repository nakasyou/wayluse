import { createConnection } from 'node:net'
import { join } from 'node:path'

const API_VERSION = 'WayluseComputerUseIPC-1'
const FRAME_LIMIT = 128 * 1024

/** Command interface used by the Sky backend and injected transports. */
export type WayluseTransport = {
  command(line: string): Promise<string>
}

export type WayluseClientOptions = {
  /** Explicit ctl socket path. Overrides every other resolution step. */
  socketPath?: string
  /** Socket name (default "wayluse"); resolved to $XDG_RUNTIME_DIR/<name>.ctl. */
  socketName?: string
  /** Reply timeout in milliseconds (default 30000). */
  timeoutMs?: number
}

export function resolveSocketPath(
  options: { socketPath?: string; socketName?: string } = {},
  env: NodeJS.ProcessEnv = process.env,
): string {
  if (options.socketPath) return options.socketPath
  if (env.WAYLUSE_SOCK) return env.WAYLUSE_SOCK
  if (env.WAYCTL_SOCK) return env.WAYCTL_SOCK
  const dir = env.XDG_RUNTIME_DIR || '/tmp'
  return join(dir, `${options.socketName ?? 'wayluse'}.ctl`)
}

function commandPayload(line: string) {
  if (line === 'list') return { requestType: 'WayluseIPCListWindowsRequest', request: {} }
  const [command, ...args] = line.split(' ')
  const [app, x, y, button, ...extra] = args
  if (
    (command === 'click' || command === 'doubleclick') &&
    app &&
    !/\s/.test(app) &&
    x !== undefined &&
    y !== undefined &&
    /^[+-]?\d+$/.test(x) &&
    /^[+-]?\d+$/.test(y) &&
    extra.length === 0
  ) {
    const point = [Number(x), Number(y)]
    const mouseButton = ['left', 'right', 'middle'].indexOf(button?.toLowerCase() ?? 'left')
    if (mouseButton >= 0 && point.every((n) => n >= -2147483648 && n <= 2147483647)) {
      return {
        requestType: 'ComputerUseIPCAppPerformActionRequest',
        request: {
          app,
          action: {
            click: {
              at: { coordinate: { _0: point } },
              clickCount: command === 'click' ? 1 : 2,
              mouseButton,
            },
          },
        },
      }
    }
  }
  if (app && !/\s/.test(app) && x) {
    const action =
      command === 'key' && y === undefined && !/\s/.test(x)
        ? { pressKey: { _0: x } }
        : command === 'type'
          ? { type: { _0: args.slice(1).join(' ') } }
          : undefined
    if (action)
      return { requestType: 'ComputerUseIPCAppPerformActionRequest', request: { app, action } }
  }
  return { requestType: 'WayluseIPCCommandRequest', request: { command, arguments: args } }
}

/** Wayluse ctl-socket client speaking framed JSON-RPC. */
export class WayluseClient implements WayluseTransport {
  readonly socketPath: string
  private readonly timeoutMs: number

  constructor(options: WayluseClientOptions = {}) {
    this.socketPath = resolveSocketPath(options)
    this.timeoutMs = options.timeoutMs ?? 30_000
  }

  command(line: string): Promise<string> {
    const body = Buffer.from(
      JSON.stringify({
        jsonrpc: '2.0',
        id: 1,
        method: 'request',
        params: {
          clientApiVersion: API_VERSION,
          ...commandPayload(line),
        },
      }),
    )
    if (body.length > FRAME_LIMIT) return Promise.reject(new Error('wayluse RPC request too large'))
    const header = Buffer.alloc(4)
    header.writeUInt32LE(body.length)

    return new Promise<string>((resolve, reject) => {
      const socket = createConnection(this.socketPath)
      const chunks: Array<Buffer> = []
      let received = 0
      let frameLength: number | undefined
      const finish = (error: Error | null, output = '') => {
        socket.destroy()
        if (error) reject(error)
        else resolve(output)
      }
      socket.setTimeout(this.timeoutMs)
      socket.once('connect', () => socket.write(Buffer.concat([header, body])))
      socket.on('data', (chunk: Buffer) => {
        chunks.push(chunk)
        received += chunk.length
        if (frameLength === undefined && received >= 4) {
          frameLength = Buffer.concat(chunks, received).readUInt32LE()
          if (frameLength === 0 || frameLength > FRAME_LIMIT) {
            finish(new Error('invalid wayluse RPC frame length'))
            return
          }
        }
        if (frameLength === undefined || received < frameLength + 4) return

        try {
          if (received !== frameLength + 4) throw new Error('unexpected trailing RPC data')
          const message: unknown = JSON.parse(Buffer.concat(chunks, received).toString('utf8', 4))
          if (
            typeof message !== 'object' ||
            message === null ||
            !('jsonrpc' in message) ||
            message.jsonrpc !== '2.0' ||
            !('id' in message) ||
            message.id !== 1
          ) {
            throw new Error('invalid wayluse RPC response envelope')
          }
          if ('error' in message) {
            const { error } = message
            if (
              !('result' in message) &&
              typeof error === 'object' &&
              error !== null &&
              'code' in error &&
              Number.isInteger(error.code) &&
              'message' in error &&
              typeof error.message === 'string'
            ) {
              finish(null, `err ${error.message}\n`)
              return
            }
          } else if ('result' in message) {
            const { result } = message
            if (
              typeof result === 'object' &&
              result !== null &&
              'output' in result &&
              typeof result.output === 'string'
            ) {
              finish(null, result.output)
              return
            }
          }
          throw new Error('invalid wayluse RPC response payload')
        } catch (error) {
          finish(error instanceof Error ? error : new Error('invalid wayluse RPC response'))
        }
      })
      socket.once('timeout', () =>
        finish(new Error(`wayluse ctl reply timed out after ${this.timeoutMs}ms`)),
      )
      socket.once('error', (err) =>
        finish(new Error(`wayluse ctl socket ${this.socketPath}: ${err.message}`)),
      )
      socket.once('end', () => finish(new Error('incomplete wayluse RPC reply')))
    })
  }
}

/**
 * Run a command and return the raw reply. Replies starting with
 * "err " throw; everything else (ok, ok pointer-pending: ..., data
 * replies such as `wayland=.. x11=..`, and `end`-terminated lists)
 * is returned verbatim.
 */
export async function run(transport: WayluseTransport, line: string): Promise<string> {
  const reply = await transport.command(line)
  if (reply.startsWith('err ')) throw new Error(reply.trim())
  return reply
}

/**
 * Run a command expected to answer `ok`, `ok <w>x<h>`, or the
 * non-fatal `ok pointer-pending: ...` variant. Returns the text
 * after the `ok` prefix ("" for a bare ok).
 */
export async function runOk(transport: WayluseTransport, line: string): Promise<string> {
  const reply = await run(transport, line)
  if (!reply.startsWith('ok')) {
    throw new Error(`unexpected wayluse reply to "${line}": ${reply.trim()}`)
  }
  return reply.slice(2).trim()
}

/**
 * Run a command whose reply is a list of lines terminated by a
 * bare "end" line (`list`, `toplevels`, `pointer list`).
 */
export async function runLines(transport: WayluseTransport, line: string): Promise<Array<string>> {
  const reply = await run(transport, line)
  const lines = reply.split('\n')
  const out: Array<string> = []
  for (const l of lines) {
    if (l === 'end') break
    if (l === '') continue
    out.push(l)
  }
  return out
}
