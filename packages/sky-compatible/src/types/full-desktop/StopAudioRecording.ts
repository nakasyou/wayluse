import type { Audio } from './Audio.ts'

export type Input = never
export type Return = Promise<Audio>
export type Function = () => Return
