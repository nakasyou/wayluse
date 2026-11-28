import { describe, expect, it } from 'vite-plus/test'
import type { Window } from '../src/types/full-desktop/Window.ts'
import { windowId } from '../src/backend/windows.ts'
import { fakeTransport, makeWayluseClient } from './helpers.ts'

const window: Window = {
  id: windowId(1, 10),
  app: 'foot',
  title: 'term',
  width: 0,
  height: 0,
  focused: true,
  modal: false,
}

describe('wayluse target', () => {
  it('uses target wayluse by default', () => {
    const { client } = makeWayluseClient()
    expect(client.target).toBe('wayluse')
    for (const name of [
      'get_window',
      'get_displays',
      'get_focused_window',
      'restore_focus',
      'list_pointers',
      'create_pointer',
      'hide_pointer',
      'delete_pointer',
      'queue_file_picker',
      'list_file_picker_queue',
      'clear_file_picker_queue',
    ]) {
      expect(typeof (client as unknown as Record<string, unknown>)[name], name).toBe('function')
    }
  })

  it('honours per-call pointer_id over the configured pointerId', async () => {
    const { client, transport } = makeWayluseClient({ pointerId: 1 })
    await client.click({ window, x: 5, y: 6, pointer_id: 3 })
    expect(transport.commands).toContain('click 1:10 5 6 left --pointer 3')
    transport.commands.length = 0
    await client.click({ window, x: 5, y: 6 })
    expect(transport.commands).toContain('click 1:10 5 6 left --pointer 1')
    await expect(client.click({ window, x: 1, y: 1, pointer_id: 9 })).rejects.toThrow(
      'pointer_id must be an integer between 0 and 7',
    )
  })

  it('wires move/drag/scroll pointer overrides to the daemon', async () => {
    const { client, transport } = makeWayluseClient()
    await client.move({ window, x: 1, y: 2, pointer_id: 2 })
    expect(transport.commands).toContain('move 1:10 1 2 --pointer 2')
    transport.commands.length = 0
    await client.drag({
      window,
      path: [
        { x: 0, y: 0 },
        { x: 4, y: 4 },
      ],
      pointer_id: 4,
    })
    expect(transport.commands).toEqual([
      'down 1:10 0 0 left --pointer 4',
      'up 1:10 4 4 left --pointer 4',
    ])
    transport.commands.length = 0
    await client.scroll({ window, x: 1, y: 1, direction: 'down', pointer_id: 5 })
    expect(transport.commands).toContain('scroll 1:10 1 1 0 300 --pointer 5')
  })

  it('supports window-relative drag handles with pointer overrides', async () => {
    const { client, transport } = makeWayluseClient()
    const handle = client.drag_handle({ window, pointer_id: 6 })
    await handle.start({ x: 3, y: 4 })
    await handle.move_to({ x: 7, y: 8 })
    await handle.end()
    expect(transport.commands).toEqual([
      'down 1:10 3 4 left --pointer 6',
      'move 1:10 7 8 --pointer 6',
      'up 1:10 7 8 left --pointer 6',
    ])
  })

  it('rehydrates windows by id', async () => {
    const { client } = makeWayluseClient()
    const got = await client.get_window({ id: window.id })
    expect(got.id).toBe(window.id)
    expect(got.conn).toBe(1)
    await expect(client.get_window({ id: 9_000_001 })).rejects.toThrow(
      'window 9000001 is no longer open',
    )
  })

  it('queries displays, focus, and restores focus', async () => {
    const transport = fakeTransport((line) => {
      if (line === 'display') return 'wayland=wayland-7 x11=:60 dbus=unix:path=/run/bus\n'
      if (line === 'focus') return 'id=3 app_id="foot" title="term" state=activated\n'
      if (line === 'focus back') return 'ok\n'
      if (line === 'list')
        return 'conn=1 surface=10 pointer=1 keyboard=1 seatv=1 real_ser=1 popups=0 keymap=1 shotbuf=1 app_id="foot" title="term"\nend\n'
      if (line === 'toplevels') return 'id=3 app_id="foot" title="term" state=activated\nend\n'
      return 'ok\n'
    })
    const { client } = makeWayluseClient({ transport })
    expect(await client.get_displays()).toEqual({
      wayland: 'wayland-7',
      x11: ':60',
      dbus: 'unix:path=/run/bus',
    })
    expect(await client.get_focused_window()).toMatchObject({ id: 3, app: 'foot' })
    await client.restore_focus()
    expect(transport.commands).toContain('focus back')
  })

  it('returns null when no window is focused', async () => {
    const transport = fakeTransport((line) => (line === 'focus' ? 'focus none\n' : 'ok\n'))
    const { client } = makeWayluseClient({ transport })
    expect(await client.get_focused_window()).toBeNull()
  })

  it('manages virtual pointers through the daemon', async () => {
    const transport = fakeTransport((line) => {
      if (line === 'pointer list') return 'id=0 label=a\nid=2 label=\nend\n'
      if (line.startsWith('pointer create')) return 'id 4\n'
      return 'ok\n'
    })
    const { client } = makeWayluseClient({ transport })
    expect(await client.list_pointers()).toEqual([
      { id: 0, label: 'a' },
      { id: 2, label: '' },
    ])
    expect(await client.create_pointer({ label: 'agent' })).toEqual({ id: 4, label: 'agent' })
    await client.hide_pointer({ pointer_id: 2 })
    await client.delete_pointer({ pointer_id: 2 })
    expect(transport.commands).toContain('pointer hide 2')
    expect(transport.commands).toContain('pointer delete 2')
    await expect(client.hide_pointer({ pointer_id: 9 })).rejects.toThrow(
      'pointer_id must be an integer between 0 and 7',
    )
  })

  it('queues and inspects file-picker answers', async () => {
    const transport = fakeTransport((line) => {
      if (line === 'picker list') return '0 file:///tmp/a.txt\n1 cancel\nend\n'
      return 'ok\n'
    })
    const { client } = makeWayluseClient({ transport })
    await client.queue_file_picker({ paths: ['/tmp/a.txt'] })
    expect(transport.commands.some((c) => c.startsWith('picker next file:///tmp/a.txt'))).toBe(true)
    await client.queue_file_picker({ cancel: true })
    expect(transport.commands).toContain('picker next --cancel')
    expect(await client.list_file_picker_queue()).toEqual([
      { index: 0, cancel: false, uris: ['file:///tmp/a.txt'] },
      { index: 1, cancel: true, uris: [] },
    ])
    await client.clear_file_picker_queue()
    expect(transport.commands).toContain('picker clear')
  })
})
