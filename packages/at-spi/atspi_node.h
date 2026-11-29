#ifndef ATSPI_NODE_H
#define ATSPI_NODE_H

#include <stddef.h>
#include <stdint.h>

#include "atspi_role.h"
#include "atspi_state.h"

struct atspi_rect {
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
};

/* One node of an AT-SPI tree snapshot. Filled from D-Bus Accessible /
 * Component / Action / Text / Value replies. */

struct atspi_node {
	char *id;
	atspi_role_t role;
	char *bus_name; /* origin reference, may be NULL */
	char *path;	    /* origin reference, may be NULL */
	char *name;	    /* may be NULL */
	char *description;  /* may be NULL */
	char *value;	    /* may be NULL */
	atspi_state_t *states;
	size_t nstates, cap_states;
	char **actions;
	size_t nactions, cap_actions;
	struct atspi_node **children;
	size_t nchildren, cap_children;
	char *role_name; /* raw role string if available, may be NULL */
	struct atspi_rect bounds;
	int has_bounds;
};

struct atspi_node *atspi_node_new(const char *id, atspi_role_t role);
void atspi_node_free(struct atspi_node *node);

/* All setters copy their input. Non-zero on success. */
int atspi_node_set_origin(struct atspi_node *node, const char *bus_name, const char *path);
int atspi_node_set_name(struct atspi_node *node, const char *name);
int atspi_node_set_description(struct atspi_node *node, const char *description);
int atspi_node_set_value(struct atspi_node *node, const char *value);
int atspi_node_set_role_name(struct atspi_node *node, const char *role_name);
void atspi_node_set_bounds(struct atspi_node *node, int32_t x, int32_t y, int32_t width,
			   int32_t height);
int atspi_node_add_state(struct atspi_node *node, atspi_state_t state);
int atspi_node_add_action(struct atspi_node *node, const char *action);

/* Takes ownership of child on success. Non-zero on success. */
int atspi_node_add_child(struct atspi_node *parent, struct atspi_node *child);

/* Depth-first search by snapshot id. NULL when absent. */
struct atspi_node *atspi_node_find_by_id(struct atspi_node *root, const char *id);

size_t atspi_node_child_count(const struct atspi_node *node);
size_t atspi_node_state_count(const struct atspi_node *node);

#endif
