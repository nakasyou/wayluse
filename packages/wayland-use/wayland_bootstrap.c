#include "wayland_bootstrap.h"

#include <string.h>

size_t wayland_bootstrap_requests(struct wayland_bootstrap *s, void *out, size_t cap)
{
	if (!s || !out) return 0;
	if (!s->next_id) s->next_id = 2;
	size_t n = 0;
	while (s->next_id <= WAYLAND_PRIVATE_LAST && cap - n >= 12) {
		uint32_t request[] = {1, 12u << 16, s->next_id++};
		memcpy((unsigned char *)out + n, request, sizeof(request));
		n += sizeof(request);
		s->outstanding++;
	}
	return n;
}

int wayland_bootstrap_event(struct wayland_bootstrap *s, const void *event, size_t len)
{
	if (!s || !event || len < 8) return -1;
	uint32_t header[3] = {0};
	memcpy(header, event, len < sizeof(header) ? len : sizeof(header));
	uint32_t size = header[1] >> 16, opcode = header[1] & 0xffff;
	if (size != len || size < 8 || size % 4) return -1;
	if (header[0] >= 2 && header[0] < s->next_id && opcode == 0 && size == 12) {
		uint32_t id = header[0];
		unsigned char mask = (unsigned char)(1u << (id & 7));
		if ((s->done[id >> 3] & mask) || (s->seen[id >> 3] & mask)) return -1;
		s->done[id >> 3] |= mask;
		return 1;
	}
	if (header[0] == 1 && opcode == 1 && size == 12 && header[2] >= 2 && header[2] < s->next_id) {
		uint32_t id = header[2];
		unsigned char mask = (unsigned char)(1u << (id & 7));
		if (!(s->done[id >> 3] & mask) || (s->seen[id >> 3] & mask) || !s->outstanding) return -1;
		s->seen[id >> 3] |= mask;
		s->outstanding--;
		return 1;
	}
	return 0;
}

int wayland_bootstrap_feed(struct wayland_bootstrap *s, const void *input, size_t len)
{
	if (!s || (len && !input)) return -1;
	const unsigned char *p = input;
	while (len) {
		size_t n = sizeof(s->partial) - s->partial_len;
		if (n > len) n = len;
		memcpy(s->partial + s->partial_len, p, n);
		s->partial_len += n;
		p += n;
		len -= n;
		if (s->partial_len == sizeof(s->partial)) {
			if (wayland_bootstrap_event(s, s->partial, sizeof(s->partial)) != 1)
				return -1;
			s->partial_len = 0;
		}
	}
	return 0;
}

int wayland_bootstrap_complete(const struct wayland_bootstrap *s)
{
	return s && s->next_id > WAYLAND_PRIVATE_LAST && s->outstanding == 0 && !s->partial_len;
}
