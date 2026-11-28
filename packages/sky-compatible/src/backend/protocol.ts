import { createConnection } from 'node:net'
import { join } from 'node:path'

/**
 * Minimal transport abstraction over the wayluse control socket.
 * The wire protocol is line based: write `${command}\n`, read the
 * UTF-8 reply until EOF (the daemon closes the connection after every
 * reply, including deferred replies for `screen`, `type`, and `key`).
 */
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

/** Wayluse ctl-socket client speaking the raw line protocol. */
export class WayluseClient implements WayluseTransport {
  readonly socketPath: string
  private readonly timeoutMs: number

  constructor(options: WayluseClientOptions = {}) {
    this.socketPath = resolveSocketPath(options)
    this.timeoutMs = options.timeoutMs ?? 30_000
  }

  command(line: string): Promise<string> {
    return new Promise<string>((resolve, reject) => {
      const socket = createConnection(this.socketPath)
      const chunks: Array<Buffer> = []
      let settled = false
      const fail = (err: Error) => {
        if (settled) return
        settled = true
        socket.destroy()
        reject(err)
      }
      socket.setTimeout(this.timeoutMs)
      socket.once('connect', () => socket.write(`${line}\n`))
      socket.on('data', (chunk: Buffer) => chunks.push(chunk))
      socket.once('timeout', () =>
        fail(new Error(`wayluse ctl reply timed out after ${this.timeoutMs}ms`)),
      )
      socket.once('error', (err) =>
        fail(new Error(`wayluse ctl socket ${this.socketPath}: ${err.message}`)),
      )
      socket.once('end', () => {
        if (settled) return
        settled = true
        resolve(Buffer.concat(chunks).toString('utf8'))
      })
      socket.once('close', () => {
        if (settled) return
        settled = true
        resolve(Buffer.concat(chunks).toString('utf8'))
      })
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
