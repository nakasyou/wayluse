/** Active proxy display endpoints reported by `wayluse display`. */
export type DisplayInfo = {
  /** Proxied Wayland socket name (`WAYLAND_DISPLAY`). */
  wayland: string
  /** Managed X11 display (e.g. `":60"`), or `null` when disabled/inactive. */
  x11: string | null
  /** Proxied session D-Bus address (`DBUS_SESSION_BUS_ADDRESS`), or `null` when inactive. */
  dbus: string | null
}
