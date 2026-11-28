import type { Window } from './Window.ts'
import type { Point } from '../Point.ts'

export type Handle = {
  start(point: Point): Promise<void>
  move_to(point: Point): Promise<void>
  end(): Promise<void>
}

export type Input = { window: Window; pointer_id?: number }
export type Return = Handle
export type Function = (input: Input) => Return
