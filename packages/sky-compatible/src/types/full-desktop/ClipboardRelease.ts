import type { ClipboardHandle } from './ClipboardHandle.ts'

export type Input = { handle: ClipboardHandle }
export type Return = Promise<void>
export type Function = (input: Input) => Return
