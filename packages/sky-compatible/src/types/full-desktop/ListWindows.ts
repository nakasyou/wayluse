import type { Window } from './Window.ts'

export type Input = never
export type Return = Promise<Array<Window>>
export type Function = () => Return
