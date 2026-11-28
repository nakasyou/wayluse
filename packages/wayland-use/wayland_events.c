#include "wayland_events.h"

#include <stdlib.h>
#include <string.h>

static uint32_t read_u32(const unsigned char *p)
{
	uint32_t value;
	memcpy(&value, p, sizeof(value));
	return value;
}

static int has_id(const struct wayland_events *s, uint32_t id)
{
	if (!id) return 0;
	if (id && id == s->permanent_id) return 1;
	for (size_t i = 0; i < s->nids; i++)
		if (s->ids[i] == id)
			return 1;
	return 0;
}

int wayland_events_feed(struct wayland_events *s, const void *input,
			size_t len, unsigned char **output, size_t *outlen)
{
	if (len > SIZE_MAX - s->len)
		return -1;
	if (s->len + len > s->cap) {
		size_t capacity = s->len + len;
		unsigned char *bytes = realloc(s->bytes, capacity);
		if (!bytes)
			return -1;
		s->bytes = bytes;
		s->cap = capacity;
	}
	if (len)
		memcpy(s->bytes + s->len, input, len);
	s->len += len;
	unsigned char *result = malloc(s->len ? s->len : 1);
	if (!result)
		return -1;
	size_t pos = 0, written = 0;
	while (s->len - pos >= 8) {
		const unsigned char *m = s->bytes + pos;
		uint32_t object = read_u32(m), header = read_u32(m + 4);
		uint32_t size = header >> 16, opcode = header & 0xffff;
		if (size < 8 || size % 4) {
			free(result);
			return -1;
		}
		if (s->len - pos < size)
			break;
		int drop = has_id(s, object);
		if (object == s->registry && object && opcode == 0 && size >= 24) {
			uint32_t name = read_u32(m + 8), slen = read_u32(m + 12);
			size_t padded = ((size_t)slen + 3) & ~(size_t)3;
			if (slen && padded <= size - 20 && m[16 + slen - 1] == 0) {
				const char *iface = (const char *)m + 16;
				uint32_t version = read_u32(m + 16 + padded);
				if (!strcmp(iface, "wl_compositor")) {
					s->compositor_name = name; s->compositor_version = version;
				} else if (!strcmp(iface, "wl_shm")) {
					s->shm_name = name; s->shm_version = version;
				} else if (!strcmp(iface, "wl_subcompositor")) {
					s->subcompositor_name = name; s->subcompositor_version = version;
				}
			}
		}
		for (int i = 0; i < 2 * POINTER_LIMIT; i++)
			if (object && object == s->buffer_ids[i] && opcode == 0)
				s->buffer_released[i] = 1;
		if (object == 1 && opcode == 1 && size == 12) {
			uint32_t id = read_u32(m + 8);
			if (has_id(s, id)) {
				for (size_t i = 0; i < s->nids; i++)
					if (s->ids[i] == id) {
						s->id_released[i] = 1;
						s->guarded_live[i] = 0;
					}
				drop = 1;
			}
			else if (s->guarded_mode && !s->permanent_id && id > 1) {
				s->permanent_id = id;
				drop = 1;
			}
			else if (s->reserve_enabled && id > 1 && s->nids < PROXY_ID_LIMIT) {
				s->ids[s->nids++] = id;
				drop = 1;
			}
		}
		if (!drop) {
			memcpy(result + written, m, size);
			written += size;
		}
		pos += size;
	}
	if (pos)
		memmove(s->bytes, s->bytes + pos, s->len - pos);
	s->len -= pos;
	*output = result;
	*outlen = written;
	return 0;
}

void wayland_events_free(struct wayland_events *s)
{
	free(s->bytes);
	memset(s, 0, sizeof(*s));
}
