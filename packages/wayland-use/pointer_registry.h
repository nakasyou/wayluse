#ifndef POINTER_REGISTRY_H
#define POINTER_REGISTRY_H

#include <stdint.h>

#define POINTER_LIMIT 8
#define POINTER_LABEL_SIZE 128

struct pointer_identity {
	int allocated;
	uint32_t color;
	char label[POINTER_LABEL_SIZE];
};

struct pointer_registry {
	struct pointer_identity entries[POINTER_LIMIT];
};

/* requested_id is -1 for automatic allocation; returns the ID or -1. */
int pointer_registry_create(struct pointer_registry *registry, int requested_id,
			    const char *label);
int pointer_registry_remove(struct pointer_registry *registry, int id);
const struct pointer_identity *pointer_registry_get(const struct pointer_registry *registry,
						    int id);

#endif
