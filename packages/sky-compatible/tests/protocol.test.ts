import { spawn } from 'node:child_process'
import { chmodSync, existsSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'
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

describe('WayluseClient over wayluse connect stdio', () => {
  const tempDirs: Array<string> = []
  const clients: Array<WayluseClient> = []

  afterEach(() => {
    for (const c of clients.splice(0)) c.close()
    for (const d of tempDirs.splice(0)) {
      rmSync(d, { recursive: true, force: true })
    }
  })

  function fakeWayluseBin(scriptBody: string): string {
    const dir = mkdtempSync(join(tmpdir(), 'wayluse-connect-test-'))
    tempDirs.push(dir)
    const bin = join(dir, 'wayluse-fake')
    writeFileSync(bin, `#!/usr/bin/env node\n${scriptBody}`, 'utf8')
    chmodSync(bin, 0o755)
    return bin
  }

  it('spawns wayluse connect, exchanges NDJSON RPC, and delivers notifications', async () => {
    const bin = fakeWayluseBin(`
      const argvFile = ${JSON.stringify(join(tmpdir(), `wayluse-argv-${process.pid}.json`))};
      let buf = '';
      process.stdin.setEncoding('utf8');
      process.stdin.on('data', (chunk) => {
        buf += chunk;
        for (;;) {
          const nl = buf.indexOf('\\n');
          if (nl < 0) break;
          const line = buf.slice(0, nl).trim();
          buf = buf.slice(nl + 1);
          if (!line) continue;
          const req = JSON.parse(line);
          if (req.params.line === 'list') {
            process.stdout.write(JSON.stringify({ jsonrpc: '2.0', id: req.id, result: { output: 'conn=1\\nend\\n' } }) + '\\n');
          } else if (req.params.line === 'focus 3') {
            process.stdout.write(JSON.stringify({ jsonrpc: '2.0', id: req.id, error: { code: -32000, message: 'no such window' } }) + '\\n');
          } else {
            process.stdout.write(JSON.stringify({ jsonrpc: '2.0', method: 'browser/event', params: { argv: process.argv.slice(2) } }) + '\\n');
            process.stdout.write(JSON.stringify({ jsonrpc: '2.0', id: req.id, result: { output: 'ok\\n' } }) + '\\n');
          }
        }
      });
    `)

    const client = new WayluseClient({ wayluseBin: bin, socketPath: '/tmp/custom.ctl' })
    clients.push(client)

    const events: Array<unknown> = []
    client.onNotification('browser/event', (p) => events.push(p))

    await expect(client.command('list')).resolves.toBe('conn=1\nend\n')
    await expect(run(client, 'focus 3')).rejects.toThrow('no such window')
    await expect(client.command('click 3:10 12 34 right')).resolves.toBe('ok\n')
    expect(events).toEqual([{ argv: ['connect', '--socket', '/tmp/custom.ctl'] }])
  })

  it('propagates stderr when wayluse connect exits because daemon socket is missing', async () => {
    const bin = fakeWayluseBin(`
      process.stderr.write('wayluse connect: failed to connect to /nonexistent/wayluse.ctl: No such file\\n');
      process.exit(1);
    `)
    const client = new WayluseClient({
      wayluseBin: bin,
      socketPath: '/nonexistent/wayluse.ctl',
    })
    clients.push(client)
    await expect(client.command('list')).rejects.toThrow('/nonexistent/wayluse.ctl')
  })

  it('connects end-to-end to real Rust wayluse daemon via wayluse connect', async () => {
    const here = dirname(fileURLToPath(import.meta.url))
    const realBin = resolve(here, '../../wayluse/target/debug/wayluse')
    if (!existsSync(realBin)) return

    const dir = `/tmp/wl-e2e-${process.pid}-${Date.now() % 100000}`
    tempDirs.push(dir)
    const sockPath = `${dir}/wayluse.ctl`
    const daemon = spawn(
      realBin,
      [
        'daemon',
        '--no-wayland',
        '--socket',
        sockPath,
        '--browser-socket',
        `${dir}/no-browser.sock`,
      ],
      { stdio: ['ignore', 'ignore', 'pipe'] },
    )
    try {
      for (let i = 0; i < 60; i += 1) {
        if (existsSync(sockPath)) break
        await new Promise((r) => setTimeout(r, 25))
      }
      const client = new WayluseClient({ wayluseBin: realBin, socketPath: sockPath })
      clients.push(client)

      const hello = await client.request<{ version: string; waylandAvailable: boolean }>(
        'wayluse/hello',
      )
      expect(hello.version).toBe('wayluse-daemon-1')
      expect(hello.waylandAvailable).toBe(false)

      const surfaces = await client.request<{ ok: boolean; surfaces: unknown[] }>('ax/surfaces')
      expect(surfaces.ok).toBe(true)
      expect(surfaces.surfaces).toEqual([])
    } finally {
      daemon.kill()
    }
  })
})
