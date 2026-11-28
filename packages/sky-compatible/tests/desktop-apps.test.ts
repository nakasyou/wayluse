import { mkdtempSync, rmSync, writeFileSync, mkdirSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { afterEach, describe, expect, it } from 'vite-plus/test'
import {
  desktopAppDirs,
  launchApp,
  listApps,
  parseDesktopFile,
  parseExecLine,
  scanDesktopEntries,
} from '../src/backend/desktop-apps.ts'
import { fakeRunner, fakeSpawn, fakeTransport } from './helpers.ts'

const dirs: Array<string> = []
afterEach(() => {
  for (const dir of dirs.splice(0)) rmSync(dir, { recursive: true, force: true })
})

function desktopDir(files: Record<string, string>): string {
  const dir = mkdtempSync(join(tmpdir(), 'sky-apps-'))
  dirs.push(dir)
  for (const [name, content] of Object.entries(files)) {
    writeFileSync(join(dir, name), content)
  }
  return dir
}

const FOOT = `[Desktop Entry]
Type=Application
Name=Foot
Exec=foot --title "main term" %F
StartupWMClass=foot
`

describe('parseDesktopFile', () => {
  it('parses a valid application entry', () => {
    const entry = parseDesktopFile(FOOT, '/apps/foot.desktop')
    expect(entry).toMatchObject({
      id: 'foot',
      name: 'Foot',
      exec: 'foot --title "main term" %F',
      startupWmClass: 'foot',
    })
  })

  it('skips non-Application, NoDisplay, Hidden, and incomplete entries', () => {
    for (const body of [
      '[Desktop Entry]\nType=Link\nName=X\nExec=x\n',
      '[Desktop Entry]\nType=Application\nNoDisplay=true\nName=X\nExec=x\n',
      '[Desktop Entry]\nType=Application\nHidden=true\nName=X\nExec=x\n',
      '[Desktop Entry]\nType=Application\nExec=x\n',
      '[Desktop Entry]\nType=Application\nName=X\n',
      '[Other Section]\nType=Application\nName=X\nExec=x\n',
    ]) {
      expect(parseDesktopFile(body, '/apps/x.desktop')).toBeUndefined()
    }
  })
})

describe('parseExecLine', () => {
  it('tokenizes quoting, escapes, and strips field codes', () => {
    expect(parseExecLine('foot --title "main term" %F')).toEqual(['foot', '--title', 'main term'])
    expect(parseExecLine('app %u arg')).toEqual(['app', 'arg'])
    expect(parseExecLine('app %% %f')).toEqual(['app', '%'])
    expect(parseExecLine('a\\ b c')).toEqual(['a b', 'c'])
    expect(parseExecLine('app --icon=%i')).toEqual(['app', '--icon='])
  })
})

describe('desktopAppDirs', () => {
  it('honors XDG vars and deduplicates', () => {
    const dirsOut = desktopAppDirs({
      XDG_DATA_HOME: '/home/u/.local/share',
      XDG_DATA_DIRS: '/usr/share:/usr/local/share:/usr/share',
    })
    expect(dirsOut).toEqual([
      '/home/u/.local/share/applications',
      '/usr/share/applications',
      '/usr/local/share/applications',
    ])
  })
})

describe('scanDesktopEntries', () => {
  it('deduplicates basenames across dirs and sorts by id', async () => {
    const dirA = desktopDir({
      'foot.desktop': FOOT,
      'zeta.desktop': '[Desktop Entry]\nType=Application\nName=Zeta\nExec=zeta\n',
    })
    const dirB = desktopDir({
      'foot.desktop': '[Desktop Entry]\nType=Application\nName=Shadowed\nExec=nope\n',
      'alpha.desktop': '[Desktop Entry]\nType=Application\nName=Alpha\nExec=alpha\n',
    })
    const entries = await scanDesktopEntries([dirA, dirB])
    expect(entries.map((e) => e.id)).toEqual(['alpha', 'foot', 'zeta'])
    expect(entries.find((e) => e.id === 'foot')?.name).toBe('Foot')
  })

  it('recurses into subdirectories', async () => {
    const dir = mkdtempSync(join(tmpdir(), 'sky-apps-'))
    dirs.push(dir)
    mkdirSync(join(dir, 'nested'))
    writeFileSync(
      join(dir, 'nested', 'deep.desktop'),
      '[Desktop Entry]\nType=Application\nName=Deep\nExec=deep\n',
    )
    const entries = await scanDesktopEntries([dir])
    expect(entries.map((e) => e.id)).toEqual(['deep'])
  })
})

describe('listApps', () => {
  it('attaches matching windows and synthesizes apps for the rest', async () => {
    const dir = desktopDir({ 'foot.desktop': FOOT })
    const transport = fakeTransport((line) =>
      line === 'list'
        ? 'conn=1 surface=10 pointer=20 keyboard=30 seatv=7 real_ser=11 popups=0 keymap=1 shotbuf=40 app_id="foot" title="term"\n' +
          'conn=5 surface=50 pointer=51 keyboard=52 seatv=7 real_ser=9 popups=0 keymap=1 shotbuf=53 app_id="mystery" title="?"\nend\n'
        : 'end\n',
    )
    const apps = await listApps({
      transport,
      runner: fakeRunner(),
      env: {},
      desktopAppDirs: [dir],
    })
    const foot = apps.find((a) => a.id === 'foot')
    expect(foot?.name).toBe('Foot')
    expect(foot?.windows.map((w) => w.id)).toEqual([1_000_010])
    const mystery = apps.find((a) => a.id === 'mystery')
    expect(mystery?.windows.map((w) => w.id)).toEqual([5_000_050])
  })
})

describe('launchApp', () => {
  const display = 'wayland=wayland-9 x11=:60\n'

  it('spawns the resolved Exec without a shell and with compositor env', async () => {
    const dir = desktopDir({ 'foot.desktop': FOOT })
    const transport = fakeTransport((line) => (line === 'display' ? display : 'ok\n'))
    const { spawn, spawned } = fakeSpawn()
    await launchApp(
      {
        transport,
        runner: fakeRunner(),
        env: {},
        desktopAppDirs: [dir],
        spawn,
      },
      { app: 'foot' },
    )
    expect(spawned).toHaveLength(1)
    expect(spawned[0]!.cmd).toBe('foot')
    expect(spawned[0]!.args).toEqual(['--title', 'main term'])
    expect(spawned[0]!.env?.WAYLAND_DISPLAY).toBe('wayland-9')
    expect(spawned[0]!.env?.DISPLAY).toBe(':60')
  })

  it('omits DISPLAY when wayluse reports no managed X11', async () => {
    const dir = desktopDir({ 'foot.desktop': FOOT })
    const transport = fakeTransport((line) =>
      line === 'display' ? 'wayland=wayland-0 x11=none\n' : 'ok\n',
    )
    const { spawn, spawned } = fakeSpawn()
    await launchApp(
      {
        transport,
        runner: fakeRunner(),
        env: {},
        desktopAppDirs: [dir],
        spawn,
      },
      { app: 'Foot' },
    )
    expect(spawned[0]!.env?.WAYLAND_DISPLAY).toBe('wayland-0')
    // DISPLAY is inherited from process.env when x11=none, not overridden.
    expect(spawned[0]!.env?.DISPLAY).toBe(process.env.DISPLAY)
  })

  it('rejects empty app names and unknown apps', async () => {
    const dir = desktopDir({ 'foot.desktop': FOOT })
    const deps = {
      transport: fakeTransport(),
      runner: fakeRunner(),
      env: {},
      desktopAppDirs: [dir],
      spawn: fakeSpawn().spawn,
    }
    await expect(launchApp(deps, { app: '  ' })).rejects.toThrow('app must be a non-empty string')
    await expect(launchApp(deps, { app: 'nope' })).rejects.toThrow(
      'no desktop application matching "nope"',
    )
  })
})
