#ifndef WAYLAND_EVENTS_H
#define WAYLAND_EVENTS_H

#include <stddef.h>
#include <stdint.h>
#include "pointer_registry.h"

#define PROXY_ID_LIMIT (4 + 6 * POINTER_LIMIT)

struct wayland_events {
	unsigned char *bytes;
	size_t len, cap;
	uint32_t ids[PROXY_ID_LIMIT];
	uint32_t permanent_id;
	int id_released[PROXY_ID_LIMIT];
	int guarded_live[PROXY_ID_LIMIT];
	size_t nids;
	int reserve_enabled, globals_bound, guarded_mode;
	uint32_t borrowed_compositor, borrowed_shm;
	uint32_t registry, compositor_name, shm_name, subcompositor_name;
	uint32_t compositor_version, shm_version, subcompositor_version;
	uint32_t buffer_ids[2 * POINTER_LIMIT];
	int buffer_released[2 * POINTER_LIMIT];
};

/* Appends received bytes and returns complete, client-visible messages.
 * IDs withheld from delete_id remain reserved for the proxy until disconnect. */
int wayland_events_feed(struct wayland_events *state, const void *input,
			size_t len, unsigned char **output, size_t *outlen);
void wayland_events_free(struct wayland_events *state);

#endif
