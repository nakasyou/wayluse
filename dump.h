#ifndef WAYLUSE_DUMP_H
#define WAYLUSE_DUMP_H

#include <stddef.h>
#include <stdint.h>

enum dump_dir {
	DUMP_REQ = 0, /* client -> compositor (requests) */
	DUMP_EV  = 1, /* compositor -> client (events) */
};

struct dump_state;

/* Objects needed for event injection, learned from the traffic. */
struct dump_target {
	uint32_t surface;  /* wl_surface of an xdg toplevel */
	uint32_t pointer;  /* wl_pointer object id */
	uint32_t keyboard; /* wl_keyboard object id */
	uint32_t seat_version;
	char app_id[64];
	char title[160];
};

struct dump_state *dump_new(int conn_id, int quiet);
void dump_free(struct dump_state *ds);
void dump_feed(struct dump_state *ds, int dir,
	       const uint8_t *data, size_t len, const int *fds, int nfds);

/* Fill *t with the tracked injection targets. Returns 1 if a toplevel
 * surface is known, 0 otherwise. */
int dump_target_info(struct dump_state *ds, struct dump_target *t);

#endif
