import { describe, expect, it } from 'vite-plus/test'
import {
  createClient,
  createLinuxClient,
  createWayluseClient,
  sky,
  WayluseClient,
  type Direction,
  type FullDesktop,
  type FullDesktopComputerUseClient,
  type MouseButton,
  type Point,
  type SkyClient,
  type SkyCompatibleOptions,
  type Wayluse,
  type WayluseComputerUseClient,
} from '../src/index.ts'
import type { Options } from '../src/types/index.ts'
import { fakeTransport } from './helpers.ts'

const wayluseClient = createClient({ transport: fakeTransport() })
const linuxClient = createClient({ target: 'linux', transport: fakeTransport() })

// Default target is wayluse; explicit linux retains the upstream contract.
const wayluseTarget: 'wayluse' = wayluseClient.target
const linuxTarget: 'linux' = linuxClient.target
const asSkyFromWayluse: SkyClient = wayluseClient
const asSkyFromLinux: SkyClient = linuxClient
const skyAsSky: SkyClient = sky

// Wayluse stays FullDesktop-compatible modulo the discriminant.
const wayluseOmit: Omit<WayluseComputerUseClient, 'target'> = wayluseClient
const asFullDesktopOmit: Omit<FullDesktopComputerUseClient, 'target'> = wayluseOmit
const linuxAsFullDesktop: FullDesktopComputerUseClient = linuxClient

// Method-level signature parity with the @oai/sky documentation (linux view).
const clickFn: FullDesktop.Click.Function = linuxClient.click
const dragFn: FullDesktop.Drag.Function = linuxClient.drag
const dragHandleFn: FullDesktop.DragHandle.Function = linuxClient.drag_handle
const moveFn: FullDesktop.Move.Function = linuxClient.move
const moveRelFn: FullDesktop.MoveRelative.Function = linuxClient.move_relative
const pressKeyFn: FullDesktop.PressKey.Function = linuxClient.press_key
const keyDownFn: FullDesktop.KeyDown.Function = linuxClient.key_down
const keyUpFn: FullDesktop.KeyUp.Function = linuxClient.key_up
const scrollFn: FullDesktop.Scroll.Function = linuxClient.scroll
const typeTextFn: FullDesktop.TypeText.Function = linuxClient.type_text
const typeCharsFn: FullDesktop.TypeCharacters.Function = linuxClient.type_characters
const listAppsFn: FullDesktop.ListApps.Function = linuxClient.list_apps
const listWindowsFn: FullDesktop.ListWindows.Function = linuxClient.list_windows
const activateFn: FullDesktop.ActivateWindow.Function = linuxClient.activate_window
const getShotFn: FullDesktop.GetScreenshot.Function = linuxClient.get_screenshot
const getStateFn: FullDesktop.GetWindowState.Function = linuxClient.get_window_state
const secondaryFn: FullDesktop.PerformSecondaryAction.Function =
  linuxClient.perform_secondary_action
const clipReadFn: FullDesktop.ClipboardRead.Function = linuxClient.clipboard_read
const clipWriteFn: FullDesktop.ClipboardWrite.Function = linuxClient.clipboard_write
const clipReleaseFn: FullDesktop.ClipboardRelease.Function = linuxClient.clipboard_release
const launchFn: FullDesktop.LaunchApp.Function = linuxClient.launch_app

// Wayluse extended surface type-checks.
const wayluseClick: Wayluse.WayluseComputerUseClient['click'] = wayluseClient.click
const wayluseDragHandle: Wayluse.WayluseComputerUseClient['drag_handle'] = wayluseClient.drag_handle

// Optional audio methods are optional members, not guaranteed.
const audioStart: FullDesktop.StartAudioRecording.Function | undefined =
  linuxClient.start_audio_recording
const audioStop: FullDesktop.StopAudioRecording.Function | undefined =
  linuxClient.stop_audio_recording

// Primitive unions and supporting types are exported.
const direction: Direction = 'u'
const button: MouseButton = 'r'
const point: Point = { x: 1, y: 2 }
const fdWindow: FullDesktop.Window = {
  id: 1,
  app: 'a',
  width: 1,
  height: 1,
  focused: false,
  modal: false,
}
const wayluseWindow: Wayluse.Window = {
  ...fdWindow,
  conn: 1,
  surface: 2,
}
const skyOptions: Options = { target: 'wayluse', post_action_sleep_ms: 100 }
const linuxOptions: Options = { target: 'linux', post_action_sleep_ms: 100 }
const compatOptions: SkyCompatibleOptions = {
  target: 'wayluse',
  post_action_sleep_ms: 100,
  mouse_size_px: 0,
}

describe('public client contract', () => {
  it('defaults to wayluse while retaining the linux contract', () => {
    expect(wayluseTarget).toBe('wayluse')
    expect(linuxTarget).toBe('linux')
    expect(linuxAsFullDesktop.target).toBe('linux')
    expect(asSkyFromWayluse).toBe(wayluseClient)
    expect(asSkyFromLinux).toBe(linuxClient)
    expect(skyAsSky).toBe(sky)
    expect(asFullDesktopOmit).toBe(wayluseOmit)
    expect(wayluseWindow.id).toBe(1)
    void wayluseClick
    void wayluseDragHandle
  })

  it('exposes the linux method surface plus wayluse extensions', () => {
    const linuxNames = [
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
    ]
    for (const name of linuxNames) {
      expect(typeof (linuxClient as unknown as Record<string, unknown>)[name], name).toBe(
        'function',
      )
      expect(typeof (wayluseClient as unknown as Record<string, unknown>)[name], name).toBe(
        'function',
      )
    }
    expect(linuxNames).toHaveLength(21)
    const wayluseOnly = [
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
    ]
    for (const name of wayluseOnly) {
      expect(typeof (wayluseClient as unknown as Record<string, unknown>)[name], name).toBe(
        'function',
      )
    }
    // start/stop audio are optional members attached when enabled.
    const enabled = createClient({
      transport: fakeTransport(),
      enableAudio: true,
    })
    expect(typeof enabled.start_audio_recording).toBe('function')
    expect(typeof enabled.stop_audio_recording).toBe('function')
  })

  it('exports factories, the transport class, and option types', () => {
    expect(createLinuxClient({ transport: fakeTransport() }).target).toBe('linux')
    expect(createWayluseClient({ transport: fakeTransport() }).target).toBe('wayluse')
    expect(typeof WayluseClient).toBe('function')
    expect(direction).toBe('u')
    expect(button).toBe('r')
    expect(point).toEqual({ x: 1, y: 2 })
    expect(fdWindow.id).toBe(1)
    expect(skyOptions.target).toBe('wayluse')
    expect(linuxOptions.target).toBe('linux')
    expect(compatOptions.mouse_size_px).toBe(0)
  })

  it('binds sky lazily — property access forwards to the real client', () => {
    expect(sky.target).toBe('wayluse')
    expect(typeof sky.click).toBe('function')
    expect('list_windows' in sky).toBe(true)
    expect('get_window' in sky).toBe(true)
    // Function references bind to the underlying client.
    const bound = sky.list_windows
    expect(typeof bound).toBe('function')
    void clickFn
    void dragFn
    void dragHandleFn
    void moveFn
    void moveRelFn
    void pressKeyFn
    void keyDownFn
    void keyUpFn
    void scrollFn
    void typeTextFn
    void typeCharsFn
    void listAppsFn
    void listWindowsFn
    void activateFn
    void getShotFn
    void getStateFn
    void secondaryFn
    void clipReadFn
    void clipWriteFn
    void clipReleaseFn
    void launchFn
    void audioStart
    void audioStop
  })
})
