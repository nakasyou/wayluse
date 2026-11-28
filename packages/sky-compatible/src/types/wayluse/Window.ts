import type { Window as FullDesktopWindow } from '../full-desktop/Window.ts'

/** One mapped popup surface owned by a Wayland toplevel. */
export type Popup = {
  /** Wayland wl_surface object ID of the popup. */
  surface: number
  /** Wayland wl_surface object ID of the popup's parent surface. */
  parent: number
  /** Popup origin relative to its parent surface, in logical pixels. */
  x: number
  /** Popup origin relative to its parent surface, in logical pixels. */
  y: number
  /** Popup width in logical pixels. */
  width: number
  /** Popup height in logical pixels. */
  height: number
}

/**
 * Window record returned by the `target: "wayluse"` client.
 *
 * Extends this package's `FullDesktop.Window` with optional
 * wayluse proxy metadata so every `Wayluse.Window` is assignable to
 * `FullDesktop.Window`.
 */
export type Window = FullDesktopWindow & {
  /** Wayluse proxy connection ID. */
  conn?: number
  /** Wayland toplevel wl_surface object ID. */
  surface?: number
  /** Currently mapped child popups reported by `wayluse list`. */
  popups?: Array<Popup>
}
