#ifndef ATSPI_DBUS_H
#define ATSPI_DBUS_H

#include "atspi_error.h"
#include "atspi_node.h"

#include <stddef.h>
#include <stdint.h>

struct atspi_dbus_conn;

struct atspi_dbus_ref {
	char *bus_name;
	char *path;
};

/* Parse a unix:path=... or unix:abstract=... D-Bus address. Returns 0 on success. */
int atspi_dbus_parse_unix_addr(const char *addr, char *out, size_t cap, int *abstract);

/* Discover the AT-SPI bus address from AT_SPI_BUS_ADDRESS or session bus org.a11y.Bus. */
atspi_err_t atspi_dbus_resolve_a11y_address(char *out, size_t cap, int timeout_ms);

/* Open a D-Bus client connection (SASL EXTERNAL + Hello). Returns ATSPI_OK on success. */
atspi_err_t atspi_dbus_connect(const char *addr, int timeout_ms, struct atspi_dbus_conn **out);
void atspi_dbus_close(struct atspi_dbus_conn *conn);

void atspi_dbus_ref_list_free(struct atspi_dbus_ref *refs, size_t count);
void atspi_dbus_str_list_free(char **strs, size_t count);

atspi_err_t atspi_dbus_call_get_pid(struct atspi_dbus_conn *conn, const char *bus_name,
				    uint32_t *out_pid);
atspi_err_t atspi_dbus_call_get_children(struct atspi_dbus_conn *conn, const char *dest,
					 const char *path, struct atspi_dbus_ref **out_refs,
					 size_t *out_count);
atspi_err_t atspi_dbus_call_get_interfaces(struct atspi_dbus_conn *conn, const char *dest,
					   const char *path, char ***out_ifaces,
					   size_t *out_count);
atspi_err_t atspi_dbus_call_get_role(struct atspi_dbus_conn *conn, const char *dest,
				     const char *path, uint32_t *out_role);
atspi_err_t atspi_dbus_call_get_role_name(struct atspi_dbus_conn *conn, const char *dest,
					  const char *path, char **out_name);
atspi_err_t atspi_dbus_call_get_state(struct atspi_dbus_conn *conn, const char *dest,
				      const char *path, uint64_t *out_bits);
atspi_err_t atspi_dbus_call_get_prop_string(struct atspi_dbus_conn *conn, const char *dest,
					    const char *path, const char *iface,
					    const char *prop, char **out_str);
atspi_err_t atspi_dbus_call_get_prop_double(struct atspi_dbus_conn *conn, const char *dest,
					    const char *path, const char *iface,
					    const char *prop, double *out_val);
atspi_err_t atspi_dbus_call_get_prop_i32(struct atspi_dbus_conn *conn, const char *dest,
					 const char *path, const char *iface,
					 const char *prop, int32_t *out_val);
atspi_err_t atspi_dbus_call_set_prop_double(struct atspi_dbus_conn *conn, const char *dest,
					    const char *path, const char *iface,
					    const char *prop, double val);
atspi_err_t atspi_dbus_call_get_extents(struct atspi_dbus_conn *conn, const char *dest,
					const char *path, uint32_t coord_type,
					struct atspi_rect *out_rect);
atspi_err_t atspi_dbus_call_grab_focus(struct atspi_dbus_conn *conn, const char *dest,
				       const char *path, int *out_ok);
atspi_err_t atspi_dbus_call_get_actions(struct atspi_dbus_conn *conn, const char *dest,
					const char *path, char ***out_names,
					size_t *out_count);
atspi_err_t atspi_dbus_call_get_action_name(struct atspi_dbus_conn *conn, const char *dest,
					    const char *path, int32_t index, char **out_name);
atspi_err_t atspi_dbus_call_do_action(struct atspi_dbus_conn *conn, const char *dest,
				      const char *path, int32_t index, int *out_ok);
atspi_err_t atspi_dbus_call_get_text(struct atspi_dbus_conn *conn, const char *dest,
				     const char *path, int32_t start_offset, int32_t end_offset,
				     char **out_text);
atspi_err_t atspi_dbus_call_set_text_contents(struct atspi_dbus_conn *conn, const char *dest,
					      const char *path, const char *text, int *out_ok);
atspi_err_t atspi_dbus_call_select_child(struct atspi_dbus_conn *conn, const char *dest,
					 const char *path, int32_t child_index, int *out_ok);

#endif
