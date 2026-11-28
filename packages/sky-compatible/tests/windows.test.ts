import { describe, expect, it } from 'vite-plus/test'
import type { Window } from '../src/types/full-desktop/Window.ts'
import {
  decodeWindowId,
  isActivated,
  listWindowEntries,
  parseHyprctlClients,
  parseListLine,
  parseSwayTree,
  parseToplevelLine,
  resolveTarget,
  selectorFor,
  selectorForWindow,
  windowId,
  type Deps,
} from '../src/backend/windows.ts'
import { fakeTransport, fakeRunner } from './helpers.ts'

const LIST =
  'conn=1 surface=10 pointer=20 keyboard=30 seatv=7 real_ser=11 popups=0 keymap=1 shotbuf=40 app_id="foot" title="term"\n' +
  '  popup surf=55 parent=10 5,5 100x40\n' +
  'conn=2 surface=0 pointer=0 keyboard=0 seatv=0 real_ser=0 popups=0 keymap=0 shotbuf=0 app_id="" title=""\n' +
  'conn=3 surface=9 pointer=21 keyboard=31 seatv=7 real_ser=5 popups=0 keymap=1 shotbuf=41 app_id="Chromium" title="A "quoted" Page"\n' +
  'end\n'

const TOPLEVELS =
  'id=1 app_id="foot" title="term" state=activated,maximized\n' +
  'id=2 app_id="Chromium" title="A "quoted" Page" state=\n' +
  'end\n'

function depsWith(
  lines: Record<string, string>,
  env: NodeJS.ProcessEnv = {},
): Deps & { transport: ReturnType<typeof fakeTransport> } {
  const transport = fakeTransport((line) => lines[line.split(' ')[0]!] ?? 'ok\n')
  return { transport, runner: fakeRunner(), env }
}

describe('parseListLine', () => {
  it('parses a standard window line', () => {
    const info = parseListLine(
      'conn=1 surface=10 pointer=20 keyboard=30 seatv=7 real_ser=11 popups=0 keymap=1 shotbuf=40 app_id="foot" title="term"',
    )
    expect(info).toMatchObject({
      conn: 1,
      surface: 10,
      pointer: 20,
      keyboard: 30,
      app_id: 'foot',
      title: 'term',
    })
  })

  it('ignores indented popup lines', () => {
    expect(parseListLine('  popup surf=55 parent=10 5,5 100x40')).toBeNull()
  })

  it('handles titles containing quotes', () => {
    const info = parseListLine(
      'conn=3 surface=9 pointer=21 keyboard=31 seatv=1 real_ser=2 popups=0 keymap=0 shotbuf=4 app_id="Chromium" title="A "quoted" Page"',
    )
    expect(info?.app_id).toBe('Chromium')
    expect(info?.title).toBe('A "quoted" Page')
  })

  it('rejects malformed lines', () => {
    expect(parseListLine('end')).toBeNull()
    expect(parseListLine('conn=0 surface=1')).toBeNull()
  })
})

describe('parseToplevelLine / isActivated', () => {
  it('parses toplevel lines including empty state', () => {
    expect(parseToplevelLine('id=2 app_id="a" title="t" state=')).toEqual({
      id: 2,
      app_id: 'a',
      title: 't',
      state: '',
    })
    const top = parseToplevelLine('id=1 app_id="foot" title="term" state=activated,maximized')
    expect(top).not.toBeNull()
    expect(isActivated(top!)).toBe(true)
    expect(isActivated({ id: 2, app_id: 'a', title: 't', state: 'minimized' })).toBe(false)
  })
})

describe('window id encoding', () => {
  it('round-trips conn/surface', () => {
    const id = windowId(7, 12345)
    expect(id).toBe(7_012_345)
    expect(decodeWindowId(id)).toEqual({ conn: 7, surface: 12345 })
    expect(decodeWindowId(windowId(3, 0))).toEqual({ conn: 3, surface: 0 })
  })

  it('produces selectors', () => {
    expect(selectorFor(4, 9)).toBe('4:9')
    expect(selectorFor(4, 0)).toBe('4')
    expect(selectorForWindow({ id: windowId(2, 5) } as Window)).toBe('2:5')
  })
})

