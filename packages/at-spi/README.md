# at-spi

AT-SPI foundation for wayluse, in C. It fixes the bus constants,
roles, states, error codes, node tree, client shapes, and text
converters that the future AT-SPI integration builds on. No D-Bus
connection is opened yet.

- `atspi_bus.h/.c` — well-known names, paths, and interfaces
  (`org.a11y.Bus`, `org.a11y.atspi.Registry`, `Accessible`,
  `Action`, `Component`, `Text`, `Value`, `Cache`) plus
  `atspi_bus_address()` from `AT_SPI_BUS_ADDRESS`.
- `atspi_role.h/.c` — `atspi_role_t` with at-spi2-core numeric ids.
  Unknown wire ids map to `ATSPI_ROLE_UNKNOWN` so new roles pass
  through.
- `atspi_state.h/.c` — `atspi_state_t` names plus
  `atspi_state_is_sky()` marking the sky-compatible subset.
- `atspi_error.h/.c` — `atspi_err_t` codes (`UNAVAILABLE` /
  `TIMEOUT` / `NOT_FOUND` / `ACTION_FAILED` / `INVALID_INPUT` /
  `NOMEM`) with name and message helpers.
- `atspi_node.h/.c` — owned tree node (`id`, `role`, origin
  `bus_name`/`path`, `name`, `description`, `value`, deduped
  `states`/`actions`, owned `children`) with
  `atspi_node_find_by_id()`.
- `atspi_client.h/.c` — `struct atspi_client` stub (`backend`
  `"unavailable"`); every operation returns
  `ATSPI_ERR_UNAVAILABLE`. `atspi_is_available()` reports an
  explicit bus address; registry introspection arrives with D-Bus.
- `atspi_convert.h/.c` — `atspi_node_format()` (condensed
  `role "name" [id=N] (states) {actions}` text mirroring
  sky-compatible) and case-insensitive `atspi_node_matches()`.
- `atspi.h` — umbrella header.

## Future integration points

1. Add a D-Bus backend filling `struct atspi_node` from
   `Cache.GetItems` / `Accessible` / `Action` and return it from
   `atspi_client_new()` when the bus is reachable.
2. Extend `atspi_is_available()` with registry introspection once
   D-Bus exists.
3. Wire the daemon and `sky-compatible`'s `get_window_state` to
   prefer AT-SPI snapshots (`ax_tree_source: "at_spi"`) with the
   current X11 fallback, and route `element_id` input plus
   `perform_secondary_action` through the action interface.

## Testing

Run from this directory:

- `make` — builds `libatspi.a`.
- `make test` — builds and runs the role, node, client, and
  convert unit tests.
