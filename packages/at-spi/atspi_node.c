#include "atspi_node.h"

#include <stdlib.h>
#include <string.h>

static char *dup_str(const char *s)
{
	size_t len;
	char *out;

	if (s == NULL)
		return NULL;
	len = strlen(s) + 1;
	out = malloc(len);
	if (out == NULL)
		return NULL;
	memcpy(out, s, len);
	return out;
}

struct atspi_node *atspi_node_new(const char *id, atspi_role_t role)
{
	struct atspi_node *node;

	if (id == NULL)
		return NULL;
	node = calloc(1, sizeof(*node));
	if (node == NULL)
		return NULL;
	node->id = dup_str(id);
	if (node->id == NULL) {
		free(node);
		return NULL;
	}
	node->role = atspi_role_from_id((int)role);
	return node;
}

void atspi_node_free(struct atspi_node *node)
{
	size_t i;

	if (node == NULL)
		return;
	free(node->id);
	free(node->bus_name);
	free(node->path);
	free(node->name);
	free(node->description);
	free(node->value);
	free(node->role_name);
	free(node->states);
	for (i = 0; i < node->nactions; i++)
		free(node->actions[i]);
	free(node->actions);
	for (i = 0; i < node->nchildren; i++)
		atspi_node_free(node->children[i]);
	free(node->children);
	free(node);
}

int atspi_node_set_origin(struct atspi_node *node, const char *bus_name, const char *path)
{
	char *b, *p;

	if (node == NULL || bus_name == NULL || path == NULL)
		return 0;
	b = dup_str(bus_name);
	p = dup_str(path);
	if (b == NULL || p == NULL) {
		free(b);
		free(p);
		return 0;
	}
	free(node->bus_name);
	free(node->path);
	node->bus_name = b;
	node->path = p;
	return 1;
}

static int set_field(char **field, const char *value)
{
	char *copy;

	if (field == NULL)
		return 0;
	if (value == NULL) {
		free(*field);
		*field = NULL;
		return 1;
	}
	copy = dup_str(value);
	if (copy == NULL)
		return 0;
	free(*field);
	*field = copy;
	return 1;
}

int atspi_node_set_name(struct atspi_node *node, const char *name)
{
	if (node == NULL)
		return 0;
	return set_field(&node->name, name);
}

int atspi_node_set_description(struct atspi_node *node, const char *description)
{
	if (node == NULL)
		return 0;
	return set_field(&node->description, description);
}

int atspi_node_set_value(struct atspi_node *node, const char *value)
{
	if (node == NULL)
		return 0;
	return set_field(&node->value, value);
}

int atspi_node_set_role_name(struct atspi_node *node, const char *role_name)
{
	if (node == NULL)
		return 0;
	return set_field(&node->role_name, role_name);
}

void atspi_node_set_bounds(struct atspi_node *node, int32_t x, int32_t y, int32_t width,
			   int32_t height)
{
	if (node == NULL)
		return;
	node->bounds.x = x;
	node->bounds.y = y;
	node->bounds.width = width;
	node->bounds.height = height;
	node->has_bounds = 1;
}

int atspi_node_add_state(struct atspi_node *node, atspi_state_t state)
{
	atspi_state_t *next;
	size_t i;

	if (node == NULL || state < ATSPI_STATE_INVALID || state >= ATSPI_STATE_LAST)
		return 0;
	for (i = 0; i < node->nstates; i++) {
		if (node->states[i] == state)
			return 1;
	}
	if (node->nstates == node->cap_states) {
		size_t cap = node->cap_states == 0 ? 4 : node->cap_states * 2;
		next = realloc(node->states, cap * sizeof(*next));
		if (next == NULL)
			return 0;
		node->states = next;
		node->cap_states = cap;
	}
	node->states[node->nstates++] = state;
	return 1;
}

int atspi_node_add_action(struct atspi_node *node, const char *action)
{
	char **next;
	char *copy;
	size_t i;

	if (node == NULL || action == NULL)
		return 0;
	for (i = 0; i < node->nactions; i++) {
		if (strcmp(node->actions[i], action) == 0)
			return 1;
	}
	copy = dup_str(action);
	if (copy == NULL)
		return 0;
	if (node->nactions == node->cap_actions) {
		size_t cap = node->cap_actions == 0 ? 4 : node->cap_actions * 2;
		next = realloc(node->actions, cap * sizeof(*next));
		if (next == NULL) {
			free(copy);
			return 0;
		}
		node->actions = next;
		node->cap_actions = cap;
	}
	node->actions[node->nactions++] = copy;
	return 1;
}

int atspi_node_add_child(struct atspi_node *parent, struct atspi_node *child)
{
	struct atspi_node **next;

	if (parent == NULL || child == NULL)
		return 0;
	if (parent->nchildren == parent->cap_children) {
		size_t cap = parent->cap_children == 0 ? 4 : parent->cap_children * 2;
		next = realloc(parent->children, cap * sizeof(*next));
		if (next == NULL)
			return 0;
		parent->children = next;
		parent->cap_children = cap;
	}
	parent->children[parent->nchildren++] = child;
	return 1;
}

struct atspi_node *atspi_node_find_by_id(struct atspi_node *root, const char *id)
{
	size_t i;

	if (root == NULL || id == NULL)
		return NULL;
	if (strcmp(root->id, id) == 0)
		return root;
	for (i = 0; i < root->nchildren; i++) {
		struct atspi_node *found = atspi_node_find_by_id(root->children[i], id);
		if (found != NULL)
			return found;
	}
	return NULL;
}

size_t atspi_node_child_count(const struct atspi_node *node)
{
	return node == NULL ? 0 : node->nchildren;
}

size_t atspi_node_state_count(const struct atspi_node *node)
{
	return node == NULL ? 0 : node->nstates;
}
