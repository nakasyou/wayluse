#include "pointer_registry.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

int pointer_registry_create(struct pointer_registry *registry, int id,
			    const char *label)
{
	if (!registry || id < -1 || id >= POINTER_LIMIT ||
	    (id == -1 && (!label || !*label))) {
		errno = EINVAL;
		return -1;
	}
	if (label && (strlen(label) >= POINTER_LABEL_SIZE || strchr(label, '\n'))) {
		errno = EINVAL;
		return -1;
	}
	if (id == -1) {
		for (int i = 0; i < POINTER_LIMIT; i++)
			if (!registry->entries[i].allocated) {
				id = i;
				break;
			}
		if (id == -1) {
			errno = ENOSPC;
			return -1;
		}
	}
	struct pointer_identity *p = &registry->entries[id];
	if (p->allocated) {
		errno = EEXIST;
		return -1;
	}
	uint32_t color;
	if (getrandom(&color, sizeof(color), 0) != sizeof(color))
		color = (uint32_t)rand();
	p->color = 0xff000000 | (color & 0xffffff);
	p->allocated = 1;
	if (label)
		memcpy(p->label, label, strlen(label) + 1);
	else
		p->label[0] = 0;
	return id;
}

int pointer_registry_remove(struct pointer_registry *registry, int id)
{
	if (!pointer_registry_get(registry, id)) {
		errno = ENOENT;
		return -1;
	}
	memset(&registry->entries[id], 0, sizeof(registry->entries[id]));
	return 0;
}

const struct pointer_identity *pointer_registry_get(const struct pointer_registry *registry,
						    int id)
{
	if (!registry || id < 0 || id >= POINTER_LIMIT || !registry->entries[id].allocated)
		return NULL;
	return &registry->entries[id];
}
