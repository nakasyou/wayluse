import type { Screenshot } from './Screenshot.ts'
import type { Window } from './Window.ts'
export type AccessibilityNode = {
  id: string
  native_id?: string
  role: string
  name?: string
  description?: string
  value?: string
  states?: Array<AccessibilityState>
  actions?: Array<string>
  children: Array<AccessibilityNode>
  to_string(): string
}
export type AccessibilityState =
  | 'checked'
  | 'defunct'
  | 'editable'
  | 'enabled'
  | 'expanded'
  | 'focusable'
  | 'focused'
  | 'selected'
  | 'sensitive'
  | 'showing'
  | 'visible'
  | 'indeterminate'
  | 'checkable'
export type WindowState = {
  window: Window
  ax_tree: AccessibilityNode
  ax_tree_source: 'at_spi' | 'x11'
  screenshots: Array<Screenshot>
}
