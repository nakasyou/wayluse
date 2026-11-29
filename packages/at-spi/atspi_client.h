#ifndef ATSPI_CLIENT_H
#define ATSPI_CLIENT_H

#include "atspi_error.h"
#include "atspi_node.h"

#include <stddef.h>
#include <stdint.h>

struct atspi_client;

struct atspi_app_info {
	char *bus_name;
	char *path;
	char *name;
	uint32_t pid;
};

struct atspi_app_list {
	struct atspi_app_info *apps;
	size_t count;
};

struct atspi_walk_opts {
	size_t max_nodes;
	size_t max_depth;
	int prune_web_documents; /* non-zero stops recursion inside document_web / embedded */
};

/* Connect using explicit bus address, or discover from AT_SPI_BUS_ADDRESS / org.a11y.Bus.
 * Always returns a handle on success; check atspi_client_backend(client) ("dbus" vs "unavailable"). */
struct atspi_client *atspi_client_connect(const char *bus_addr);
struct atspi_client *atspi_client_new(void);
void atspi_client_free(struct atspi_client *client);

/* Backend id, e.g. "dbus" or "unavailable". Never NULL for a live handle. */
const char *atspi_client_backend(const struct atspi_client *client);

/* Enumerate registered AT-SPI applications with their unique bus name, root path, Name, and PID. */
atspi_err_t atspi_client_list_apps(struct atspi_client *client, struct atspi_app_list *out_list);
void atspi_app_list_free(struct atspi_app_list *list);

/* Capture an owned AT-SPI node tree for a window matched by PID, app_id, and/or title. */
atspi_err_t atspi_client_snapshot_window(struct atspi_client *client, uint32_t pid,
					 const char *app_id, const char *title,
					 const struct atspi_walk_opts *opts,
					 struct atspi_node **out_root);

/* Execute semantic AT-SPI actions on a live accessible object. */
atspi_err_t atspi_client_do_action(struct atspi_client *client, const char *bus_name,
				   const char *path, const char *action_name);
atspi_err_t atspi_client_set_text(struct atspi_client *client, const char *bus_name,
				  const char *path, const char *text);
atspi_err_t atspi_client_set_value(struct atspi_client *client, const char *bus_name,
				   const char *path, double value);
atspi_err_t atspi_client_grab_focus(struct atspi_client *client, const char *bus_name,
				    const char *path);
atspi_err_t atspi_client_select_child(struct atspi_client *client, const char *bus_name,
				      const char *path, int32_t child_index);
atspi_err_t atspi_client_get_extents(struct atspi_client *client, const char *bus_name,
				     const char *path, struct atspi_rect *out_rect);

/* High-level compatibility entry points. */
atspi_err_t atspi_client_list_applications(struct atspi_client *client);
atspi_err_t atspi_client_get_tree(struct atspi_client *client, const char *app);
atspi_err_t atspi_client_get_node(struct atspi_client *client, const char *app, const char *id);
atspi_err_t atspi_client_perform_action(struct atspi_client *client, const char *app,
					const char *id, const char *action);
atspi_err_t atspi_client_snapshot(struct atspi_client *client, const char *app);

/* Non-zero when an AT-SPI bus is configured or reachable via session org.a11y.Bus. */
int atspi_is_available(void);

#endif
