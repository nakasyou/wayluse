import type * as ActivateWindow from '../full-desktop/ActivateWindow.ts'
import type * as Click from '../full-desktop/Click.ts'
import type * as ClipboardRead from '../full-desktop/ClipboardRead.ts'
import type * as ClipboardRelease from '../full-desktop/ClipboardRelease.ts'
import type * as ClipboardWrite from '../full-desktop/ClipboardWrite.ts'
import type * as Drag from '../full-desktop/Drag.ts'
import type * as DragHandle from '../full-desktop/DragHandle.ts'
import type * as GetScreenshot from '../full-desktop/GetScreenshot.ts'
import type * as GetWindowState from '../full-desktop/GetWindowState.ts'
import type * as KeyDown from '../full-desktop/KeyDown.ts'
import type * as KeyUp from '../full-desktop/KeyUp.ts'
import type * as LaunchApp from '../full-desktop/LaunchApp.ts'
import type * as Move from '../full-desktop/Move.ts'
import type * as MoveRelative from '../full-desktop/MoveRelative.ts'
import type * as PerformSecondaryAction from '../full-desktop/PerformSecondaryAction.ts'
import type * as PressKey from '../full-desktop/PressKey.ts'
import type * as Scroll from '../full-desktop/Scroll.ts'
import type * as StartAudioRecording from '../full-desktop/StartAudioRecording.ts'
import type * as StopAudioRecording from '../full-desktop/StopAudioRecording.ts'
import type * as TypeCharacters from '../full-desktop/TypeCharacters.ts'
import type * as TypeText from '../full-desktop/TypeText.ts'
import type { Screenshot } from '../full-desktop/Screenshot.ts'
import type { AccessibilityNode } from '../full-desktop/WindowState.ts'
import type { DisplayInfo } from './Display.ts'
import type { FilePickerEntry, QueueFilePickerInput } from './FilePicker.ts'
import type { Toplevel } from './Focus.ts'
import type { CreatePointerInput, PointerIdInput, VirtualPointer } from './Pointer.ts'
import type { Window } from './Window.ts'

export type ListAppsApp = {
  id: string
  name: string
  windows: Array<Window>
}

export type WindowState = {
  window: Window
  ax_tree: AccessibilityNode
  ax_tree_source: 'at_spi' | 'x11'
  screenshots: Array<Screenshot>
}

export type GetWindowInput = {
  /** Window ID returned by `list_windows()` or `list_apps()`. */
  id: number
}

export type ClickInput = Click.Input

export type DragInput = Drag.Input

export type DragHandleInput = {
  /** Optional target window for window-relative dragging without activation. */
  window: Window
  /** Override virtual pointer slot ID (0–7) for this drag handle. */
  pointer_id?: number
}

export type MoveInput = Move.Input

export type MoveRelativeInput = MoveRelative.Input

export type ScrollInput = Scroll.Input

/** Computer-use operations and Wayluse-specific controls. */
export type WayluseComputerUseClient = {
  target: 'wayluse'
  // --- @oai/sky FullDesktop-compatible surface ---
  perform_secondary_action: PerformSecondaryAction.Function
  click: (input: ClickInput) => Promise<void>
  clipboard_read: ClipboardRead.Function
  clipboard_release: ClipboardRelease.Function
  clipboard_write: ClipboardWrite.Function
  drag: (input: DragInput) => Promise<void>
  drag_handle: (input: DragHandleInput) => DragHandle.Handle
  activate_window: ActivateWindow.Function
  get_screenshot: GetScreenshot.Function
  list_apps: () => Promise<Array<ListAppsApp>>
  list_windows: () => Promise<Array<Window>>
  move: (input: MoveInput) => Promise<void>
  move_relative: (input: MoveRelativeInput) => Promise<void>
  press_key: PressKey.Function
  key_down: KeyDown.Function
  key_up: KeyUp.Function
  scroll: (input: ScrollInput) => Promise<void>
  start_audio_recording?: StartAudioRecording.Function
  stop_audio_recording?: StopAudioRecording.Function
  type_characters: TypeCharacters.Function
  type_text: TypeText.Function
  launch_app: LaunchApp.Function
  get_window_state: (input: GetWindowState.Input) => Promise<WindowState>
  // --- Wayluse-native extensions ---
  /** Rehydrate an open window record by ID from `list_windows()`. */
  get_window: (input: GetWindowInput) => Promise<Window>
  /** Query the active proxied Wayland, managed X11, and D-Bus endpoints (`wayluse display`). */
  get_displays: () => Promise<DisplayInfo>
  /** Return the currently activated compositor toplevel (`wayluse focus`), or `null`. */
  get_focused_window: () => Promise<Toplevel | null>
  /** Return real compositor focus to the previous window (`wayluse focus back`). */
  restore_focus: () => Promise<void>
  /** List registered virtual pointers (`wayluse pointer list`). */
  list_pointers: () => Promise<Array<VirtualPointer>>
  /** Create a labeled virtual pointer slot (`wayluse pointer create`). */
  create_pointer: (input?: CreatePointerInput) => Promise<VirtualPointer>
  /** Hide a virtual pointer overlay across all clients (`wayluse pointer hide`). */
  hide_pointer: (input: PointerIdInput) => Promise<void>
  /** Hide and unregister a virtual pointer slot (`wayluse pointer delete`). */
  delete_pointer: (input: PointerIdInput) => Promise<void>
  /** Queue a headless FileChooser portal response (`wayluse picker next`). */
  queue_file_picker: (input: QueueFilePickerInput) => Promise<void>
  /** Inspect queued headless FileChooser answers (`wayluse picker list`). */
  list_file_picker_queue: () => Promise<Array<FilePickerEntry>>
  /** Clear all queued FileChooser answers (`wayluse picker clear`). */
  clear_file_picker_queue: () => Promise<void>
}
