export type Input = { app: string }
export type Return = Promise<void>
export type Function = (input: Input) => Return
