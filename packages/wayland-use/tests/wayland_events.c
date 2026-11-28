#include "../wayland_events.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void feed(struct wayland_events *s, const void *in, size_t len,
		 const void *want, size_t wantlen)
{
	unsigned char *out;
	size_t outlen;
	assert(!wayland_events_feed(s, in, len, &out, &outlen));
	assert(outlen == wantlen);
	assert(!wantlen || !memcmp(out, want, wantlen));
	free(out);
}

int main(void)
{
	struct wayland_events s = {.reserve_enabled = 1};
	uint32_t deletion[] = {1, (12u << 16) | 1, 42};
	uint32_t other[] = {10, 8u << 16};
	uint32_t combined[] = {10, 8u << 16, 11, 8u << 16};
	feed(&s, deletion, 5, NULL, 0);
	feed(&s, (char *)deletion + 5, 7, NULL, 0);
	assert(s.nids == 1 && s.ids[0] == 42);
	feed(&s, other, sizeof(other), other, sizeof(other));
	feed(&s, combined, 12, combined, 8);
	feed(&s, (char *)combined + 12, 4, combined + 2, 8);
	uint32_t internal[] = {42, 8u << 16};
	feed(&s, internal, sizeof(internal), NULL, 0);
	s.registry = 42;
	uint32_t global[] = {42, (36u << 16), 25, 14,
		0, 0, 0, 0, 5};
	memcpy((char *)global + 16, "wl_compositor", 14);
	feed(&s, global, sizeof(global), NULL, 0);
	assert(s.compositor_name == 25 && s.compositor_version == 5);
	s.buffer_ids[0] = 42;
	feed(&s, internal, sizeof(internal), NULL, 0);
	assert(s.buffer_released[0]);
	feed(&s, deletion, sizeof(deletion), NULL, 0);
	for (uint32_t id = 50; s.nids < PROXY_ID_LIMIT; id++) {
		deletion[2] = id;
		feed(&s, deletion, sizeof(deletion), NULL, 0);
	}
	deletion[2] = 999;
	feed(&s, deletion, sizeof(deletion), deletion, sizeof(deletion));
	wayland_events_free(&s);
	struct wayland_events guarded = {.guarded_mode=1,.reserve_enabled=1,.nids=PROXY_ID_LIMIT};
	for (size_t i=0;i<guarded.nids;i++) guarded.ids[i]=6011+(uint32_t)i;
	uint32_t freed[] = {1,(12u<<16)|1,42};
	feed(&guarded,freed,sizeof(freed),NULL,0);
	assert(guarded.permanent_id==42);
	uint32_t private_event[] = {42,12u<<16,0};
	feed(&guarded,private_event,sizeof(private_event),NULL,0);
	guarded.guarded_mode=0; guarded.nids=0;
	feed(&guarded,private_event,sizeof(private_event),NULL,0);
	wayland_events_free(&guarded);
	puts("event framing and reserved ID filtering passed");
}
