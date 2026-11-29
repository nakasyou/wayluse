#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../atspi_client.h"
#include "../atspi_error.h"

int main(void)
{
	struct atspi_client *client;

	unsetenv("AT_SPI_BUS_ADDRESS");
	setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/tmp/atspi-nonexistent-test.sock", 1);
	unsetenv("XDG_RUNTIME_DIR");

	client = atspi_client_new();
	assert(client != NULL);
	assert(strcmp(atspi_client_backend(client), "unavailable") == 0);
	assert(atspi_client_list_applications(client) == ATSPI_ERR_UNAVAILABLE);
	assert(atspi_client_get_tree(client, "foot") == ATSPI_ERR_UNAVAILABLE);
	assert(atspi_client_get_node(client, "foot", "1") == ATSPI_ERR_UNAVAILABLE);
	assert(atspi_client_perform_action(client, "foot", "1", "click") ==
	       ATSPI_ERR_UNAVAILABLE);
	assert(atspi_client_snapshot(client, "foot") == ATSPI_ERR_UNAVAILABLE);
	assert(atspi_is_available() == 0);
	assert(strcmp(atspi_err_name(ATSPI_ERR_UNAVAILABLE), "unavailable") == 0);
	atspi_client_free(client);
	printf("client backend=unavailable err=%s available=0\n",
	       atspi_err_name(ATSPI_ERR_UNAVAILABLE));
	return 0;
}
