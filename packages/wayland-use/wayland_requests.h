#ifndef WAYLAND_REQUESTS_H
#define WAYLAND_REQUESTS_H

#include <stddef.h>
#include <stdint.h>

#define WAYLAND_REQUEST_LIMIT (4u * 1024u * 1024u)

struct wayland_requests {
	unsigned char *bytes;
	size_t len, cap;
	int collision;
	uint32_t collision_id;
};
int wayland_requests_hold(struct wayland_requests *, const void *input, size_t len);

/* Emit only complete requests before the first word matching a guarded ID.
 * A collision leaves that complete request and all later data buffered. */
int wayland_requests_feed(struct wayland_requests *state,
			  const void *input, size_t len,
			  const uint32_t *guarded, size_t nguarded,
			  unsigned char **output, size_t *outlen);
void wayland_requests_free(struct wayland_requests *state);

#endif
