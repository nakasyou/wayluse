import type { Window } from './Window.ts'
import type { ClipboardHandle } from './ClipboardHandle.ts'

export type Input = { window: Window } & { handle: ClipboardHandle }
export type Return = Promise<void>
export type Function = (input: Input) => Return
