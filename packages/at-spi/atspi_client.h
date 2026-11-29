#ifndef ATSPI_CLIENT_H
#define ATSPI_CLIENT_H

#include "atspi_error.h"

/* Future AT-SPI backend handle. The D-Bus implementation does not
 * exist yet; every operation reports ATSPI_ERR_UNAVAILABLE until it
 * lands. This header fixes the method shapes so wayland-use can be
 * wired without changing call sites. */

struct atspi_client;

struct atspi_client *atspi_client_new(void);
void atspi_client_free(struct atspi_client *client);

/* Backend id, e.g. "unavailable". Never NULL for a live handle. */
const char *atspi_client_backend(const struct atspi_client *client);

atspi_err_t atspi_client_list_applications(struct atspi_client *client);
atspi_err_t atspi_client_get_tree(struct atspi_client *client, const char *app);
atspi_err_t atspi_client_get_node(struct atspi_client *client, const char *app, const char *id);
atspi_err_t atspi_client_perform_action(struct atspi_client *client, const char *app,
					const char *id, const char *action);
atspi_err_t atspi_client_snapshot(struct atspi_client *client, const char *app);

/* Non-zero when an explicit bus address is configured
 * (ATSPI_BUS_ADDRESS_ENV). Registry introspection arrives with
 * the D-Bus backend. */
int atspi_is_available(void);

#endif
