#ifndef WAYLUSE_DUMP_H
#define WAYLUSE_DUMP_H

#include <stddef.h>
#include <stdint.h>

enum dump_dir {
	DUMP_REQ = 0, /* client -> compositor (requests) */
	DUMP_EV  = 1, /* compositor -> client (events) */
};

struct dump_state;

/* Globals already visible on the proxied client's connection. */
struct dump_globals {
	uint32_t registry, compositor, shm, shm_name, shm_version;
	uint32_t subcompositor_name, subcompositor_version;
};
int dump_globals_info(struct dump_state *ds, struct dump_globals *globals);
int dump_is_registry(struct dump_state *ds, uint32_t id);
int dump_request_fd_order_uncertain(struct dump_state *ds);

/* A live xdg_popup (context menu, dropdown, ...) with its
 * compositor-assigned geometry in parent-surface coordinates. */
struct dump_popup {
	uint32_t surface; /* wl_surface of the popup */
	uint32_t parent;  /* wl_surface of the parent */
	int32_t x, y, w, h;
};

#define DUMP_MAX_SEAT_DEVS 8

/* Objects needed for event injection, learned from the traffic. */
struct dump_target {
	uint32_t surface;  /* wl_surface of an xdg toplevel */
	uint32_t pointer;  /* latest live wl_pointer object id */
	uint32_t keyboard; /* latest live wl_keyboard object id */
	uint32_t seat_version;
	uint32_t pointers[DUMP_MAX_SEAT_DEVS];         /* all live wl_pointer ids */
	uint32_t pointer_versions[DUMP_MAX_SEAT_DEVS]; /* wl_seat version per pointer */
	int npointers;
	uint32_t keyboards[DUMP_MAX_SEAT_DEVS];        /* all live wl_keyboard ids */
	int nkeyboards;
	uint32_t real_serial; /* last compositor-issued input serial */
	char app_id[64];
	char title[160];
	struct dump_popup popups[8];
	int npopups;
	int nkeymap;       /* inverted keymap entries (0 = none seen) */
	uint32_t shotbuf;  /* shm buffer committed to the target surface */
	int has_geom;
	int32_t geom_x, geom_y, geom_w, geom_h;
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

/* Process client requests (with optional FDs): parses + logs, rewrites/drops
 * serial requests when filter_serials is non-zero, and inserts synthetic
 * xdg_surface.set_window_geometry before wl_surface.commit for surfaces whose
 * window geometry is proxy-managed. Allocates *out (caller frees; NULL when
 * *outlen == 0). Returns 0 on success or -1 on allocation failure. */
int dump_process_req(struct dump_state *ds, const uint8_t *data, size_t len,
		     const int *fds, int nfds, int filter_serials,
		     uint8_t **out, size_t *outlen);

/* Opt a surface's xdg_surface into proxy-managed window geometry when the
 * client has not called xdg_surface.set_window_geometry itself, so attaching
 * an oversized pointer overlay subsurface does not inflate the window's
 * compositor bounding box. */
void dump_surface_manage_window_geometry(struct dump_state *ds, uint32_t surface);
int dump_surface_needs_window_geometry(struct dump_state *ds, uint32_t surface);
int dump_surface_prepare_window_geometry(struct dump_state *ds, uint32_t surface,
					 uint32_t msg[6], int *w, int *h);
void dump_surface_commit_window_geometry(struct dump_state *ds, uint32_t surface,
					 int w, int h);

/* True when this surface has no known uncommitted client state and no
 * client request is partially received. Unknown requests invalidate it. */
int dump_surface_exists(struct dump_state *ds, uint32_t surface);
int dump_surface_commit_is_safe(struct dump_state *ds, uint32_t surface);

/* Non-zero creation generation when id is a live object of iface, else 0. */
uint64_t dump_object_gen(struct dump_state *ds, uint32_t id,
			 const char *iface);

/* Mark injected traffic so its fake serials don't count as real. */
void dump_set_injecting(struct dump_state *ds, int on);

/* Fill *t with the tracked injection targets (latest toplevel).
 * Returns 1 if a toplevel surface is known, 0 otherwise. */
int dump_target_info(struct dump_state *ds, struct dump_target *t);

/* Enumerate all live xdg_toplevel targets on this connection (up to max).
 * Returns the number of toplevels written to out. */
int dump_target_list(struct dump_state *ds, struct dump_target *out, int max);

/* Fill *t for a specific toplevel wl_surface id on this connection.
 * Returns 1 if found, 0 otherwise. */
int dump_target_by_surface(struct dump_state *ds, uint32_t surface,
			   struct dump_target *t);

/* Inverted lookup of the client's advertised keymap: returns 1 and
 * sets evdev/shift (level: 0 plain, 1 shift) when some key+level
 * produces cp, else 0. */
int dump_keymap_lookup(struct dump_state *ds, uint32_t cp,
		       int *evdev, int *shift);

/* Write a toplevel's committed buffer as PNG (or PPM when the path ends
 * in ".ppm"). Handles wl_shm (formats 0/1) and zwp_linux_dmabuf_v1
 * buffers (via libgbm). The image is rescaled to the surface's logical
 * size using the tracked buffer_scale / wp_viewport state, so image
 * pixels map 1:1 to the surface coordinates that click/move take. On
 * success w/h return the surface-space image size. 0 or -1 with errno. */
int dump_shot_surface(struct dump_state *ds, uint32_t surface,
		      const char *path, int *w, int *h);
int dump_shot(struct dump_state *ds, const char *path, int *w, int *h);

#endif
