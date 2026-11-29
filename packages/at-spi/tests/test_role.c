#include <assert.h>
#include <stdio.h>

#include "../atspi_role.h"

int main(void)
{
	assert(atspi_role_from_id(43) == ATSPI_ROLE_PUSH_BUTTON);
	assert(atspi_role_from_id(68) == ATSPI_ROLE_WINDOW);
	assert(atspi_role_from_id(74) == ATSPI_ROLE_APPLICATION);
	assert(atspi_role_from_id(60) == ATSPI_ROLE_TEXT);
	assert(atspi_role_from_id(9999) == ATSPI_ROLE_UNKNOWN);
	assert(atspi_role_from_id(-1) == ATSPI_ROLE_UNKNOWN);
	assert(atspi_role_to_id(ATSPI_ROLE_PUSH_BUTTON) == 43);
	assert(atspi_role_to_id(ATSPI_ROLE_WINDOW) == 68);
	assert(atspi_role_to_id(ATSPI_ROLE_LAST) == -1);
	printf("role push_button=%d window=%d unknown=%d\n", atspi_role_to_id(ATSPI_ROLE_PUSH_BUTTON),
	       atspi_role_to_id(ATSPI_ROLE_WINDOW), atspi_role_from_id(9999));
	return 0;
}
