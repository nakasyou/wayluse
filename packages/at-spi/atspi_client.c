#include "atspi_client.h"
#include "atspi_bus.h"

#include <stdlib.h>

struct atspi_client {
	const char *backend;
};

struct atspi_client *atspi_client_new(void)
{
	struct atspi_client *client = calloc(1, sizeof(*client));
	if (client == NULL)
		return NULL;
	client->backend = "unavailable";
	return client;
}

void atspi_client_free(struct atspi_client *client)
{
	free(client);
}

const char *atspi_client_backend(const struct atspi_client *client)
{
	if (client == NULL)
		return "unavailable";
	return client->backend;
}

atspi_err_t atspi_client_list_applications(struct atspi_client *client)
{
	(void)client;
	return ATSPI_ERR_UNAVAILABLE;
}

atspi_err_t atspi_client_get_tree(struct atspi_client *client, const char *app)
{
	(void)client;
	(void)app;
	return ATSPI_ERR_UNAVAILABLE;
}

atspi_err_t atspi_client_get_node(struct atspi_client *client, const char *app, const char *id)
{
	(void)client;
	(void)app;
	(void)id;
	return ATSPI_ERR_UNAVAILABLE;
}

atspi_err_t atspi_client_perform_action(struct atspi_client *client, const char *app,
					const char *id, const char *action)
{
	(void)client;
	(void)app;
	(void)id;
	(void)action;
	return ATSPI_ERR_UNAVAILABLE;
}

atspi_err_t atspi_client_snapshot(struct atspi_client *client, const char *app)
{
	(void)client;
	(void)app;
	return ATSPI_ERR_UNAVAILABLE;
}

int atspi_is_available(void)
{
	return atspi_bus_address() != NULL;
}
