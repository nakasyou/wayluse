import type { Window } from './Window.ts'

export type Input = { window: Window }
export type Return = Promise<void>
export type Function = (input: Input) => Return
