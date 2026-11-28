import type { Window } from './Window.ts'

export type App = { id: string; name: string; windows: Array<Window> }

export type Input = never
export type Return = Promise<Array<App>>
export type Function = () => Return
