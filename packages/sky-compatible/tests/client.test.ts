import { describe, expect, it } from 'vite-plus/test'
import type { Window } from '../src/types/full-desktop/Window.ts'
import { ActionSettler } from '../src/backend/action-settler.ts'
import { windowId } from '../src/backend/windows.ts'
import { ELEMENT_ACTION_ERROR } from '../src/backend/client.ts'
import { fakeRunner, makeClient } from './helpers.ts'

const window: Window = {
  id: windowId(1, 10),
  app: 'foot',
  title: 'term',
  width: 0,
  height: 0,
  focused: true,
  modal: false,
}

describe('client surface', () => {
  it('exposes all FullDesktopComputerUseClient methods', () => {
    const { client } = makeClient()
    const required = [
      'perform_secondary_action',
      'click',
      'clipboard_read',
      'clipboard_release',
      'clipboard_write',
      'drag',
      'drag_handle',
      'activate_window',
      'get_screenshot',
      'list_apps',
      'list_windows',
      'move',
      'move_relative',
      'press_key',
      'key_down',
      'key_up',
      'scroll',
      'type_characters',
      'type_text',
      'launch_app',
      'get_window_state',
    ] as const
    expect(client.target).toBe('linux')
    for (const name of required) {
      expect(typeof client[name]).toBe('function')
    }
  })
})

describe('list_windows', () => {
  it('returns parsed windows', async () => {
    const { client } = makeClient()
    const windows = await client.list_windows()
    expect(windows).toHaveLength(1)
    expect(windows[0]).toMatchObject({
      id: 1_000_010,
      app: 'foot',
      title: 'term',
      focused: true,
    })
  })
})

describe('click', () => {
  it('rejects element-only clicks with the AT-SPI error', async () => {
    const { client } = makeClient()
    await expect(client.click({ window, element_id: '3' })).rejects.toThrow(
      'element actions require AT-SPI; specify x and y coordinates',
    )
  })

  it('requires x and y together', async () => {
    const { client } = makeClient()
    await expect(client.click({ window, x: 5 })).rejects.toThrow(
      'x and y must be provided together',
    )
    await expect(client.click({ window, y: 5 })).rejects.toThrow(
      'x and y must be provided together',
    )
  })

  it('requires coordinates for window clicks', async () => {
    const { client } = makeClient()
    await expect(client.click({ window })).rejects.toThrow(
      'window click requires x and y coordinates',
    )
  })

  it('rejects invalid mouse buttons', async () => {
    const { client } = makeClient()
    await expect(
      client.click({ window, x: 1, y: 1, mouse_button: 'bogus' as 'left' }),
    ).rejects.toThrow('invalid mouse_button "bogus"')
  })

  it('clicks a window at window-relative coordinates', async () => {
    const { client, transport } = makeClient()
    await client.click({ window, x: 40, y: 50, mouse_button: 'r' })
    expect(transport.commands).toContain('click 1:10 40 50 right')
  })

  it('rejects a click without a window', async () => {
    const { client, transport } = makeClient()
    // @ts-expect-error JavaScript callers can omit the window.
    await expect(client.click({ x: 140, y: 160 })).rejects.toThrow(/window/)
    expect(transport.commands).toEqual([])
  })

  it('uses doubleclick for two left clicks', async () => {
    const { client, transport } = makeClient()
    await client.click({ window, x: 1, y: 2, click_count: 2 })
    expect(transport.commands).toContain('doubleclick 1:10 1 2 left')
    expect(transport.commands.filter((c) => c.startsWith('click '))).toHaveLength(0)
  })

  it('repeats click for click_count > 2', async () => {
    const { client, transport } = makeClient()
    await client.click({ window, x: 1, y: 2, click_count: 3 })
    expect(transport.commands.filter((c) => c === 'click 1:10 1 2 left')).toHaveLength(3)
  })

  it('holds the button for duration via down/up', async () => {
    const { client, transport } = makeClient()
    await client.click({ window, x: 1, y: 2, duration: 5 })
    const down = transport.commands.indexOf('down 1:10 1 2 left')
    const up = transport.commands.indexOf('up 1:10 1 2 left')
    expect(down).toBeGreaterThanOrEqual(0)
    expect(up).toBeGreaterThan(down)
  })

  it('holds a key chord around the click and releases it', async () => {
    const { client, transport } = makeClient()
    await client.click({ window, x: 1, y: 2, key: 'Shift_L' })
    expect(transport.commands).toEqual(['press 1:10 42', 'click 1:10 1 2 left', 'release 1:10 42'])
  })

  it('appends --pointer when pointerId is configured', async () => {
    const { client, transport } = makeClient({ pointerId: 3 })
    await client.click({ window, x: 1, y: 2 })
    expect(transport.commands).toContain('click 1:10 1 2 left --pointer 3')
  })
})

