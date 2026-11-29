# at-spi

Zero-dependency AT-SPI2 D-Bus library and C foundation for `wayluse`. Connects
directly to the AT-SPI2 bus over POSIX Unix-domain sockets (no `libatspi`,
`libdbus`, or GLib runtime dependencies), walks desktop accessibility trees,
reads bounds and states, and invokes semantic AT-SPI actions.

- `atspi_bus.h/.c` — well-known names, paths, interfaces (`org.a11y.Bus`,
  `org.a11y.atspi.Registry`, `Accessible`, `Action`, `Component`, `Text`,
  `EditableText`, `Value`, `Selection`, `Cache`), coordinate types, and
  `atspi_bus_address()` (`AT_SPI_BUS_ADDRESS`).
- `atspi_dbus.h/.c` — minimal little/big-endian D-Bus wire client over
  `AF_UNIX` streams (`EXTERNAL` SASL auth, `org.a11y.Bus.GetAddress()`,
  `Registry.GetChildren()`, `Accessible`, `Component.GetExtents`, `Action`,
  `Text`/`EditableText`, `Value`, `Selection`).
- `atspi_role.h/.c` — `atspi_role_t` with `at-spi2-core` numeric ids,
  `atspi_role_from_name()`, `atspi_role_from_wire_id()`, and
  `atspi_role_is_web_container()` (`document_web`, `document_frame`,
  `html_container`, `embedded`) for browser pruning.
- `atspi_state.h/.c` — `atspi_state_t` names plus `atspi_state_is_sky()`.
- `atspi_error.h/.c` — `atspi_err_t` codes (`UNAVAILABLE`, `TIMEOUT`,
  `NOT_FOUND`, `ACTION_FAILED`, `INVALID_INPUT`, `NOMEM`).
- `atspi_node.h/.c` — owned tree node (`id`, `role`, `role_name`, origin
  `bus_name`/`path`, `name`, `description`, `value`, `bounds`, `has_bounds`,
  deduped `states`/`actions`, `children`) with `atspi_node_find_by_id()`.
- `atspi_client.h/.c` — `struct atspi_client` (`atspi_client_connect()`,
  `atspi_client_list_apps()`, `atspi_client_snapshot_window()`,
  `atspi_client_do_action()`, `atspi_client_set_text()`,
  `atspi_client_set_value()`, `atspi_client_grab_focus()`,
  `atspi_client_get_extents()`, `atspi_client_select_child()`).
- `atspi_convert.h/.c` — `atspi_node_format()` (condensed
  `role "name" [id=N] (states) {actions}` text mirroring sky-compatible) and
  case-insensitive `atspi_node_matches()`.
- `atspi.h` — umbrella header.

## Testing

Run from this directory:

- `make` — builds `libatspi.a`.
- `make test` — builds and runs `test_role`, `test_node`, `test_client`,
  `test_convert`, and `test_dbus` (against a local mock D-Bus socket server).
