import type { Window } from './Window.ts'

export type Input = { window?: Window; pointer_id?: number } & {
  dx: number
  dy: number
  key?: string
}
export type Return = Promise<void>
export type Function = (input: Input) => Return