describe('move / move_relative', () => {
  it('sends window-relative moves', async () => {
    const { client, transport } = makeClient()
    await client.move({ window, x: 9, y: 8 })
    expect(transport.commands).toContain('move 1:10 9 8')
  })

  it('moves relative to the last tracked position', async () => {
    const { client, transport } = makeClient()
    await client.move({ window, x: 100, y: 100 })
    transport.commands.length = 0
    await client.move_relative({ dx: -30, dy: 25 })
    expect(transport.commands).toContain('move 1:10 70 125')
  })

  it('validates dx/dy range and integrality', async () => {
    const { client } = makeClient()
    await expect(client.move_relative({ dx: 40000, dy: 0 })).rejects.toThrow(
      'dx must be between -32768 and 32767',
    )
    await expect(client.move_relative({ dx: 0, dy: 1.5 })).rejects.toThrow('dy must be an integer')
  })
})

describe('drag', () => {
  it('requires at least two path points', async () => {
    const { client } = makeClient()
    await expect(client.drag({ window, path: [{ x: 0, y: 0 }] })).rejects.toThrow(
      'drag path requires at least two points',
    )
  })

  it('presses, moves through, and releases along the path', async () => {
    const { client, transport } = makeClient()
    await client.drag({
      window,
      path: [
        { x: 0, y: 0 },
        { x: 10, y: 10 },
        { x: 20, y: 5 },
        { x: 30, y: 30 },
      ],
    })
    expect(transport.commands).toEqual([
      'down 1:10 0 0 left',
      'move 1:10 10 10',
      'move 1:10 20 5',
      'up 1:10 30 30 left',
    ])
  })
})

describe('drag_handle', () => {
  it('enforces the idle -> dragging -> ended state machine', async () => {
    const { client, transport } = makeClient()
    const handle = client.drag_handle({ window })
    await expect(handle.move_to({ x: 5, y: 5 })).rejects.toThrow('drag has not started')
    await expect(handle.end()).rejects.toThrow('drag has not started')

    await handle.start({ x: 1, y: 1 })
    await expect(handle.start({ x: 1, y: 1 })).rejects.toThrow('drag already started')
    await handle.move_to({ x: 8, y: 9 })
    await handle.end()
    await expect(handle.end()).rejects.toThrow('drag already ended')
    await expect(handle.move_to({ x: 0, y: 0 })).rejects.toThrow('drag already ended')

    expect(transport.commands).toEqual(['down 1:10 1 1 left', 'move 1:10 8 9', 'up 1:10 8 9 left'])
  })
})

describe('scroll', () => {
  it('maps direction to signed axis deltas', async () => {
    const { client, transport } = makeClient()
    await client.scroll({ window, x: 10, y: 10, direction: 'down', pixels: 120 })
    await client.scroll({ window, x: 10, y: 10, direction: 'u', pixels: 60 })
    await client.scroll({ window, x: 10, y: 10, direction: 'right', pixels: 40 })
    await client.scroll({ window, x: 10, y: 10, direction: 'l', pixels: 20 })
    expect(transport.commands).toEqual([
      'scroll 1:10 10 10 0 120',
      'scroll 1:10 10 10 0 -60',
      'scroll 1:10 10 10 40 0',
      'scroll 1:10 10 10 -20 0',
    ])
  })

  it('rejects zero pixels, paired coords, and bad directions', async () => {
    const { client } = makeClient()
    await expect(
      client.scroll({ window, x: 1, y: 1, direction: 'down', pixels: 0 }),
    ).rejects.toThrow('pixels must be non-zero')
    await expect(client.scroll({ window, x: 1, direction: 'down' })).rejects.toThrow(
      'x and y must be provided together',
    )
    await expect(client.scroll({ window, direction: 'sideways' as 'up' })).rejects.toThrow(
      'invalid direction "sideways"',
    )
  })
})

