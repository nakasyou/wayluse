export type Input = { max_duration_ms?: number }
export type Return = Promise<void>
export type Function = (input?: Input) => Return
