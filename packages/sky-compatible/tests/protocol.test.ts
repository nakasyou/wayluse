import { once } from 'node:events'
import { mkdtempSync, rmSync } from 'node:fs'
import { createServer, type Server } from 'node:net'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { afterEach, describe, expect, it } from 'vite-plus/test'
import { WayluseClient, resolveSocketPath, run, runLines, runOk } from '../src/backend/protocol.ts'
import type { WayluseTransport } from '../src/backend/protocol.ts'

describe('resolveSocketPath', () => {
  it('prefers the explicit socketPath', () => {
    expect(
      resolveSocketPath(
        { socketPath: '/explicit.ctl', socketName: 'x' },
        { WAYLUSE_SOCK: '/env.ctl' },
      ),
    ).toBe('/explicit.ctl')
  })

  it('falls back to WAYLUSE_SOCK then WAYCTL_SOCK', () => {
    expect(resolveSocketPath({}, { WAYLUSE_SOCK: '/a.ctl' })).toBe('/a.ctl')
    expect(resolveSocketPath({}, { WAYCTL_SOCK: '/b.ctl' })).toBe('/b.ctl')
    expect(resolveSocketPath({}, { WAYLUSE_SOCK: '/a.ctl', WAYCTL_SOCK: '/b.ctl' })).toBe('/a.ctl')
  })

  it('resolves $XDG_RUNTIME_DIR/<name>.ctl', () => {
    expect(resolveSocketPath({ socketName: 'alt' }, { XDG_RUNTIME_DIR: '/run/u' })).toBe(
      '/run/u/alt.ctl',
    )
    expect(resolveSocketPath({}, { XDG_RUNTIME_DIR: '/run/u' })).toBe('/run/u/wayluse.ctl')
  })

  it('defaults to /tmp when XDG_RUNTIME_DIR is unset', () => {
    expect(resolveSocketPath({}, {})).toBe('/tmp/wayluse.ctl')
  })
})

describe('run helpers', () => {
  const t = (reply: string): WayluseTransport => ({
    command: () => Promise.resolve(reply),
  })

  it('run returns raw replies and throws on err', async () => {
    await expect(run(t('ok\n'), 'x')).resolves.toBe('ok\n')
    await expect(run(t("err no conn matching '1'\n"), 'x')).rejects.toThrow(
      "err no conn matching '1'",
    )
  })

  it('runOk strips the ok prefix', async () => {
    await expect(runOk(t('ok\n'), 'x')).resolves.toBe('')
    await expect(runOk(t('ok 800x600\n'), 'x')).resolves.toBe('800x600')
    await expect(
      runOk(t('ok pointer-pending: waiting for Wayland globals\n'), 'x'),
    ).resolves.toContain('pointer-pending')
  })

  it('runOk rejects non-ok replies', async () => {
    await expect(runOk(t('wayland=wayland-0 x11=none\n'), 'display')).rejects.toThrow(
      'unexpected wayluse reply',
    )
  })

  it('runLines stops at the end marker and skips blanks', async () => {
    const reply = 'a=1\n\nb=2\nend\ntrailing\n'
    await expect(runLines(t(reply), 'list')).resolves.toEqual(['a=1', 'b=2'])
  })
})

describe('WayluseClient over a real unix socket', () => {
  const sockets: Array<string> = []
  const servers: Array<Server> = []

  afterEach(() => {
    for (const server of servers.splice(0)) server.close()
    for (const path of sockets.splice(0)) {
      rmSync(path, { force: true })
      rmSync(join(path, '..'), { recursive: true, force: true })
    }
  })

  async function echoServer(respond: (request: unknown) => object): Promise<string> {
    const dir = mkdtempSync(join(tmpdir(), 'wayluse-test-'))
    const path = join(dir, 'test.ctl')
    sockets.push(path)
    const server = createServer((socket) => {
      let buf = Buffer.alloc(0)
      socket.on('data', (chunk: Buffer) => {
        buf = Buffer.concat([buf, chunk])
        if (buf.length < 4 || buf.length < 4 + buf.readUInt32LE()) return
        const request: unknown = JSON.parse(buf.toString('utf8', 4))
        const body = Buffer.from(JSON.stringify(respond(request)))
        const header = Buffer.alloc(4)
        header.writeUInt32LE(body.length)
        socket.write(header.subarray(0, 2))
        setImmediate(() => socket.end(Buffer.concat([header.subarray(2), body])))
      })
    })
    servers.push(server)
    server.listen(path)
    await once(server, 'listening')
    return path
  }

  it('writes framed JSON-RPC and reads a fragmented response', async () => {
    const requests: Array<unknown> = []
    const path = await echoServer((request) => {
      requests.push(request)
      if (requests.length === 1) {
        return { jsonrpc: '2.0', id: 1, result: { output: 'conn=1\nend\n' } }
      }
      if (requests.length === 2) {
        return { jsonrpc: '2.0', id: 1, error: { code: -32000, message: 'no such window' } }
      }
      return { jsonrpc: '2.0', id: 1, result: { output: 'ok\n' } }
    })
    const client = new WayluseClient({ socketPath: path })
    await expect(client.command('list')).resolves.toBe('conn=1\nend\n')
    await expect(run(client, 'focus 3')).rejects.toThrow('no such window')
    await expect(client.command('click 3:10 12 34 right')).resolves.toBe('ok\n')
    expect(requests).toEqual([
      {
        jsonrpc: '2.0',
        id: 1,
        method: 'request',
        params: {
          clientApiVersion: 'WayluseComputerUseIPC-1',
          requestType: 'WayluseIPCListWindowsRequest',
          request: {},
        },
      },
      {
        jsonrpc: '2.0',
        id: 1,
        method: 'request',
        params: {
          clientApiVersion: 'WayluseComputerUseIPC-1',
          requestType: 'WayluseIPCCommandRequest',
          request: { command: 'focus', arguments: ['3'] },
        },
      },
      {
        jsonrpc: '2.0',
        id: 1,
        method: 'request',
        params: {
          clientApiVersion: 'WayluseComputerUseIPC-1',
          requestType: 'ComputerUseIPCAppPerformActionRequest',
          request: {
            app: '3:10',
            action: {
              click: { at: { coordinate: { _0: [12, 34] } }, clickCount: 1, mouseButton: 1 },
            },
          },
        },
      },
    ])
  })

  it('fails clearly when the socket does not exist', async () => {
    const client = new WayluseClient({
      socketPath: '/nonexistent/wayluse.ctl',
    })
    await expect(client.command('list')).rejects.toThrow(
      'wayluse ctl socket /nonexistent/wayluse.ctl',
    )
  })
})
