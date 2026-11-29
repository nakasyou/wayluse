#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../atspi_node.h"

int main(void)
{
	struct atspi_node *root = atspi_node_new("1", ATSPI_ROLE_WINDOW);
	struct atspi_node *btn = atspi_node_new("2", ATSPI_ROLE_PUSH_BUTTON);
	struct atspi_node *found;

	assert(root != NULL && btn != NULL);
	assert(atspi_node_set_name(root, "terminal"));
	assert(atspi_node_set_origin(root, ":1.42", "/org/a11y/atspi/accessible/1"));
	assert(atspi_node_add_state(root, ATSPI_STATE_ENABLED));
	assert(atspi_node_add_state(root, ATSPI_STATE_ENABLED));
	assert(atspi_node_state_count(root) == 1);
	assert(atspi_node_set_name(btn, "Save"));
	assert(atspi_node_add_action(btn, "click"));
	assert(atspi_node_add_action(btn, "click"));
	assert(atspi_node_add_child(root, btn));
	assert(atspi_node_child_count(root) == 1);
	found = atspi_node_find_by_id(root, "2");
	assert(found == btn);
	assert(atspi_node_find_by_id(root, "99") == NULL);
	assert(strcmp(found->name, "Save") == 0);
	atspi_node_free(root);
	printf("node children=1 states=1 found=2\n");
	return 0;
}
