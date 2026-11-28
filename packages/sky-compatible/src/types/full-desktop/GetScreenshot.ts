import type { Screenshot } from './Screenshot.ts'

export type Input = never
export type Return = Promise<Array<Screenshot>>
export type Function = () => Return
