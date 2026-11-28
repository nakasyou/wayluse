import type * as ActivateWindow from './ActivateWindow.ts'
import type * as Click from './Click.ts'
import type * as ClipboardRead from './ClipboardRead.ts'
import type * as ClipboardWrite from './ClipboardWrite.ts'
import type * as ClipboardRelease from './ClipboardRelease.ts'
import type * as Drag from './Drag.ts'
import type * as DragHandle from './DragHandle.ts'
import type * as GetScreenshot from './GetScreenshot.ts'
import type * as GetWindowState from './GetWindowState.ts'
import type * as KeyDown from './KeyDown.ts'
import type * as KeyUp from './KeyUp.ts'
import type * as LaunchApp from './LaunchApp.ts'
import type * as ListApps from './ListApps.ts'
import type * as ListWindows from './ListWindows.ts'
import type * as Move from './Move.ts'
import type * as MoveRelative from './MoveRelative.ts'
import type * as PerformSecondaryAction from './PerformSecondaryAction.ts'
import type * as PressKey from './PressKey.ts'
import type * as Scroll from './Scroll.ts'
import type * as StartAudioRecording from './StartAudioRecording.ts'
import type * as StopAudioRecording from './StopAudioRecording.ts'
import type * as TypeCharacters from './TypeCharacters.ts'
import type * as TypeText from './TypeText.ts'

export type FullDesktopComputerUseClient = {
  target: 'linux'
  activate_window: ActivateWindow.Function
  click: Click.Function
  clipboard_read: ClipboardRead.Function
  clipboard_write: ClipboardWrite.Function
  clipboard_release: ClipboardRelease.Function
  drag: Drag.Function
  drag_handle: DragHandle.Function
  get_screenshot: GetScreenshot.Function
  get_window_state: GetWindowState.Function
  key_down: KeyDown.Function
  key_up: KeyUp.Function
  launch_app: LaunchApp.Function
  list_apps: ListApps.Function
  list_windows: ListWindows.Function
  move: Move.Function
  move_relative: MoveRelative.Function
  perform_secondary_action: PerformSecondaryAction.Function
  press_key: PressKey.Function
  scroll: Scroll.Function
  start_audio_recording?: StartAudioRecording.Function
  stop_audio_recording?: StopAudioRecording.Function
  type_characters: TypeCharacters.Function
  type_text: TypeText.Function
}
