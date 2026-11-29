import { spawn, type ChildProcessWithoutNullStreams } from 'node:child_process'
import { existsSync } from 'node:fs'
import { createRequire } from 'node:module'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'

/** Command interface used by the Sky backend and injected transports. */
export type WayluseTransport = {
  command(line: string): Promise<string>
  request?<T = unknown>(method: string, params?: Record<string, unknown>): Promise<T>
}

export type WayluseClientOptions = {
  /** Explicit ctl socket path passed to `wayluse connect --socket`. */
  socketPath?: string
  /** Socket name (default "wayluse"); resolved to $XDG_RUNTIME_DIR/<name>.ctl. */
  socketName?: string
  /** Reply timeout in milliseconds (default 30000). */
  timeoutMs?: number
  /** Explicit `wayluse` binary path (overrides WAYLUSE_BIN / bundled binary). */
  wayluseBin?: string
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

export function resolveWayluseBin(override?: string, env: NodeJS.ProcessEnv = process.env): string {
  if (override) return override
  if (env.WAYLUSE_BIN) return env.WAYLUSE_BIN

  // Check workspace build output relative to this module (dev / test runs).
  const here = dirname(fileURLToPath(import.meta.url))
  const candidates = [
    resolve(here, '../../../wayluse/target/debug/wayluse'),
    resolve(here, '../../../wayluse/target/release/wayluse'),
    resolve(here, '../../wayluse/target/debug/wayluse'),
    resolve(here, '../../wayluse/target/release/wayluse'),
  ]
  for (const candidate of candidates) {
    if (existsSync(candidate)) return candidate
  }

  try {
    const req = createRequire(import.meta.url)
    return req.resolve(`@nakasyou/wayluse-linux-${process.arch}/bin`)
  } catch {
    return 'wayluse'
  }
}

export class JsonRpcError extends Error {
  readonly code: number
  readonly data?: unknown

  constructor(code: number, message: string, data?: unknown) {
    super(message)
    this.name = 'JsonRpcError'
    this.code = code
    this.data = data
  }
}

interface PendingRpc {
  resolve: (value: unknown) => void
  reject: (error: Error) => void
  timer: ReturnType<typeof setTimeout>
}

/**
 * Wayluse client speaking NDJSON JSON-RPC 2.0 exclusively over a spawned
 * `wayluse connect` child process (stdin/stdout) — never directly touching IPC
 * sockets from JS/TS.
 */
export class WayluseClient implements WayluseTransport {
  readonly socketPath: string
  readonly wayluseBin: string
  private readonly socketName?: string
  private readonly explicitSocketPath?: string
  private readonly timeoutMs: number

  private child: ChildProcessWithoutNullStreams | undefined
  private nextId = 1
  private buf = ''
  private stderrBuf = ''
  private pending = new Map<number, PendingRpc>()
  private listeners = new Map<string, Set<(params: unknown) => void>>()
  private closed = false

  constructor(options: WayluseClientOptions = {}) {
    this.explicitSocketPath = options.socketPath
    this.socketName = options.socketName
    this.socketPath = resolveSocketPath(options)
    this.timeoutMs = options.timeoutMs ?? 30_000
    this.wayluseBin = resolveWayluseBin(options.wayluseBin)
  }

  private setChildRef(active: boolean): void {
    const c = this.child as
      | (ChildProcessWithoutNullStreams & {
          ref?: () => void
          unref?: () => void
        })
      | undefined
    if (!c) return
    const streams = [c, c.stdin, c.stdout, c.stderr] as Array<{
      ref?: () => void
      unref?: () => void
    }>
    for (const s of streams) {
      if (active) s.ref?.()
      else s.unref?.()
    }
  }

  private updateRefState(): void {
    const keepAlive = this.pending.size > 0 || this.listeners.size > 0
    this.setChildRef(keepAlive)
  }

  private ensureProcess(): ChildProcessWithoutNullStreams {
    if (this.closed) {
      throw new Error('WayluseClient is closed')
    }
    if (this.child && this.child.exitCode === null && !this.child.killed) {
      return this.child
    }

    const args = ['connect']
    if (this.explicitSocketPath) {
      args.push('--socket', this.explicitSocketPath)
    } else if (this.socketName) {
      args.push('-n', this.socketName)
    }

    const child = spawn(this.wayluseBin, args, {
      stdio: ['pipe', 'pipe', 'pipe'],
      env: process.env,
    })
    this.child = child
    this.buf = ''
    this.stderrBuf = ''

    child.stdout.setEncoding('utf8')
    child.stdout.on('data', (chunk: string) => {
      this.buf += chunk
      for (;;) {
        const nl = this.buf.indexOf('\n')
        if (nl < 0) break
        const line = this.buf.slice(0, nl).trim()
        this.buf = this.buf.slice(nl + 1)
        if (!line) continue
        this.handleLine(line)
      }
    })

    child.stderr.setEncoding('utf8')
    child.stderr.on('data', (chunk: string) => {
      this.stderrBuf += chunk
      if (this.stderrBuf.length > 8192) {
        this.stderrBuf = this.stderrBuf.slice(-8192)
      }
    })

    const failAll = (reason: string) => {
      this.child = undefined
      for (const [id, p] of this.pending) {
        clearTimeout(p.timer)
        p.reject(new Error(reason))
        this.pending.delete(id)
      }
    }

    child.once('error', (err) => {
      failAll(`failed to start ${this.wayluseBin} connect: ${err.message}`)
    })

    child.once('close', (code, signal) => {
      const detail = this.stderrBuf.trim()
      const why = detail ? detail : `wayluse connect exited (${code ?? signal ?? 'closed'})`
      failAll(why)
    })

    this.updateRefState()
    return child
  }

  private handleLine(line: string): void {
    let msg: unknown
    try {
      msg = JSON.parse(line)
    } catch {
      return
    }
    if (typeof msg !== 'object' || msg === null) return
    const obj = msg as {
      id?: number
      method?: string
      params?: unknown
      result?: unknown
      error?: { code?: number; message?: string; data?: unknown }
    }

    if (typeof obj.method === 'string' && obj.id === undefined) {
      const set = this.listeners.get(obj.method)
      if (set) {
        for (const fn of set) fn(obj.params)
      }
      return
    }

    if (typeof obj.id !== 'number') return
    const p = this.pending.get(obj.id)
    if (!p) return
    this.pending.delete(obj.id)
    clearTimeout(p.timer)
    this.updateRefState()

    if (obj.error) {
      p.reject(
        new JsonRpcError(
          obj.error.code ?? -32000,
          obj.error.message ?? 'wayluse RPC error',
          obj.error.data,
        ),
      )
      return
    }
    p.resolve(obj.result)
  }

  request<T = unknown>(method: string, params: Record<string, unknown> = {}): Promise<T> {
    const child = this.ensureProcess()
    const id = this.nextId++
    const payload = JSON.stringify({ jsonrpc: '2.0', id, method, params }) + '\n'

    return new Promise<T>((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id)
        this.updateRefState()
        reject(new Error(`wayluse connect request ${method} timed out after ${this.timeoutMs}ms`))
      }, this.timeoutMs)

      this.pending.set(id, {
        resolve: (v) => resolve(v as T),
        reject,
        timer,
      })
      this.updateRefState()

      try {
        child.stdin.write(payload)
      } catch (err) {
        this.pending.delete(id)
        clearTimeout(timer)
        this.updateRefState()
        reject(err instanceof Error ? err : new Error(String(err)))
      }
    })
  }

  async command(line: string): Promise<string> {
    try {
      const res = await this.request<{ output?: string }>('wayluse/command', { line })
      if (typeof res?.output === 'string') return res.output
      throw new Error('invalid wayluse RPC response payload')
    } catch (err) {
      if (err instanceof JsonRpcError && err.code === -32000) {
        return `err ${err.message}\n`
      }
      throw err
    }
  }

  onNotification(method: string, listener: (params: unknown) => void): () => void {
    this.ensureProcess()
    let set = this.listeners.get(method)
    if (!set) {
      set = new Set()
      this.listeners.set(method, set)
    }
    set.add(listener)
    this.updateRefState()
    return () => {
      set.delete(listener)
      if (set.size === 0) this.listeners.delete(method)
      this.updateRefState()
    }
  }

  close(): void {
    this.closed = true
    for (const [id, p] of this.pending) {
      clearTimeout(p.timer)
      p.reject(new Error('WayluseClient closed'))
      this.pending.delete(id)
    }
    if (this.child) {
      try {
        this.child.stdin.end()
      } catch {}
      try {
        this.child.kill()
      } catch {}
      this.child = undefined
    }
  }

  [Symbol.asyncDispose](): Promise<void> {
    this.close()
    return Promise.resolve()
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