describe('press_key / key_down / key_up', () => {
  it('presses chords in order and releases in reverse', async () => {
    const { client, transport } = makeClient()
    await client.press_key({ window, key: 'Control_L+Shift_L+a' })
    expect(transport.commands).toEqual([
      'press 1:10 29',
      'press 1:10 42',
      'press 1:10 30',
      'release 1:10 30',
      'release 1:10 42',
      'release 1:10 29',
    ])
  })

  it('key_down is a no-op when repeated for the same target', async () => {
    const { client, transport } = makeClient()
    await client.key_down({ window, key: 'Control_L' })
    transport.commands.length = 0
    await client.key_down({ window, key: 'ctrl' }) // alias of same chord
    expect(transport.commands).toEqual([])
  })

  it('key_up is a no-op without a matching hold', async () => {
    const { client, transport } = makeClient()
    await client.key_up({ window, key: 'Control_L' })
    expect(transport.commands.filter((c) => c.startsWith('release'))).toEqual([])
  })

  it('keeps shared physical keys held until no hold needs them', async () => {
    const { client, transport } = makeClient()
    await client.key_down({ window, key: 'Control_L+a' })
    await client.key_down({ window, key: 'Control_L+b' })
    transport.commands.length = 0
    await client.key_up({ window, key: 'Control_L+a' })
    // 'a' released but Control_L stays held for the second chord.
    expect(transport.commands).toEqual(['release 1:10 30'])
    transport.commands.length = 0
    await client.key_up({ window, key: 'Control_L+b' })
    expect(transport.commands).toEqual(['release 1:10 48', 'release 1:10 29'])
  })
})

describe('type_characters', () => {
  it('sends leading whitespace and newlines via key events', async () => {
    const { client, transport } = makeClient()
    const sent = await client.type_characters({
      window,
      text: '  hi\n\tthere',
    })
    expect(sent).toBe(11)
    expect(transport.commands).toEqual([
      'key 1:10 57',
      'key 1:10 57',
      'type 1:10 hi',
      'key 1:10 28',
      'key 1:10 15',
      'type 1:10 there',
    ])
  })

  it('counts only delivered characters', async () => {
    const { client } = makeClient()
    await expect(client.type_characters({ window, text: '' })).resolves.toBe(0)
    await expect(client.type_characters({ window, text: 'ab' })).resolves.toBe(2)
  })
})

describe('type_text', () => {
  it('types ASCII text into the target window', async () => {
    const { client, transport } = makeClient()
    await client.type_text({ window, text: 'hello' })
    expect(transport.commands).toContain('type 1:10 hello')
  })

  it('rejects element_id targets before typing', async () => {
    const { client, transport } = makeClient()
    await expect(client.type_text({ window, element_id: '4', text: 'x' })).rejects.toThrow(
      'element actions require AT-SPI',
    )
    expect(transport.commands.filter((c) => c.startsWith('type'))).toEqual([])
  })

  it('routes non-ASCII text through wl-copy and Ctrl+V', async () => {
    const clipboardState: { data: Uint8Array } = {
      data: new TextEncoder().encode('old'),
    }
    const runner = fakeRunner((cmd, _args, input) => {
      if (cmd === 'wl-paste') return { stdout: clipboardState.data }
      if (cmd === 'wl-copy') {
        clipboardState.data = (input ?? new Uint8Array(0)) as Uint8Array
      }
      return {}
    })
    const { client, transport } = makeClient({ runner: runner as never })
    await client.type_text({ window, text: 'こんにちは' })
    expect(transport.commands).toEqual(['press 1:10 29', 'key 1:10 47', 'release 1:10 29'])
    // Clipboard restored to the previous contents after pasting.
    expect(new TextDecoder().decode(clipboardState.data)).toBe('old')
  })
})

describe('clipboard methods', () => {
  it('copies via Ctrl+C, snapshots, and pastes via Ctrl+V', async () => {
    const clipboardState: { data: Uint8Array } = {
      data: new TextEncoder().encode('clip'),
    }
    const runner = fakeRunner((cmd, _args, input) => {
      if (cmd === 'wl-paste') return { stdout: clipboardState.data }
      if (cmd === 'wl-copy') {
        clipboardState.data = (input ?? new Uint8Array(0)) as Uint8Array
      }
      return {}
    })
    const { client, transport } = makeClient({ runner: runner as never })
    const handle = await client.clipboard_read({ window })
    expect(handle).toMatch(/^clip-/)
    await client.clipboard_write({ window, handle })
    expect(transport.commands).toContain('key 1:10 46')
    expect(transport.commands).toContain('key 1:10 47')
    await client.clipboard_release({ handle })
    await client.clipboard_release({ handle }) // idempotent
    await expect(client.clipboard_write({ window, handle })).rejects.toThrow(
      'unknown clipboard handle; copy again in this Linux helper',
    )
  })
})

