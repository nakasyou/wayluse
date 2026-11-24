#ifndef WAYLUSE_X11DUMP_H
#define WAYLUSE_X11DUMP_H

#include <stddef.h>
#include <stdint.h>

struct x11_state;

struct x11_state *x11_new(int conn_id);
void x11_free(struct x11_state *st);
void x11_feed(struct x11_state *st, int dir,
	      const uint8_t *data, size_t len, const int *fds, int nfds);

#endif
