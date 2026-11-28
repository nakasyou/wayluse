/** Compositor toplevel reported by `wayluse focus` / `wayluse toplevels`. */
export type Toplevel = {
  /** Foreign-toplevel ID tracked by wayluse. */
  id: number
  /** Compositor `app_id`. */
  app: string
  /** Window title when available. */
  title?: string
  /** Compositor states such as `activated`, `maximized`, `fullscreen`, `minimized`. */
  states: Array<string>
}
