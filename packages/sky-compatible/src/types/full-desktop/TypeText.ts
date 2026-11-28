import type { Window } from './Window.ts'

export type Input = { window?: Window; element_id?: string; text: string }
export type Return = Promise<void>
export type Function = (input: Input) => Return