describe('listWindowEntries', () => {
  it('filters non-window conns, decodes focus, defaults geometry', async () => {
    const deps = depsWith({ list: LIST, toplevels: TOPLEVELS })
    const entries = await listWindowEntries(deps)
    expect(entries).toHaveLength(2)
    const [foot, chromium] = entries
    expect(foot!.window).toMatchObject({
      id: 1_000_010,
      app: 'foot',
      title: 'term',
      focused: true,
      width: 0,
      height: 0,
      modal: false,
      window_type: 'normal',
    })
    expect(foot!.sel).toBe('1:10')
    expect(chromium!.window.focused).toBe(false)
    expect(chromium!.window.title).toBe('A "quoted" Page')
  })

  it('omits desktop position without querying niri', async () => {
    const calls: Array<string> = []
    const entries = await listWindowEntries({
      transport: depsWith({ list: LIST, toplevels: TOPLEVELS }).transport,
      runner: fakeRunner((cmd) => {
        calls.push(cmd)
        return {}
      }),
      env: { NIRI_SOCKET: '/niri.sock' },
    })
    expect(calls).toEqual([])
    expect(entries[0]!.window).not.toHaveProperty('x')
    expect(entries[0]!.window).not.toHaveProperty('y')
  })

  it('survives missing toplevel protocol', async () => {
    const transport = fakeTransport((line) =>
      line === 'list' ? LIST : 'err no foreign-toplevel protocol\n',
    )
    const entries = await listWindowEntries({
      transport,
      runner: fakeRunner(),
      env: {},
    })
    expect(entries[0]!.window.focused).toBe(false)
  })
})

describe('compositor JSON parsers', () => {
  it('parses hyprctl clients', () => {
    const geo = parseHyprctlClients(
      JSON.stringify([{ class: 'foot', title: 't', at: [1, 2], size: [3, 4], floating: true }]),
    )
    expect(geo).toEqual([
      { app_id: 'foot', title: 't', x: 1, y: 2, width: 3, height: 4, floating: true },
    ])
  })

  it('parses sway get_tree including floating containers', () => {
    const geo = parseSwayTree(
      JSON.stringify({
        type: 'root',
        nodes: [
          {
            type: 'output',
            nodes: [
              {
                type: 'con',
                app_id: 'foot',
                name: 'term',
                rect: { x: 10, y: 20, width: 640, height: 480 },
              },
            ],
            floating_nodes: [
              {
                type: 'floating_con',
                app_id: 'pavu',
                name: 'vol',
                rect: { x: 1, y: 1, width: 100, height: 100 },
              },
            ],
          },
        ],
      }),
    )
    expect(geo).toContainEqual({
      app_id: 'foot',
      title: 'term',
      x: 10,
      y: 20,
      width: 640,
      height: 480,
      floating: false,
    })
    expect(geo).toContainEqual({
      app_id: 'pavu',
      title: 'vol',
      x: 1,
      y: 1,
      width: 100,
      height: 100,
      floating: true,
    })
  })
})

describe('resolveTarget', () => {
  const GEO_LIST =
    'conn=1 surface=10 pointer=20 keyboard=30 seatv=7 real_ser=11 popups=0 keymap=1 shotbuf=40 app_id="foot" title="term"\n' +
    'conn=2 surface=20 pointer=21 keyboard=31 seatv=7 real_ser=5 popups=0 keymap=1 shotbuf=41 app_id="other" title="else"\n' +
    'end\n'

  function targetDeps() {
    return depsWith({
      list: GEO_LIST,
      toplevels:
        'id=1 app_id="foot" title="term" state=activated\nid=2 app_id="other" title="else" state=\nend\n',
    })
  }

  it('maps an explicit window to its selector without activation', async () => {
    const deps = targetDeps()
    const window = (await listWindowEntries(deps))[1]!.window
    const target = await resolveTarget(deps, { window, kind: 'pointer' })
    expect(target.sel).toBe('2:20')
    expect(deps.transport.commands).not.toContain('focus 2')
  })

  it('falls back to the focused injectable window', async () => {
    const deps = targetDeps()
    const target = await resolveTarget(deps, { kind: 'keyboard' })
    expect(target.sel).toBe('1:10')
  })

  it('throws when no injectable window exists', async () => {
    const deps = depsWith({
      list: 'conn=1 surface=0 pointer=0 keyboard=0 seatv=0 real_ser=0 popups=0 keymap=0 shotbuf=0 app_id="" title=""\nend\n',
      toplevels: 'end\n',
    })
    await expect(resolveTarget(deps, { kind: 'pointer' })).rejects.toThrow('no injectable window')
  })
})
