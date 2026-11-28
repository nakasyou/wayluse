/**
 * Enforces the minimum quiet period after a successful input action
 * before the next action, screenshot, or audio operation. Input
 * actions call `defer()` once they complete; every subsequent action
 * first awaits `wait()`.
 */
export class ActionSettler {
  private readonly ms: number
  private until = 0

  constructor(postActionSleepMs = 100) {
    this.ms = Math.max(0, postActionSleepMs)
  }

  /** Wait until the current quiet period has elapsed. */
  async wait(): Promise<void> {
    if (this.ms <= 0) return
    const delay = this.until - Date.now()
    if (delay <= 0) return
    await new Promise<void>((resolve) => setTimeout(resolve, delay))
  }

  /** Start a new quiet period measured from now. */
  defer(): void {
    if (this.ms <= 0) return
    const until = Date.now() + this.ms
    if (until > this.until) this.until = until
  }
}
