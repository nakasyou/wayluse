import type { Window } from './Window.ts'
import type { WindowState } from './WindowState.ts'

export type Input = { window: Window } & {
  include_screenshot?: boolean
  query?: string
  deep?: boolean
}
export type Return = Promise<WindowState>
export type Function = (input: Input) => Return