describe('activate_window', () => {
  it('focuses the matching compositor toplevel', async () => {
    const { client, transport } = makeClient()
    await client.activate_window({ window })
    expect(transport.commands).toEqual(['list', 'toplevels', 'focus 1'])
  })

  it('throws when the window is gone', async () => {
    const { client } = makeClient()
    await expect(client.activate_window({ window: { ...window, id: 9_000_001 } })).rejects.toThrow(
      'window 9000001 is no longer open',
    )
  })
})

describe('get_window_state', () => {
  it('returns refreshed window, ax tree, and JPEG screenshot', async () => {
    const { client, transport } = makeClient()
    const state = await client.get_window_state({ window })
    expect(state.window.id).toBe(window.id)
    expect(state.window.width).toBe(800) // from `ok 800x600`
    expect(state.window.height).toBe(600)
    expect(state.ax_tree_source).toBe('x11')
    expect(state.ax_tree.role).toBe('window')
    expect(state.ax_tree.native_id).toBe('wayluse:1:10')
    expect(state.screenshots).toHaveLength(1)
    expect(state.screenshots[0]!.filepath).toMatch(/\.jpg$/)
    expect(state.screenshots[0]!.data_url).toMatch(/^data:image\/jpeg;base64,/)
    expect(transport.commands.some((c) => /^shot 1:10 .*win-1000010\.png$/.test(c))).toBe(true)
  })

  it('skips screenshots when include_screenshot is false', async () => {
    const { client, transport } = makeClient()
    const state = await client.get_window_state({
      window,
      include_screenshot: false,
    })
    expect(state.screenshots).toEqual([])
    expect(transport.commands.filter((c) => c.startsWith('shot'))).toHaveLength(0)
  })

  it('throws for a stale window', async () => {
    const { client } = makeClient()
    await expect(client.get_window_state({ window: { ...window, id: 9_000_001 } })).rejects.toThrow(
      'window 9000001 is no longer open',
    )
  })
})

describe('get_screenshot', () => {
  it('screens, collects, and transcodes PNGs', async () => {
    const { client, transport } = makeClient()
    const shots = await client.get_screenshot()
    expect(transport.commands.some((c) => /^screen .*screen\.png$/.test(c))).toBe(true)
    // No PNG was produced by the fake daemon, so nothing to transcode.
    expect(shots).toEqual([])
  })
})

describe('perform_secondary_action', () => {
  it('validates inputs then throws the AT-SPI error', async () => {
    const { client } = makeClient()
    await expect(
      client.perform_secondary_action({
        window,
        element_id: '',
        action: 'press',
      }),
    ).rejects.toThrow('element_id must be a non-empty string')
    await expect(
      client.perform_secondary_action({
        window,
        element_id: '1',
        action: 'press',
      }),
    ).rejects.toThrow(ELEMENT_ACTION_ERROR)
    await expect(
      client.perform_secondary_action({
        window,
        element_id: '1',
        action: 'press',
      }),
    ).rejects.toThrow('element actions require AT-SPI; wayluse fallback nodes are observation-only')
  })
})

describe('post-action settling', () => {
  it('enforces the quiet period between input actions', async () => {
    const { client } = makeClient({
      settler: new ActionSettler(60),
    })
    await client.click({ window, x: 1, y: 1 })
    const start = Date.now()
    await client.click({ window, x: 2, y: 2 })
    expect(Date.now() - start).toBeGreaterThanOrEqual(40)
  })

  it('get_screenshot waits but does not defer', async () => {
    const { client } = makeClient({
      settler: new ActionSettler(60),
    })
    await client.click({ window, x: 1, y: 1 })
    const start = Date.now()
    await client.get_screenshot() // waits out the quiet period
    const waited = Date.now() - start
    expect(waited).toBeGreaterThanOrEqual(40)
    const second = Date.now()
    await client.get_screenshot() // no defer -> immediate
    expect(Date.now() - second).toBeLessThan(50)
  })
})

describe('launch_app through the client', () => {
  it('defers to desktop-apps with the display query', async () => {
    const { client, transport } = makeClient({
      desktopAppDirs: ['/nonexistent-apps'],
    })
    await expect(client.launch_app({ app: 'x' })).rejects.toThrow(
      'no desktop application matching "x"',
    )
    expect(transport.commands).not.toContain('display')
  })
})
