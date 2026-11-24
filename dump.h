#ifndef WAYLUSE_DUMP_H
#define WAYLUSE_DUMP_H

#include <stddef.h>
#include <stdint.h>

enum dump_dir {
	DUMP_REQ = 0, /* client -> compositor (requests) */
	DUMP_EV  = 1, /* compositor -> client (events) */
};

struct dump_state;

struct dump_state *dump_new(int conn_id);
void dump_free(struct dump_state *ds);
void dump_feed(struct dump_state *ds, int dir,
	       const uint8_t *data, size_t len, const int *fds, int nfds);

#endif
