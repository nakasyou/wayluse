#include "atspi_bus.h"

#include <stdlib.h>

const char *atspi_bus_address(void)
{
	const char *addr = getenv(ATSPI_BUS_ADDRESS_ENV);
	if (addr == NULL || addr[0] == '\0')
		return NULL;
	return addr;
}
