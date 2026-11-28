#ifndef WAYLAND_BOOTSTRAP_H
#define WAYLAND_BOOTSTRAP_H

#include <stddef.h>
#include <stdint.h>
#include "wayland_events.h"

/* Keep the private range uncommon in ordinary numeric request arguments.
 * Dense allocation below it is required by libwayland's object map. */
#define WAYLAND_PRIVATE_FIRST 6011u
#define WAYLAND_PRIVATE_COUNT PROXY_ID_LIMIT
#define WAYLAND_PRIVATE_LAST (WAYLAND_PRIVATE_FIRST + WAYLAND_PRIVATE_COUNT - 1u)

struct wayland_bootstrap {
	uint32_t next_id;
	uint32_t outstanding;
	unsigned char seen[(WAYLAND_PRIVATE_LAST + 8u) / 8u];
	unsigned char done[(WAYLAND_PRIVATE_LAST + 8u) / 8u];
	unsigned char partial[12];
	size_t partial_len;
};

/* Fill a buffer with complete wl_display.sync requests. Returns bytes written. */
size_t wayland_bootstrap_requests(struct wayland_bootstrap *, void *out, size_t cap);
/* Consume an event. Returns 1 for a bootstrap event, 0 for anything else,
 * and -1 for a malformed or duplicate bootstrap event. */
int wayland_bootstrap_event(struct wayland_bootstrap *, const void *event, size_t len);
/* Consume the initial compositor stream before application traffic starts. */
int wayland_bootstrap_feed(struct wayland_bootstrap *, const void *input, size_t len);
int wayland_bootstrap_complete(const struct wayland_bootstrap *);

#endif
