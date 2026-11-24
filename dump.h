#ifndef WAYLUSE_DUMP_H
#define WAYLUSE_DUMP_H

#include <stddef.h>
#include <stdint.h>

enum dump_dir {
	DUMP_REQ = 0, /* client -> compositor (requests) */
	DUMP_EV  = 1, /* compositor -> client (events) */
};

struct dump_state;

/* A live xdg_popup (context menu, dropdown, ...) with its
 * compositor-assigned geometry in parent-surface coordinates. */
struct dump_popup {
	uint32_t surface; /* wl_surface of the popup */
	uint32_t parent;  /* wl_surface of the parent */
	int32_t x, y, w, h;
};

/* Objects needed for event injection, learned from the traffic. */
struct dump_target {
	uint32_t surface;  /* wl_surface of an xdg toplevel */
	uint32_t pointer;  /* wl_pointer object id */
	uint32_t keyboard; /* wl_keyboard object id */
	uint32_t seat_version;
	uint32_t real_serial; /* last compositor-issued input serial */
	char app_id[64];
	char title[160];
	struct dump_popup popups[8];
	int npopups;
	int nkeymap;       /* inverted keymap entries (0 = none seen) */
	uint32_t shotbuf;  /* shm buffer committed to the target surface */
};

struct dump_state *dump_new(int conn_id, int quiet);
void dump_free(struct dump_state *ds);
void dump_feed(struct dump_state *ds, int dir,
	       const uint8_t *data, size_t len, const int *fds, int nfds);

/* Request-direction filter: parses + prints like dump_feed(DUMP_REQ)
 * but also edits the stream in place - serial arguments that the
 * compositor validates (xdg_popup.grab, xdg_toplevel.move, ...)
 * are rewritten to the last real input serial, and are dropped
 * outright when no real serial has been seen (a rejected grab would
 * kill the popup; a dropped one still maps). Returns the number of
 * bytes to forward (<= len). Call only for chunks carrying no fds. */
size_t dump_splice_req(struct dump_state *ds, uint8_t *data, size_t len);
/* Emit further buffered complete messages after a splice. */
size_t dump_splice_flush(struct dump_state *ds, uint8_t *out, size_t cap);

/* Mark injected traffic so its fake serials don't count as real. */
void dump_set_injecting(struct dump_state *ds, int on);

/* Fill *t with the tracked injection targets. Returns 1 if a toplevel
 * surface is known, 0 otherwise. */
int dump_target_info(struct dump_state *ds, struct dump_target *t);

/* Inverted lookup of the client's advertised keymap: returns 1 and
 * sets evdev/shift (level: 0 plain, 1 shift) when some key+level
 * produces cp, else 0. */
int dump_keymap_lookup(struct dump_state *ds, uint32_t cp,
		       int *evdev, int *shift);

/* Write the target toplevel's committed shm buffer as binary PPM.
 * Only ARGB8888/XRGB8888 (shm formats 0/1). 0 or -1 with errno. */
int dump_shot(struct dump_state *ds, const char *path);

#endif
