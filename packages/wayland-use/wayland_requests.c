#include "wayland_requests.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static uint32_t word(const unsigned char *p)
{
	uint32_t value;
	memcpy(&value, p, sizeof(value));
	return value;
}

int wayland_requests_hold(struct wayland_requests *s, const void *input, size_t len)
{
	if (!s || (len && !input)) {
		errno = EINVAL;
		return -1;
	}
	if (len > WAYLAND_REQUEST_LIMIT - s->len) {
		errno = ENOBUFS;
		return -1;
	}
	if (s->len + len > s->cap) {
		size_t cap = s->len + len;
		void *p = realloc(s->bytes, cap);
		if (!p) return -1;
		s->bytes = p;
		s->cap = cap;
	}
	if (len) memcpy(s->bytes + s->len, input, len);
	s->len += len;
	return 0;
}

int wayland_requests_feed(struct wayland_requests *s, const void *input,
			  size_t len, const uint32_t *guarded, size_t nguarded,
			  unsigned char **output, size_t *outlen)
{
	if (!output || !outlen || (nguarded && !guarded)) { errno = EINVAL; return -1; }
	if (wayland_requests_hold(s, input, len) < 0) return -1;
	unsigned char *result = malloc(s->len ? s->len : 1);
	if (!result) return -1;
	size_t pos = 0;
	s->collision = 0;
	s->collision_id = 0;
	while (s->len - pos >= 8) {
		const unsigned char *m = s->bytes + pos;
		uint32_t size = word(m + 4) >> 16;
		if (size < 8 || size % 4) {
			free(result);
			errno = EPROTO;
			return -1;
		}
		if (s->len - pos < size) break;
		for (size_t off = 0; off < size && !s->collision; off += 4) {
			uint32_t v = word(m + off);
			for (size_t i = 0; i < nguarded; i++)
				if (guarded[i] && v == guarded[i]) {
					s->collision = 1; s->collision_id = v; break;
				}
		}
		if (s->collision) break;
		memcpy(result + pos, m, size);
		pos += size;
	}
	if (pos) memmove(s->bytes, s->bytes + pos, s->len - pos);
	s->len -= pos;
	*output = result;
	*outlen = pos;
	return 0;
}

void wayland_requests_free(struct wayland_requests *s)
{
	if (!s) return;
	free(s->bytes);
	memset(s, 0, sizeof(*s));
}
