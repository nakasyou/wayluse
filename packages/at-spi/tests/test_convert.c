#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../atspi_convert.h"

int main(void)
{
	struct atspi_node *root = atspi_node_new("1", ATSPI_ROLE_WINDOW);
	struct atspi_node *btn = atspi_node_new("2", ATSPI_ROLE_PUSH_BUTTON);
	char *text;

	assert(root != NULL && btn != NULL);
	assert(atspi_node_set_name(root, "terminal"));
	assert(atspi_node_add_state(root, ATSPI_STATE_ENABLED));
	assert(atspi_node_add_state(root, ATSPI_STATE_FOCUSED));
	assert(atspi_node_set_name(btn, "Save"));
	assert(atspi_node_add_action(btn, "click"));
	assert(atspi_node_add_child(root, btn));
	text = atspi_node_format(root);
	assert(text != NULL);
	assert(strstr(text, "window \"terminal\"") != NULL);
	assert(strstr(text, "[id=1]") != NULL);
	assert(strstr(text, "push_button") != NULL);
	printf("%s\n", text);
	assert(atspi_node_matches(root, "TERM"));
	assert(atspi_node_matches(btn, "save"));
	assert(!atspi_node_matches(btn, "editor"));
	free(text);
	atspi_node_free(root);
	printf("convert ok\n");
	return 0;
}
