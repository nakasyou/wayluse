import type { Window } from './Window.ts'

export type Input = { window: Window } & { text: string }
export type Return = Promise<number>
export type Function = (input: Input) => Return
