import type { Window } from './Window.ts'
import type { Point } from '../Point.ts'

export type Input = { window: Window; pointer_id?: number } & { path: Array<Point>; key?: string }
export type Return = Promise<void>
export type Function = (input: Input) => Return
