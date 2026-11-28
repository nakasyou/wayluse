import type { Window } from './Window.ts'
import type { ClipboardHandle } from './ClipboardHandle.ts'

export type Input = { window: Window }
export type Return = Promise<ClipboardHandle>
export type Function = (input: Input) => Return
