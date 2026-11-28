import type { Window } from './Window.ts'
import type { Point } from '../Point.ts'
import type { MouseButton } from '../MouseButton.ts'

export type Input = { window: Window; pointer_id?: number } & Partial<Point> & {
    element_id?: string
    mouse_button?: MouseButton
    click_count?: number
    key?: string
    duration?: number
  }
export type Return = Promise<void>
export type Function = (input: Input) => Return
