/* wayluse - a transparent Wayland socket proxy
 *
 * Creates a new UNIX socket in $XDG_RUNTIME_DIR and relays all traffic
 * (including SCM_RIGHTS file descriptors, which Wayland uses for shm
 * pools, dma-bufs, keymaps, ...) to the real compositor socket.
 *
 *   wayluse &                         # creates $XDG_RUNTIME_DIR/wayluse
 *   WAYLAND_DISPLAY=wayluse foot      # foot connects through the proxy
 *   wayluse -- foot                   # spawn foot under the proxy directly
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "dump.h"
#include "x11dump.h"
#include "wayland_events.h"
#include "wayland_requests.h"
#include "wayland_bootstrap.h"
#include "pointer_overlay.h"
#include "pointer_registry.h"
#include "shot.h"
#include "focus.h"
#include "dbus_wire.h"
#include "dbus_proxy.h"
#include "control_rpc.h"

#define CHUNK_SIZE      (16 * 1024)
#define MAX_FDS         253 /* SCM_MAX_FD */
#define MAX_QUEUE_BYTES (4 * 1024 * 1024)

static int verbose;
static int dump_enabled = 1;
static volatile sig_atomic_t stop_flag;
static volatile sig_atomic_t stop_notify_fd = -1;
static volatile sig_atomic_t child_flag;
static struct pointer_registry pointer_registry;
static struct shot *shot_conn;
static struct conn *shot_waiter;
static char wayland_upstream[sizeof(((struct sockaddr_un *)0)->sun_path)];
static char wayland_listener[sizeof(wayland_upstream)];
static const char *wayland_runtime;
static struct focus *focus_conn;
static struct dbus_proxy *dbus_conn;
static char wayland_name_str[108];
static int xws_display = -1;
static char xws_sock_path[108];
static int xws_listen_fds[2] = { -1, -1 }; /* [0] abstract, [1] filesystem */
static pid_t xws_pid = -1;
static bool xws_running = false;

struct chunk {
	struct chunk *next;
	size_t off, len;
	int nfds;
	int fds[MAX_FDS];
	unsigned char data[CHUNK_SIZE];
};

struct queue {
	struct chunk *head, *tail;
	size_t bytes; /* unsent */
};

#define INJ_MAX_REFS 16

struct inj_ref {
	uint32_t id;
	uint64_t gen;
	const char *iface;
};

struct inj_step {
	struct inj_step *next;
	uint64_t due_ms;
	uint64_t seq;
	uint32_t gate_surf;
	uint64_t gate_surf_gen;
	size_t len;
	unsigned char data[CHUNK_SIZE];
	struct inj_ref refs[INJ_MAX_REFS];
	int nrefs;
	struct conn *reply_ctl;
	char reply[256];
};

struct conn {
	int cfd, ufd;        /* client socket / upstream socket */
	bool c_eof, u_eof;   /* that side's read reached EOF */
	bool up_shut, cl_shut; /* shutdown(SHUT_WR) already sent */
	bool dead;
	bool is_ctl;
	bool rpc_dispatched, rpc_replied;
	unsigned char rpc_header[4];
	unsigned char *rpc_body;
	size_t rpc_header_read, rpc_len, rpc_body_read;
	bool is_xwayland;
	int id;
	pid_t peer_pid;
	struct dump_state *ds;
	struct x11_state *xs;
	struct wayland_events events;
	struct pointer_overlay overlays[POINTER_LIMIT];
	int guard_teardown;
	int guard_rebind; /* replacement subcompositor ID slot plus one */
	int guard_move, guard_move_slot, guard_move_donor;
	uint32_t guard_move_parent;
	int guard_surface, guard_surface_slot, guard_surface_donor;
	uint32_t guard_surface_parent;
	int bootstrap_active, guard_prepared, guard_shm_bound, early_fds, early_barrier;
	struct wayland_bootstrap bootstrap;
	struct wayland_requests guarded_requests;
	int request_fds[MAX_FDS], nrequest_fds;
	int plain_req_fds[MAX_FDS], nplain_req_fds;
	int pending_fds[MAX_FDS], npending_fds;
	uint64_t bytes_up, bytes_down;
	struct queue to_up;  /* client -> upstream */
	struct queue to_cl;  /* upstream -> client */
	struct inj_step *inj_head, *inj_tail;
	uint64_t inj_seq;
	uint32_t ptr_surf;       /* entered wl_surface while a button is held */
	uint64_t ptr_surf_gen;   /* generation of ptr_surf */
	uint32_t ptr_root_surf;  /* toplevel wl_surface owning ptr_surf */
	int32_t ptr_surf_ox, ptr_surf_oy; /* ptr_surf origin in toplevel coords */
	int ptr_x, ptr_y;        /* last toplevel-space coordinates */
	int ptr_has_pos;
	int ptr_pointer_id;      /* virtual pointer ID used by down */
	uint32_t ptr_btns[8];    /* currently held evdev button codes */
	int ptr_nbtns;
	uint32_t ptr_last_btn;   /* most recently used button (0 = default left) */
	struct conn *next;
};

static void on_signal(int sig)
{
	stop_flag = sig;
	int fd = stop_notify_fd;
	if (fd >= 0) {
		unsigned char byte = (unsigned char)sig;
		(void)write(fd, &byte, 1);
	}
}
static void on_sigchld(int sig) { (void)sig; child_flag = 1; }

static void die(const char *msg)
{
	fprintf(stderr, "wayluse: %s: %s\n", msg, strerror(errno));
	exit(1);
}

static void queue_push(struct queue *q, struct chunk *c)
{
	c->next = NULL;
	if (q->tail)
		q->tail->next = c;
	else
		q->head = c;
	q->tail = c;
	q->bytes += c->len;
}

static void queue_free(struct queue *q)
{
	struct chunk *c = q->head;
	while (c) {
		struct chunk *next = c->next;
		for (int i = 0; i < c->nfds; i++)
			close(c->fds[i]);
		free(c);
		c = next;
	}
	q->head = q->tail = NULL;
	q->bytes = 0;
}

/* Wait for genuinely released client IDs before using the same connection.
 * Withholding delete_id keeps them out of the client allocator. */
static void overlay_request_registry(struct conn *c)
{
	if (c->events.guarded_mode || c->events.registry || c->events.nids < 10)
		return;
	struct chunk *ck = calloc(1, sizeof(*ck));
	if (!ck)
		die("malloc");
	uint32_t request[] = {1, (12u << 16) | 1, c->events.ids[0]};
	memcpy(ck->data, request, sizeof(request));
	ck->len = sizeof(request);
	c->events.registry = c->events.ids[0];
	if (verbose) fprintf(stderr, "wayluse: pointer registry reserved for client %d\n", c->id);
	queue_push(&c->to_up, ck);
}

static int overlay_enqueue(void *context, const void *data, size_t len, int fd)
{
	struct conn *c = context;
	if (len > CHUNK_SIZE || c->to_up.bytes + len > MAX_QUEUE_BYTES)
		return -1;
	struct chunk *ck = calloc(1, sizeof(*ck));
	if (!ck) return -1;
	memcpy(ck->data, data, len);
	ck->len = len;
	if (fd >= 0) {
		ck->fds[0] = fcntl(fd, F_DUPFD_CLOEXEC, 0);
		if (ck->fds[0] < 0) { free(ck); return -1; }
		ck->nfds = 1;
	}
	queue_push(&c->to_up, ck);
	return 0;
}

struct overlay_transaction {
	struct conn *conn;
	struct queue pending;
	int full;
};

static int overlay_stage(void *context, const void *data, size_t len, int fd)
{
	struct overlay_transaction *tx = context;
	if (len > CHUNK_SIZE) return -1;
	if (tx->conn->to_up.bytes > MAX_QUEUE_BYTES ||
	    tx->pending.bytes > MAX_QUEUE_BYTES - tx->conn->to_up.bytes ||
	    len > MAX_QUEUE_BYTES - tx->conn->to_up.bytes - tx->pending.bytes) {
		tx->full = 1;
		return -1;
	}
	struct chunk *ck = calloc(1, sizeof(*ck));
	if (!ck) return -1;
	memcpy(ck->data, data, len);
	ck->len = len;
	if (fd >= 0) {
		ck->fds[0] = fcntl(fd, F_DUPFD_CLOEXEC, 0);
		if (ck->fds[0] < 0) { free(ck); return -1; }
		ck->nfds = 1;
	}
	queue_push(&tx->pending, ck);
	return 0;
}

static void overlay_commit(struct overlay_transaction *tx)
{
	if (!tx->pending.head) return;
	struct queue *q = &tx->conn->to_up;
	if (q->tail) q->tail->next = tx->pending.head;
	else q->head = tx->pending.head;
	q->tail = tx->pending.tail;
	q->bytes += tx->pending.bytes;
}

static int overlay_init_transactional(struct conn *c, struct pointer_overlay *o,
				      uint32_t parent)
{
	struct overlay_transaction tx = {.conn = c};
	struct wayland_events saved = c->events;
	int result = pointer_overlay_init(o, &c->events, parent, overlay_stage, &tx);
	if (result <= 0) {
		c->events = saved;
		queue_free(&tx.pending);
		return tx.full ? 0 : result;
	}
	overlay_commit(&tx);
	dump_surface_manage_window_geometry(c->ds, parent);
	return result;
}

static int overlay_reparent_transactional(struct conn *c, struct pointer_overlay *o,
					  uint32_t parent)
{
	struct overlay_transaction tx = {.conn = c};
	struct wayland_events saved_events = c->events;
	struct pointer_overlay saved_overlay = *o;
	int result = pointer_overlay_reparent(o, &c->events, parent, overlay_stage, &tx);
	if (result < 0) {
		c->events = saved_events;
		*o = saved_overlay;
		queue_free(&tx.pending);
		return tx.full ? 0 : result;
	}
	overlay_commit(&tx);
	if (result > 0)
		dump_surface_manage_window_geometry(c->ds, parent);
	return result;
}

static int overlay_draw_transactional(struct conn *c, struct pointer_overlay *o,
				      int x, int y, double heading, double stretch)
{
	struct overlay_transaction tx = {.conn = c};
	struct wayland_events saved_events = c->events;
	struct pointer_overlay saved_overlay = *o;
	int buffer = o->next_buffer;
	if (!c->events.buffer_released[o->slot * 2 + buffer]) buffer ^= 1;
	int result = pointer_overlay_draw(o, &c->events, x, y, heading, stretch, overlay_stage, &tx);
	if (result < 0) {
		c->events = saved_events;
		*o = saved_overlay;
		/* The buffer selected for drawing is not in use by the compositor.
		 * Discard any partially drawn sprite before it is reused. */
		if (o->ready && o->pixels[buffer] &&
		    c->events.buffer_released[o->slot * 2 + buffer]) {
			memset(o->pixels[buffer], 0, o->size);
			o->had_old[buffer] = 0;
		}
		queue_free(&tx.pending);
		return tx.full ? 0 : result;
	}
	overlay_commit(&tx);
	return result;
}

static int overlay_hide_transactional(struct conn *c, struct pointer_overlay *o)
{
	struct overlay_transaction tx = {.conn = c};
	struct pointer_overlay saved = *o;
	int result = pointer_overlay_hide(o, overlay_stage, &tx);
	if (result < 0) {
		*o = saved;
		queue_free(&tx.pending);
		return -1;
	}
	overlay_commit(&tx);
	return 0;
}

/* Stop using speculative IDs before forwarding a colliding client request.
 * A sync flushes delete_id events for all private objects. */
static int overlay_guard_teardown(struct conn *c)
{
	struct wayland_events *e = &c->events;
	if (!c->guard_teardown) return 1;
	if (c->guard_teardown == 1) {
		/* A startup sync may still own this callback ID. */
		if (e->guarded_live[0]) return 0;
		for (int i = 0; i < POINTER_LIMIT; i++)
			if (pointer_overlay_release(&c->overlays[i], e, overlay_enqueue, c) < 0)
				return 0;
		uint32_t batch[7];
		size_t n = 0;
		if (c->guard_shm_bound) {
			batch[n++] = e->ids[2]; batch[n++] = (8u << 16) | 1;
		}
		if (e->globals_bound) {
			batch[n++] = e->ids[3]; batch[n++] = 8u << 16;
		}
		batch[n++] = 1; batch[n++] = 12u << 16; batch[n++] = e->ids[0];
		if (overlay_enqueue(c, batch, n * sizeof(*batch), -1) < 0) return 0;
		c->guard_shm_bound = 0;
		e->globals_bound = 0;
		e->guarded_live[0] = 1;
		e->id_released[0] = 0;
		c->guard_teardown = 2;
	}
	for (size_t i = 0; i < e->nids; i++)
		if (e->guarded_live[i]) return 0;
	memset(e->ids, 0, sizeof(e->ids));
	memset(e->id_released, 0, sizeof(e->id_released));
	memset(e->buffer_ids, 0, sizeof(e->buffer_ids));
	memset(e->buffer_released, 0, sizeof(e->buffer_released));
	e->nids = 0;
	e->registry = e->borrowed_compositor = e->borrowed_shm = 0;
	e->guarded_mode = 0;
	e->reserve_enabled = 1;
	c->guard_teardown = 0;
	c->guard_move = c->guard_surface = 0;
	c->early_barrier = 0;
	return 1;
}

static int guarded_request_feed(struct conn *c, const void *data, size_t len,
				int *fds, int nfds)
{
	if (nfds > MAX_FDS - c->nrequest_fds) {
		for (int i = 0; i < nfds; i++) close(fds[i]);
		errno = EPROTO;
		return -1;
	}
	if (nfds) memcpy(c->request_fds + c->nrequest_fds, fds, nfds * sizeof(int));
	c->nrequest_fds += nfds;
	unsigned char *out;
	size_t outlen;
	const uint32_t *ids = c->events.guarded_mode ? c->events.ids : NULL;
	size_t nids = c->events.guarded_mode ? c->events.nids : 0;
	if (wayland_requests_feed(&c->guarded_requests, data, len, ids, nids, &out, &outlen) < 0)
		return -1;
	if (outlen) {
		uint8_t *processed = NULL;
		size_t plen = 0;
		if (dump_process_req(c->ds, out, outlen,
				     c->nrequest_fds ? c->request_fds : NULL,
				     c->nrequest_fds,
				     c->nrequest_fds == 0,
				     &processed, &plen) < 0) {
			free(out);
			return -1;
		}
		free(out);
		out = processed;
		outlen = plen;
	}
	for (size_t off = 0; off < outlen;) {
		struct chunk *part = calloc(1, sizeof(*part));
		if (!part) { free(out); return -1; }
		part->len = outlen - off < CHUNK_SIZE ? outlen - off : CHUNK_SIZE;
		memcpy(part->data, out + off, part->len);
		if (!off) {
			part->nfds = c->nrequest_fds;
			memcpy(part->fds, c->request_fds, part->nfds * sizeof(int));
			c->nrequest_fds = 0;
		}
		queue_push(&c->to_up, part);
		off += part->len;
	}
	free(out);
	if (c->events.guarded_mode && c->guarded_requests.collision) {
		struct wayland_events *e = &c->events;
		if (c->guard_prepared && e->borrowed_compositor) {
			size_t target = e->nids;
			for (size_t i = 0; i < e->nids; i++)
				if (e->ids[i] == c->guarded_requests.collision_id) {
					target = i;
					break;
				}
			/* Prepared buffers keep their storage after the pool's
			 * destructor, so its released ID needs no replacement. */
			if (target >= 4 && target < e->nids && (target - 4) % 6 == 2 &&
			    c->overlays[(target - 4) / 6].pool_destroyed && !e->guarded_live[target]) {
				e->ids[target] = 0;
				return guarded_request_feed(c, NULL, 0, NULL, 0);
			}
			/* Released pool IDs can also replace another idle private ID. */
			for (size_t i = 1; i < e->nids; i++) {
				int pool = i >= 4 && (i - 4) % 6 == 2;
				if (i > 2 && !pool) continue;
				if (!e->ids[i] || e->guarded_live[i] ||
				    (pool && (!c->overlays[(i - 4) / 6].pool_destroyed || !e->id_released[i])) ||
				    (i == 2 && (c->guard_shm_bound || e->borrowed_shm == e->ids[i])))
					continue;
				if (c->guarded_requests.collision_id == e->ids[i]) {
					e->ids[i] = 0;
					return guarded_request_feed(c, NULL, 0, NULL, 0);
				}
				if (target == 3 && e->guarded_live[3] && !e->guarded_live[0] && e->globals_bound &&
				    e->registry && e->subcompositor_name) {
					struct dump_globals g;
					dump_globals_info(c->ds, &g);
					if (!g.registry || !g.subcompositor_name) break;
					uint32_t batch[16] = {g.registry, 44u << 16,
						g.subcompositor_name, 17};
					memcpy(batch + 4, "wl_subcompositor", 17);
					batch[9] = 1; batch[10] = e->ids[i];
					batch[11] = e->ids[3]; batch[12] = 8u << 16;
					batch[13] = 1; batch[14] = 12u << 16; batch[15] = e->ids[0];
					if (overlay_enqueue(c, batch, sizeof(batch), -1) < 0) break;
					e->guarded_live[0] = 1; e->id_released[0] = 0;
					e->guarded_live[i] = 1; e->id_released[i] = 0;
					c->guard_rebind = (int)i + 1;
					return 0;
				}
				if (target >= 4 && target < e->nids && (target - 4) % 6 == 0 &&
				    e->guarded_live[target]) {
					int slot = (int)((target - 4) / 6);
					struct pointer_overlay *o = &c->overlays[slot];
					uint32_t parent = o->reparenting ? o->target_parent : o->parent;
					if (!o->ready || !e->guarded_live[3] ||
					    !dump_surface_exists(c->ds, parent)) break;
					if ((c->guard_move && c->guard_move_slot == slot) ||
					    e->guarded_live[0]) break;
					uint32_t batch[10];
					size_t n = 0;
					if (!o->reparenting && e->guarded_live[target + 1]) {
						batch[n++] = e->ids[target + 1];
						batch[n++] = 8u << 16;
					}
					batch[n++] = e->ids[target]; batch[n++] = 8u << 16;
					batch[n++] = 1; batch[n++] = 12u << 16; batch[n++] = e->ids[0];
					if (overlay_enqueue(c, batch, n * sizeof(*batch), -1) < 0) break;
					e->guarded_live[0] = 1; e->id_released[0] = 0;
					/* Reserve the donor until the move completes so no other
					 * collision can claim it. */
					e->guarded_live[i] = 1;
					o->surface_dead = 1;
					c->guard_surface = 1; c->guard_surface_slot = slot;
					c->guard_surface_donor = (int)i;
					c->guard_surface_parent = parent;
					return 0;
				}
				if (target >= 4 && target < e->nids && (target - 4) % 6 == 1 &&
				    e->guarded_live[target]) {
					int slot = (int)((target - 4) / 6);
					struct pointer_overlay *o = &c->overlays[slot];
					uint32_t parent = o->reparenting ? o->target_parent : o->parent;
					if (!o->ready || !dump_surface_exists(c->ds, parent)) break;
					if (!o->reparenting) {
						if (e->guarded_live[0]) break;
						uint32_t destroy[] = {e->ids[target], 8u << 16,
							1, 12u << 16, e->ids[0]};
						if (overlay_enqueue(c, destroy, sizeof(destroy), -1) < 0) break;
						e->guarded_live[0] = 1; e->id_released[0] = 0;
						o->reparenting = 1;
					}
					c->guard_move = 1; c->guard_move_slot = slot;
					c->guard_move_donor = (int)i;
					c->guard_move_parent = parent;
					return 0;
				}
				if (target < e->nids && (target == 0 || target >= 4) &&
				    !e->guarded_live[target]) {
					e->ids[target] = e->ids[i];
					e->id_released[target] = 1;
					e->ids[i] = 0;
					return guarded_request_feed(c, NULL, 0, NULL, 0);
				}
			}
		}
		c->guard_teardown = 1;
	}
	return 0;
}

/* Finish a collision-driven subsurface move once the old ID is released. */
static int guard_move_progress(struct conn *c)
{
	struct wayland_events *e = &c->events;
	struct pointer_overlay *o = &c->overlays[c->guard_move_slot];
	size_t sub = 5 + (size_t)c->guard_move_slot * 6;
	if (c->guard_move == 1) {
		if (e->guarded_live[sub] || e->guarded_live[0]) return 0;
		size_t donor = (size_t)c->guard_move_donor;
		e->ids[sub] = e->ids[donor]; e->ids[donor] = 0;
		e->id_released[sub] = 1;
		c->guard_move = 2;
	}
	int moved = overlay_reparent_transactional(c, o, c->guard_move_parent);
	if (!moved) return 0;
	c->guard_move = 0;
	if (moved < 0) c->guard_teardown = 1;
	else if (guarded_request_feed(c, NULL, 0, NULL, 0) < 0) return -1;
	return 1;
}

static int overlay_resurface_transactional(struct conn *c, struct pointer_overlay *o,
					   uint32_t parent)
{
	struct overlay_transaction tx = {.conn = c};
	struct wayland_events saved_events = c->events;
	struct pointer_overlay saved_overlay = *o;
	int result = pointer_overlay_resurface(o, &c->events, parent, overlay_stage, &tx);
	if (result < 0) {
		c->events = saved_events;
		*o = saved_overlay;
		queue_free(&tx.pending);
		return tx.full ? 0 : result;
	}
	overlay_commit(&tx);
	if (result > 0)
		dump_surface_manage_window_geometry(c->ds, parent);
	return result;
}

/* Finish a collision-driven surface rebuild once the old IDs are released.
 * The buffers keep their contents; only the surface/subsurface/region IDs
 * were surrendered or recreated. */
static int guard_surface_progress(struct conn *c)
{
	struct wayland_events *e = &c->events;
	struct pointer_overlay *o = &c->overlays[c->guard_surface_slot];
	size_t base = 4 + (size_t)c->guard_surface_slot * 6;
	if (c->guard_surface == 1) {
		/* The surrendered ID's delete_id must be consumed before the
		 * donor replaces it, or it would reach the client. */
		if (e->guarded_live[0] || e->guarded_live[base] ||
		    e->guarded_live[base + 1] || e->guarded_live[base + 3]) return 0;
		size_t donor = (size_t)c->guard_surface_donor;
		e->ids[base] = e->ids[donor]; e->ids[donor] = 0;
		e->guarded_live[donor] = 0;
		e->id_released[base] = 1;
		c->guard_surface = 2;
	}
	int moved = overlay_resurface_transactional(c, o, c->guard_surface_parent);
	if (!moved) return 0;
	c->guard_surface = 0;
	if (moved < 0) c->guard_teardown = 1;
	else if (guarded_request_feed(c, NULL, 0, NULL, 0) < 0) return -1;
	return 1;
}

/* Display requests and wl_registry.bind carry no file descriptors. */
static int early_request_feed(struct conn *c, const void *data, size_t len,
			      int *fds, int nfds)
{
	if (nfds > MAX_FDS - c->nrequest_fds ||
	    wayland_requests_hold(&c->guarded_requests, data, len) < 0) {
		for (int i = 0; i < nfds; i++) close(fds[i]);
		return -1;
	}
	if (nfds) memcpy(c->request_fds + c->nrequest_fds, fds, nfds * sizeof(int));
	c->nrequest_fds += nfds;
	c->early_fds = 1;
	struct wayland_requests *r = &c->guarded_requests;
	int stop = 0;
	while (r->len >= 8) {
		uint32_t object, header;
		memcpy(&object, r->bytes, 4);
		memcpy(&header, r->bytes + 4, 4);
		size_t size = header >> 16;
		if (size < 8 || size % 4) { errno = EPROTO; return -1; }
		if (r->len < size) break;
		uint32_t op = header & 0xffff;
		int display = object == 1 && size == 12 && op <= 1;
		int registry = dump_is_registry(c->ds, object) && op == 0 && size >= 28;
		if (!display && !registry) { stop = 1; break; }
		for (size_t off = 0; off < size && !stop; off += 4) {
			uint32_t word;
			memcpy(&word, r->bytes + off, 4);
			for (size_t i = 0; i < c->events.nids; i++)
				if (word == c->events.ids[i]) { stop = 1; break; }
		}
		if (stop) break;
		struct wayland_requests saved = *r;
		memset(r, 0, sizeof(*r));
		int pending = c->nrequest_fds;
		c->nrequest_fds = 0;
		int result = guarded_request_feed(c, saved.bytes, size, NULL, 0);
		c->nrequest_fds = pending;
		wayland_requests_free(r);
		*r = saved;
		if (result < 0) return -1;
		memmove(r->bytes, r->bytes + size, r->len - size);
		r->len -= size;
	}
	if (stop) {
		uint32_t sync[] = {1, 12u << 16, c->events.ids[0]};
		if (overlay_enqueue(c, sync, sizeof(sync), -1)) return -1;
		c->events.guarded_live[0] = 1;
		c->events.id_released[0] = 0;
		c->early_barrier = 1;
	}
	return 0;
}

static int guard_prepare(struct conn *c)
{
	if (!c->events.guarded_mode || c->guard_teardown) return 0;
	struct dump_globals g;
	dump_globals_info(c->ds, &g);
	c->events.borrowed_compositor = g.compositor;
	if (c->guard_prepared) {
		c->events.registry = g.registry;
		c->events.subcompositor_name = g.subcompositor_name;
	}
	if (c->guard_prepared) return 0;
	if (!g.registry || !g.subcompositor_name ||
	    (!g.shm && (!g.shm_name || !g.shm_version ||
	     (g.shm_version < 2 && !c->events.permanent_id)))) return 0;
	c->events.registry = g.registry;
	c->events.subcompositor_name = g.subcompositor_name;
	uint32_t sub_bind[11] = {g.registry, 44u << 16, g.subcompositor_name, 17};
	memcpy(sub_bind + 4, "wl_subcompositor", 17);
	sub_bind[9] = 1;
	sub_bind[10] = c->events.ids[3];
	if (overlay_enqueue(c, sub_bind, sizeof(sub_bind), -1)) return -1;
	c->events.globals_bound = 1;
	c->events.guarded_live[3] = 1;
	c->events.id_released[3] = 0;
	if (g.shm) c->events.borrowed_shm = g.shm;
	else {
		/* Version 1 has no destructor, so it needs an ID withheld from
		 * the client for the lifetime of this connection. */
		int permanent = g.shm_version < 2;
		uint32_t shm_id = permanent ? c->events.permanent_id : c->events.ids[2];
		uint32_t bind[] = {g.registry, 36u << 16, g.shm_name, 7,
			0x735f6c77, 0x00006d68, permanent ? 1u : 2u, shm_id};
		/* wl_registry.bind has an 8-byte padded interface name. */
		bind[1] = sizeof(bind) << 16;
		if (overlay_enqueue(c, bind, sizeof(bind), -1)) return -1;
		c->guard_shm_bound = !permanent;
		if (!permanent) c->events.guarded_live[2] = 1;
		c->events.borrowed_shm = shm_id;
	}
	for (int i = 0; i < POINTER_LIMIT; i++) {
		c->overlays[i].slot = i;
		c->overlays[i].slot_assigned = 1;
		if (pointer_overlay_prepare(&c->overlays[i], &c->events, overlay_enqueue, c) != 1)
			return -1;
	}
	if (c->guard_shm_bound) {
		uint32_t release[] = {c->events.ids[2], (8u << 16) | 1};
		if (overlay_enqueue(c, release, sizeof(release), -1)) return -1;
		c->guard_shm_bound = 0;
		c->events.borrowed_shm = 0;
	}
	c->guard_prepared = 1;
	return 0;
}

static void early_barrier_finish(struct conn *c)
{
	if (!c->early_barrier || c->events.guarded_live[0]) return;
	c->early_barrier = 0;
	if (!c->guard_prepared) c->guard_teardown = 1;
}

static void overlay_spring(double *position, double *velocity, double target,
			   double dt)
{
	const double omega = 28.2842712474619, damping = 0.6;
	double wd = omega * 0.8, decay = exp(-damping * omega * dt);
	double co = cos(wd * dt), si = sin(wd * dt);
	double x = *position - target, v = *velocity;
	double k = (v + damping * omega * x) / wd;
	*position = target + decay * (x * co + k * si);
	*velocity = decay * (v * co - (damping * omega * k + wd * x) * si);
}

static void overlay_update(struct conn *c, struct pointer_overlay *o)
{
	if (!o->target_set) return;
	if (!dump_surface_exists(c->ds, o->target_parent)) {
		if (verbose) fprintf(stderr, "wayluse: pointer target surface %u disappeared\n", o->target_parent);
		if (!dump_surface_exists(c->ds, o->root_parent)) {
			o->target_set = o->moving = 0;
			return;
		}
		o->target_parent = o->root_parent;
		o->x = o->tx = o->root_x;
		o->y = o->ty = o->root_y;
		o->vx = o->vy = 0;
		o->dirty = 1;
	}
	if (!o->ready) {
		/* Unknown request signatures make the compositor's pending FD
		 * queue unknowable. Do not insert a new pool FD into that queue. */
		if (!c->events.guarded_mode && (c->guarded_requests.len || c->nrequest_fds ||
		    dump_request_fd_order_uncertain(c->ds))) return;
		int result = overlay_init_transactional(c, o, o->target_parent);
		if (result < 0) {
			fprintf(stderr, "wayluse: pointer overlay setup failed: %s\n", strerror(errno));
			o->target_set = o->moving = 0;
		}
		if (result <= 0) return;
		if (verbose) fprintf(stderr, "wayluse: pointer surface attached to %u for client %d\n", o->target_parent, c->id);
	}
	if (o->parent != o->target_parent || o->reparenting) {
		int was_reparenting = o->reparenting;
		int result = overlay_reparent_transactional(c, o, o->target_parent);
		if (verbose && (!was_reparenting || result))
			fprintf(stderr, "wayluse: pointer reparent to %u status %d\n", o->target_parent, result);
		if (result < 0) {
			fprintf(stderr, "wayluse: pointer reparent failed\n");
			o->target_set = o->moving = 0;
		}
		if (result <= 0) return;
	}
	if (o->moving) {
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		double dt = (now.tv_sec - o->last_tick.tv_sec) +
			(now.tv_nsec - o->last_tick.tv_nsec) / 1e9;
		o->last_tick = now;
		overlay_spring(&o->x, &o->vx, o->tx, dt);
		overlay_spring(&o->y, &o->vy, o->ty, dt);
		overlay_spring(&o->angle, &o->angle_velocity, o->target_angle, dt);
		o->dirty = 1;
		if (fabs(o->x - o->tx) < 0.05 && fabs(o->y - o->ty) < 0.05 &&
		    fabs(o->vx) < 1 && fabs(o->vy) < 1 &&
		    fabs(o->angle - o->target_angle) < 0.001 && fabs(o->angle_velocity) < 0.01) {
			o->x = o->tx; o->y = o->ty; o->angle = o->target_angle;
			o->vx = o->vy = o->angle_velocity = 0;
			o->moving = 0;
		}
	}
	if (o->dirty) {
		/* Before committing our 4096x4096 desync overlay buffer onto an
		 * xdg_surface that has never set window geometry, commit its
		 * real logical geometry first so the compositor never expands
		 * the window to 4096x4096 even briefly. */
		if (dump_surface_needs_window_geometry(c->ds, o->parent)) {
			if (!dump_surface_commit_is_safe(c->ds, o->parent))
				return;
			uint32_t batch[8];
			int gw = 0, gh = 0;
			if (dump_surface_prepare_window_geometry(
				    c->ds, o->parent, batch, &gw, &gh)) {
				batch[6] = o->parent;
				batch[7] = 8u << 16 | 6;
				if (overlay_enqueue(c, batch, sizeof(batch), -1))
					return;
				dump_surface_commit_window_geometry(
					c->ds, o->parent, gw, gh);
				o->needs_parent_commit = 0;
			}
		}
		/* A spring can briefly overshoot past the surface origin. Keep
		 * integrating its real position while clipping the drawn point. */
		int draw_x = o->x < 0 ? 0 : (int)o->x;
		int draw_y = o->y < 0 ? 0 : (int)o->y;
		/* Changing subsurface position needs a parent commit. Wait until it
		 * cannot flush unrelated pending state from the application. */
		if (pointer_overlay_needs_rebase(o, draw_x, draw_y) &&
		    !dump_surface_commit_is_safe(c->ds, o->parent)) return;
		double speed = hypot(o->vx, o->vy);
		double stretch = speed / 30000.0;
		if (stretch > 0.2) stretch = 0.2;
		int result = overlay_draw_transactional(c, o, draw_x, draw_y, o->angle, stretch);
		if (result > 0) o->dirty = 0;
		if (result < 0) {
			fprintf(stderr, "wayluse: cannot draw pointer at %.0f,%.0f\n", o->x, o->y);
			o->moving = o->dirty = 0;
		}
	}
	/* A subsurface's initial stacking takes effect on the parent commit.
	 * Do not commit while client requests may have staged unrelated state. */
	if (o->needs_parent_commit && !o->dirty &&
	    dump_surface_commit_is_safe(c->ds, o->parent)) {
		uint32_t batch[8];
		size_t n = 0;
		int gw = 0, gh = 0;
		int has_geom = dump_surface_prepare_window_geometry(
			c->ds, o->parent, batch, &gw, &gh);
		if (has_geom) n = 6;
		batch[n++] = o->parent;
		batch[n++] = 8u << 16 | 6;
		if (!overlay_enqueue(c, batch, n * sizeof(*batch), -1)) {
			if (has_geom)
				dump_surface_commit_window_geometry(
					c->ds, o->parent, gw, gh);
			o->needs_parent_commit = 0;
		}
	}
}

/* Read one batch into a new chunk appended to q.
 * Returns 1 if more data may follow, 0 on orderly EOF, -1 on fatal error. */
static int pump_read(int fd, struct queue *q, struct conn *cn, int dir)
{
	struct chunk *c = calloc(1, sizeof(*c));
	if (!c)
		return -1;

	char control[CMSG_SPACE(MAX_FDS * sizeof(int))];
	struct iovec iov = { c->data, CHUNK_SIZE };
	struct msghdr msg = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = control,
		.msg_controllen = sizeof(control),
	};

	ssize_t n;
	do {
		n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
	} while (n < 0 && errno == EINTR);

	if (n > 0) {
		if (msg.msg_flags & MSG_CTRUNC) {
			/* dropped fds would desynchronise the fd queue */
			free(c);
			errno = EPROTO;
			return -1;
		}
		c->len = (size_t)n;
		for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm;
		     cm = CMSG_NXTHDR(&msg, cm)) {
			if (cm->cmsg_level != SOL_SOCKET ||
			    cm->cmsg_type != SCM_RIGHTS)
				continue;
			int cnt = (int)((cm->cmsg_len - CMSG_LEN(0)) /
					sizeof(int));
			int *fds = (int *)CMSG_DATA(cm);
			for (int i = 0; i < cnt && c->nfds < MAX_FDS; i++)
				c->fds[c->nfds++] = fds[i];
		}
		if (dir == DUMP_EV && cn->bootstrap_active) {
			if (c->nfds || wayland_bootstrap_feed(&cn->bootstrap, c->data, c->len) < 0) {
				for (int i = 0; i < c->nfds; i++) close(c->fds[i]);
				free(c); errno = EPROTO; return -1;
			}
			free(c);
			if (wayland_bootstrap_complete(&cn->bootstrap)) {
				cn->bootstrap_active = 0;
				cn->events.nids = PROXY_ID_LIMIT;
				for (size_t i = 0; i < cn->events.nids; i++)
					cn->events.ids[i] = WAYLAND_PRIVATE_FIRST + (uint32_t)i;
				cn->events.guarded_mode = cn->events.reserve_enabled = 1;
			}
			return 1;
		}
		if (dir == DUMP_REQ && cn->events.guarded_mode && !cn->guard_prepared &&
		    (c->nfds || cn->early_fds)) {
			int result = early_request_feed(cn, c->data, c->len, c->fds, c->nfds);
			free(c);
			return result < 0 ? -1 : 1;
		}
		if (cn->ds && dir == DUMP_REQ &&
		    (cn->events.guarded_mode || cn->guarded_requests.len || cn->nrequest_fds)) {
			int result = guarded_request_feed(cn, c->data, c->len, c->fds, c->nfds);
			free(c);
			return result < 0 ? -1 : 1;
		}
		if (cn->ds && dir == DUMP_REQ) {
			/* request-direction filter: serial args on grabs/moves
			 * get rewritten to the last real input serial (when no
			 * fds are pending), and proxy-managed surfaces receive
			 * synthetic xdg_surface.set_window_geometry ahead of
			 * wl_surface.commit. */
			if (c->nfds > MAX_FDS - cn->nplain_req_fds) {
				for (int i = 0; i < c->nfds; i++) close(c->fds[i]);
				free(c);
				errno = EPROTO;
				return -1;
			}
			if (c->nfds) {
				memcpy(cn->plain_req_fds + cn->nplain_req_fds,
				       c->fds, c->nfds * sizeof(int));
				cn->nplain_req_fds += c->nfds;
			}
			uint8_t *out = NULL;
			size_t outlen = 0;
			int filter = cn->nplain_req_fds == 0;
			int rc = dump_process_req(cn->ds, c->data, c->len,
						  c->nfds ? c->fds : NULL,
						  c->nfds, filter, &out, &outlen);
			free(c);
			if (rc < 0)
				return -1;
			for (size_t off = 0; off < outlen;) {
				struct chunk *part = calloc(1, sizeof(*part));
				if (!part) { free(out); die("malloc"); }
				part->len = outlen - off < CHUNK_SIZE
					? outlen - off : CHUNK_SIZE;
				memcpy(part->data, out + off, part->len);
				if (!off && cn->nplain_req_fds) {
					part->nfds = cn->nplain_req_fds;
					memcpy(part->fds, cn->plain_req_fds,
					       part->nfds * sizeof(int));
					cn->nplain_req_fds = 0;
				}
				queue_push(q, part);
				off += part->len;
			}
			free(out);
			return 1;
		}
		if (cn->ds && dir == DUMP_EV && cn->events.reserve_enabled) {
			dump_feed(cn->ds, dir, c->data, c->len, c->fds, c->nfds);
			if (cn->npending_fds + c->nfds > MAX_FDS) {
				for (int i = 0; i < c->nfds; i++) close(c->fds[i]);
				free(c);
				errno = EPROTO;
				return -1;
			}
			memcpy(cn->pending_fds + cn->npending_fds, c->fds,
			       c->nfds * sizeof(int));
			cn->npending_fds += c->nfds;
			unsigned char *out;
			size_t outlen;
			if (wayland_events_feed(&cn->events, c->data, c->len,
						&out, &outlen) < 0) {
				free(c);
				errno = EPROTO;
				return -1;
			}
			free(c);
			for (size_t off = 0; off < outlen;) {
				struct chunk *part = calloc(1, sizeof(*part));
				if (!part) die("malloc");
				part->len = outlen - off < CHUNK_SIZE ? outlen - off : CHUNK_SIZE;
				memcpy(part->data, out + off, part->len);
				if (!off) {
					part->nfds = cn->npending_fds;
					memcpy(part->fds, cn->pending_fds, part->nfds * sizeof(int));
					cn->npending_fds = 0;
				}
				queue_push(q, part);
				off += part->len;
			}
			free(out);
			overlay_request_registry(cn);
			return 1;
		}
		queue_push(q, c);
		if (cn->ds)
			dump_feed(cn->ds, dir, c->data, c->len, c->fds, c->nfds);
		if (cn->xs)
			x11_feed(cn->xs, dir, c->data, c->len, c->fds, c->nfds);
		return 1;
	}

	free(c);
	if (n == 0 || errno == ECONNRESET)
		return 0;
	if (errno == EAGAIN || errno == EWOULDBLOCK)
		return 1;
	return -1;
}

/* Flush as much of q as possible to fd. Returns 0 or -1 on fatal error. */
static int pump_write(int fd, struct queue *q, uint64_t *total)
{
	while (q->head) {
		struct chunk *c = q->head;
		struct iovec iov = { c->data + c->off, c->len - c->off };
		char control[CMSG_SPACE(MAX_FDS * sizeof(int))];
		struct msghdr msg = {
			.msg_iov = &iov,
			.msg_iovlen = 1,
		};

		if (c->nfds > 0) {
			msg.msg_control = control;
			msg.msg_controllen =
				CMSG_SPACE(c->nfds * sizeof(int));
			struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
			cm->cmsg_level = SOL_SOCKET;
			cm->cmsg_type = SCM_RIGHTS;
			cm->cmsg_len = CMSG_LEN(c->nfds * sizeof(int));
			memcpy(CMSG_DATA(cm), c->fds, c->nfds * sizeof(int));
		}

		ssize_t n;
		do {
			n = sendmsg(fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
		} while (n < 0 && errno == EINTR);

		if (n > 0) {
			c->off += (size_t)n;
			q->bytes -= (size_t)n;
			*total += (size_t)n;
			/* SCM_RIGHTS travel with the first byte written;
			 * once n > 0 the fd batch has been handed over */
			for (int i = 0; i < c->nfds; i++)
				close(c->fds[i]);
			c->nfds = 0;
			if (c->off == c->len) {
				q->head = c->next;
				if (!q->head)
					q->tail = NULL;
				free(c);
				continue;
			}
			return 0; /* partial write, retry on next POLLOUT */
		}
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			return 0;
		return -1;
	}
	return 0;
}

/* Bind + listen on a UNIX socket. If abstract, path becomes the
 * Linux abstract name (leading NUL); else it's a filesystem path
 * which is unlinked first. Returns fd or -1. */
static int listen_unix(const char *path, bool abstract)
{
	int fd = socket(AF_UNIX,
			SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0)
		return -1;

	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	socklen_t addrlen;
	if (abstract) {
		size_t pl = strlen(path);
		if (pl + 1 >= sizeof(addr.sun_path)) {
			close(fd);
			errno = ENAMETOOLONG;
			return -1;
		}
		memcpy(addr.sun_path + 1, path, pl);
		addrlen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + pl);
	} else {
		size_t pl = strlen(path);
		if (pl >= sizeof(addr.sun_path)) {
			close(fd);
			errno = ENAMETOOLONG;
			return -1;
		}
		strcpy(addr.sun_path, path);
		unlink(path);
		addrlen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + pl + 1);
	}
	if (bind(fd, (struct sockaddr *)&addr, addrlen) < 0) {
		int e = errno;
		close(fd);
		errno = e;
		return -1;
	}
	if (listen(fd, 64) < 0) {
		int e = errno;
		close(fd);
		errno = e;
		return -1;
	}
	return fd;
}

static bool xws_binary_available(void)
{
	const char *path = getenv("PATH");
	if (!path)
		return false;
	const char *p = path;
	while (*p) {
		const char *sep = strchr(p, ':');
		size_t len = sep ? (size_t)(sep - p) : strlen(p);
		char cand[1024];
		if (len > 0 && len + 20 < sizeof(cand)) {
			memcpy(cand, p, len);
			snprintf(cand + len, sizeof(cand) - len,
				 "/xwayland-satellite");
			if (access(cand, X_OK) == 0)
				return true;
		}
		if (!sep)
			break;
		p = sep + 1;
	}
	return false;
}

static int xws_try_bind_display(int disp)
{
	char sp[108], lp[108];
	snprintf(sp, sizeof(sp), "/tmp/.X11-unix/X%d", disp);
	snprintf(lp, sizeof(lp), "/tmp/.X%d-lock", disp);
	struct stat st;
	if (access(lp, F_OK) == 0 || lstat(sp, &st) == 0) {
		errno = EADDRINUSE;
		return -1;
	}
	mkdir("/tmp/.X11-unix", 01777);
	int afd = listen_unix(sp, true);
	if (afd < 0)
		return -1;
	int ffd = listen_unix(sp, false);
	if (ffd < 0) {
		int e = errno;
		close(afd);
		errno = e;
		return -1;
	}
	xws_display = disp;
	snprintf(xws_sock_path, sizeof(xws_sock_path), "%s", sp);
	xws_listen_fds[0] = afd;
	xws_listen_fds[1] = ffd;
	return 0;
}

static int xws_setup_listen(int requested_disp)
{
	if (requested_disp >= 0)
		return xws_try_bind_display(requested_disp);
	for (int d = 60; d <= 99; d++) {
		if (xws_try_bind_display(d) == 0)
			return 0;
	}
	errno = EADDRINUSE;
	return -1;
}

static void xws_spawn(void)
{
	if (xws_running || xws_display < 0 ||
	    xws_listen_fds[0] < 0 || xws_listen_fds[1] < 0)
		return;
	pid_t pid = fork();
	if (pid < 0) {
		perror("wayluse: fork xwayland-satellite");
		return;
	}
	if (pid == 0) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		if (getppid() == 1)
			_exit(0);
		for (int i = 0; i < 2; i++) {
			int fl = fcntl(xws_listen_fds[i], F_GETFD);
			if (fl >= 0)
				fcntl(xws_listen_fds[i], F_SETFD,
				      fl & ~FD_CLOEXEC);
		}
		setenv("WAYLAND_DISPLAY", wayland_name_str, 1);
		unsetenv("DISPLAY");
		unsetenv("XAUTHORITY");
		if (!verbose) {
			int devnull = open("/dev/null", O_RDWR);
			if (devnull >= 0) {
				dup2(devnull, STDOUT_FILENO);
				dup2(devnull, STDERR_FILENO);
				if (devnull > 2)
					close(devnull);
			}
		}
		char disp[16], fd0[16], fd1[16];
		snprintf(disp, sizeof(disp), ":%d", xws_display);
		snprintf(fd0, sizeof(fd0), "%d", xws_listen_fds[0]);
		snprintf(fd1, sizeof(fd1), "%d", xws_listen_fds[1]);
		execlp("xwayland-satellite", "xwayland-satellite",
		       disp, "-listenfd", fd0, "-listenfd", fd1,
		       (char *)NULL);
		fprintf(stderr, "wayluse: execlp xwayland-satellite: %s\n",
			strerror(errno));
		_exit(127);
	}
	xws_pid = pid;
	xws_running = true;
	if (verbose)
		fprintf(stderr,
			"wayluse: spawned xwayland-satellite :%d (pid %d)\n",
			xws_display, (int)pid);
}

static void xws_shutdown(void)
{
	if (xws_pid > 0) {
		kill(xws_pid, SIGTERM);
		int reaped = 0;
		for (int i = 0; i < 50; i++) {
			if (waitpid(xws_pid, NULL, WNOHANG) != 0) {
				reaped = 1;
				break;
			}
			struct timespec ts = { 0, 10 * 1000 * 1000 };
			nanosleep(&ts, NULL);
		}
		if (!reaped) {
			kill(xws_pid, SIGKILL);
			waitpid(xws_pid, NULL, 0);
		}
		xws_pid = -1;
		xws_running = false;
	}
	for (int i = 0; i < 2; i++) {
		if (xws_listen_fds[i] >= 0) {
			close(xws_listen_fds[i]);
			xws_listen_fds[i] = -1;
		}
	}
	if (xws_sock_path[0]) {
		unlink(xws_sock_path);
		xws_sock_path[0] = 0;
	}
	xws_display = -1;
}

static bool is_xwayland_peer(int cfd)
{
	struct ucred cred;
	socklen_t len = sizeof(cred);
	if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
		return false;
	if (xws_pid > 0 && cred.pid == xws_pid)
		return true;
	char p[64], comm[32];
	snprintf(p, sizeof(p), "/proc/%d/comm", (int)cred.pid);
	FILE *f = fopen(p, "r");
	if (!f)
		return false;
	bool match = fgets(comm, sizeof(comm), f) &&
		     strstr(comm, "xwayland-sat") != NULL;
	fclose(f);
	return match;
}

static int connect_upstream(const char *path)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;

	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(addr.sun_path)) {
		close(fd);
		errno = ENAMETOOLONG;
		return -1;
	}
	strcpy(addr.sun_path, path);

	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(fd);
		return -1;
	}

	int fl = fcntl(fd, F_GETFL);
	fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	return fd;
}

/* Only consider conventional compositor socket names in automatic mode. */
static const char *resolve_wayland_upstream(char *path, size_t len)
{
	if (*wayland_upstream) {
		snprintf(path, len, "%s", wayland_upstream);
		return NULL;
	}

	int n = snprintf(path, len, "%s/wayland-0", wayland_runtime);
	if (n < 0 || (size_t)n >= len)
		return "runtime directory path too long";
	DIR *dir = opendir(wayland_runtime);
	if (!dir)
		return NULL; /* Report the OS error from connecting to wayland-0. */

	bool found = false;
	const char *error = NULL;
	struct dirent *entry;
	while ((entry = readdir(dir))) {
		const char *name = entry->d_name;
		if (strncmp(name, "wayland-", 8) || !name[8] ||
		    name[8 + strspn(name + 8, "0123456789")])
			continue;
		char candidate[sizeof(wayland_upstream)];
		n = snprintf(candidate, sizeof(candidate), "%s/%s", wayland_runtime, name);
		if (n < 0 || (size_t)n >= sizeof(candidate))
			continue;
		struct stat st, listener;
		if (stat(candidate, &st) < 0 || !S_ISSOCK(st.st_mode) ||
		    !strcmp(candidate, wayland_listener) ||
		    (stat(wayland_listener, &listener) == 0 &&
		     st.st_dev == listener.st_dev && st.st_ino == listener.st_ino))
			continue;
		int fd = connect_upstream(candidate);
		if (fd < 0)
			continue;
		close(fd);
		if (found) {
			error = "multiple Wayland sockets are available; specify -u or WAYLAND_DISPLAY";
			break;
		}
		snprintf(path, len, "%s", candidate);
		found = true;
	}
	closedir(dir);
	if (!found && !strcmp(path, wayland_listener))
		return "no upstream Wayland socket is available; specify -u or WAYLAND_DISPLAY";
	return error;
}

static void ctl_queue_frame(struct conn *c, const unsigned char *frame, size_t len)
{
	c->rpc_replied = true;
	if (!len) {
		c->dead = true;
		return;
	}
	while (len) {
		struct chunk *chunk = calloc(1, sizeof(*chunk));
		if (!chunk)
			die("malloc");
		chunk->len = len < sizeof(chunk->data) ? len : sizeof(chunk->data);
		memcpy(chunk->data, frame, chunk->len);
		queue_push(&c->to_cl, chunk);
		frame += chunk->len;
		len -= chunk->len;
	}
}

static void ctl_reply(struct conn *c, const char *output)
{
	if (c->dead || c->rpc_replied || !c->rpc_body)
		return;
	unsigned char frame[RPC_FRAME_LIMIT + 4];
	size_t len = wayluse_rpc_reply(c->rpc_body, c->rpc_len, output,
				      frame, sizeof(frame));
	ctl_queue_frame(c, frame, len);
}

static size_t ctl_frame_length(const unsigned char header[4])
{
	return (uint32_t)header[0] | (uint32_t)header[1] << 8 |
	       (uint32_t)header[2] << 16 | (uint32_t)header[3] << 24;
}

static void conn_free_inj(struct conn *c)
{
	struct inj_step *s = c->inj_head;
	while (s) {
		struct inj_step *next = s->next;
		if (s->reply_ctl)
			ctl_reply(s->reply_ctl, "err client disconnected\n");
		free(s);
		s = next;
	}
	c->inj_head = c->inj_tail = NULL;
}

static void detach_ctl_waiter(struct conn *conns, struct conn *ctl)
{
	for (struct conn *c = conns; c; c = c->next)
		for (struct inj_step *s = c->inj_head; s; s = s->next)
			if (s->reply_ctl == ctl)
				s->reply_ctl = NULL;
}

static void conn_free(struct conn *c)
{
	if (verbose)
		fprintf(stderr,
			"wayluse: client %d disconnected "
			"(%llu bytes up, %llu down)\n",
			c->id, (unsigned long long)c->bytes_up,
			(unsigned long long)c->bytes_down);
	conn_free_inj(c);
	for (int i = 0; i < POINTER_LIMIT; i++)
		pointer_overlay_free(&c->overlays[i]);
	wayland_events_free(&c->events);
	for (int i = 0; i < c->npending_fds; i++) close(c->pending_fds[i]);
	for (int i = 0; i < c->nrequest_fds; i++) close(c->request_fds[i]);
	for (int i = 0; i < c->nplain_req_fds; i++) close(c->plain_req_fds[i]);
	wayland_requests_free(&c->guarded_requests);
	dump_free(c->ds);
	x11_free(c->xs);
	close(c->cfd);
	if (c->ufd >= 0)
		close(c->ufd);
	queue_free(&c->to_up);
	queue_free(&c->to_cl);
	free(c->rpc_body);
	free(c);
}

static void reap_dead_conns(struct conn **conns)
{
	bool reaped;
	do {
		reaped = false;
		struct conn **pp = conns;
		while (*pp) {
			struct conn *c = *pp;
			if (c->dead) {
				if (c == shot_waiter) {
					shot_detach(shot_conn, c);
					shot_waiter = NULL;
				}
				if (c->is_ctl)
					detach_ctl_waiter(*conns, c);
				*pp = c->next;
				conn_free(c);
				reaped = true;
			} else {
				pp = &c->next;
			}
		}
	} while (reaped);
}

/* ---------------- control socket + event injection ----------------
 *
 * wayluse also listens on <socket>.ctl (e.g. wayluse.ctl), a
 * framed JSON-RPC command socket. Commands inject forged
 * compositor->client events into a proxied connection, so the app
 * processes input without the compositor focus ever moving - the
 * Wayland analogue of XSendEvent to a background window.
 *
 *   list                          list injectable conns
 *   type <sel> <text...>          type text (client keymap, US fallback)
 *   key <sel> <code|name>         press+release an evdev keycode
 *   press <sel> <code|name>       key down only
 *   release <sel> <code|name>     key up only
 *   click <sel> <x> <y> [btn]     pointer click (left/right/middle)
 *   doubleclick <sel> <x> <y> [btn]
 *                                 pointer double-click
 *   down <sel> <x> <y> [btn]      pointer button down (keeps surface entered)
 *   up <sel> [<x> <y>] [btn]      pointer button up (leaves when all released)
 *   dnd <sel> <fx> <fy> <tx> <ty> [btn]
 *                                 pointer drag and drop
 *   move <sel> <x> <y>            pointer enter+motion at coords
 *   scroll <sel> <x> <y> <dx> <dy>
 *   shot <sel> <path>             shm screenshot as binary PPM
 *   screen <path>                 composited screen capture as PNG
 *                                 (wlr-screencopy / ext-image-copy-capture)
 *   toplevels                     all compositor toplevels
 *   focus [<sel>|back]            show / move real keyboard focus
 *                                 (zwlr-foreign-toplevel-management)
 *
 * <sel> is a conn id number or a substring of app_id/title.
 * Replies: "ok", "err <msg>", or `list` output ended by "end".
 */

static uint32_t inj_serial = 1;

static uint64_t mstime64(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static uint32_t mstime(void)
{
	return (uint32_t)mstime64();
}

struct injbuf {
	uint8_t data[CHUNK_SIZE];
	size_t len;
};

static void inj_ev(struct injbuf *in, uint32_t oid, uint16_t op,
		   const uint32_t *args, int nargs)
{
	uint16_t l = 8 + (uint16_t)nargs * 4;
	if (in->len + l > sizeof(in->data))
		return;
	uint8_t *p = in->data + in->len;
	memcpy(p, &oid, 4);
	memcpy(p + 4, &op, 2);
	memcpy(p + 6, &l, 2);
	if (nargs)
		memcpy(p + 8, args, (size_t)nargs * 4);
	in->len += l;
}

#define INJ(in, oid, op, ...)                                          \
	do {                                                           \
		uint32_t a_[] = { __VA_ARGS__ };                       \
		inj_ev(in, oid, op, a_, (int)(sizeof(a_) / 4));          \
	} while (0)

static void inj_frame(struct injbuf *in, uint32_t ptr)
{
	inj_ev(in, ptr, 5, NULL, 0);
}

/* Broadcast wl_pointer events to all live wl_pointer objects on the
 * connection (matching a real compositor when a client binds wl_seat
 * multiple times, e.g. Firefox's GTK3 + Gecko seats). */
static void inj_ptr_enter(struct injbuf *in, const struct dump_target *t,
			  uint32_t ser, uint32_t surf, int x, int y)
{
	for (int i = 0; i < t->npointers; i++)
		INJ(in, t->pointers[i], 0, ser, surf,
		    (uint32_t)(int32_t)x * 256u, (uint32_t)(int32_t)y * 256u);
}

static void inj_ptr_leave(struct injbuf *in, const struct dump_target *t,
			  uint32_t ser, uint32_t surf)
{
	for (int i = 0; i < t->npointers; i++)
		INJ(in, t->pointers[i], 1, ser, surf);
}

static void inj_ptr_motion(struct injbuf *in, const struct dump_target *t,
			   uint32_t time_ms, int x, int y)
{
	for (int i = 0; i < t->npointers; i++)
		INJ(in, t->pointers[i], 2, time_ms,
		    (uint32_t)(int32_t)x * 256u, (uint32_t)(int32_t)y * 256u);
}

static void inj_ptr_button(struct injbuf *in, const struct dump_target *t,
			   uint32_t ser, uint32_t time_ms,
			   uint32_t btn, uint32_t state)
{
	for (int i = 0; i < t->npointers; i++)
		INJ(in, t->pointers[i], 3, ser, time_ms, btn, state);
}

static void inj_ptr_axis(struct injbuf *in, const struct dump_target *t,
			 uint32_t time_ms, uint32_t axis, int val)
{
	for (int i = 0; i < t->npointers; i++) {
		uint32_t ptr = t->pointers[i];
		uint32_t ver = t->pointer_versions[i];
		if (ver >= 8) {
			int v120 = (val / 15) * 120;
			if (!v120 && val)
				v120 = val * 8;
			INJ(in, ptr, 9, axis, (uint32_t)(int32_t)v120);
		} else if (ver >= 5) {
			INJ(in, ptr, 8, axis, (uint32_t)(int32_t)(val / 15));
		}
		INJ(in, ptr, 4, time_ms, axis, (uint32_t)(int32_t)val * 256u);
	}
}

static void inj_ptr_frame(struct injbuf *in, const struct dump_target *t)
{
	for (int i = 0; i < t->npointers; i++)
		if (t->pointer_versions[i] >= 5)
			inj_frame(in, t->pointers[i]);
}

/* Broadcast wl_keyboard events to all live wl_keyboard objects. */
static void inj_kb_enter(struct injbuf *in, const struct dump_target *t,
			 uint32_t ser, uint32_t surf)
{
	for (int i = 0; i < t->nkeyboards; i++)
		INJ(in, t->keyboards[i], 1, ser, surf, 0);
}

static void inj_kb_leave(struct injbuf *in, const struct dump_target *t,
			 uint32_t ser, uint32_t surf)
{
	for (int i = 0; i < t->nkeyboards; i++)
		INJ(in, t->keyboards[i], 2, ser, surf);
}

static void inj_kb_key(struct injbuf *in, const struct dump_target *t,
		       uint32_t ser, uint32_t time_ms,
		       uint32_t key, uint32_t state)
{
	for (int i = 0; i < t->nkeyboards; i++)
		INJ(in, t->keyboards[i], 3, ser, time_ms, key, state);
}

static void inj_kb_mods(struct injbuf *in, const struct dump_target *t,
			uint32_t ser, uint32_t dep)
{
	for (int i = 0; i < t->nkeyboards; i++)
		INJ(in, t->keyboards[i], 4, ser, dep, 0, 0, 0);
}

/* evdev code + shift flag for printable ASCII (US layout) */
static int char_keycode(char c, int *shift)
{
	static const char lo[] =
		"abcdefghijklmnopqrstuvwxyz1234567890-=[]\\;',./`";
	static const int lo_code[] = {
		30,48,46,32,18,33,34,35,23,36,37,38,50,49,24,25,16,19,
		31,20,22,47,17,45,21,44, 2,3,4,5,6,7,8,9,10,11,12,13,
		26,27,43,39,40,51,52,53,41,
	};
	static const char hi[] = "!@#$%^&*()_+{}|:\"<>?~";
	static const int hi_code[] = {
		2,3,4,5,6,7,8,9,10,11,12,13,26,27,43,39,40,51,52,53,41,
	};
	if (c == ' ') { *shift = 0; return 57; }
	if (c == '\n' || c == '\r') { *shift = 0; return 28; }
	if (c == '\t') { *shift = 0; return 15; }
	const char *p;
	if ((p = strchr(lo, c))) {
		*shift = 0;
		return lo_code[p - lo];
	}
	if (c >= 'A' && c <= 'Z') {
		*shift = 1;
		return lo_code[c - 'A'];
	}
	if ((p = strchr(hi, c))) {
		*shift = 1;
		return hi_code[p - hi];
	}
	return -1;
}

/* evdev code + shift for a byte of text: the client's advertised
 * keymap first, the builtin US table when none was seen or the
 * char is absent from it. */
static int cp_keycode(struct conn *c, uint8_t b, int *shift)
{
	int ev;
	if (c->ds && dump_keymap_lookup(c->ds, b, &ev, shift))
		return ev;
	return char_keycode((char)b, shift);
}

struct named_key { const char *name; int code; };
static const struct named_key key_names[] = {
	{ "esc", 1 }, { "enter", 28 }, { "tab", 15 }, { "space", 57 },
	{ "backspace", 14 }, { "delete", 111 }, { "insert", 110 },
	{ "home", 102 }, { "end", 107 }, { "pgup", 104 }, { "pgdn", 109 },
	{ "left", 105 }, { "right", 106 }, { "up", 103 }, { "down", 108 },
	{ "shift", 42 }, { "ctrl", 29 }, { "alt", 56 }, { "super", 125 },
	{ "f1", 59 }, { "f2", 60 }, { "f3", 61 }, { "f4", 62 },
	{ "f5", 63 }, { "f6", 64 }, { "f7", 65 }, { "f8", 66 },
	{ "f9", 67 }, { "f10", 68 }, { "f11", 87 }, { "f12", 88 },
	{ NULL, 0 },
};

static int parse_keycode(const char *s)
{
	if (isdigit((unsigned char)s[0]))
		return atoi(s);
	for (int i = 0; key_names[i].name; i++)
		if (!strcasecmp(s, key_names[i].name))
			return key_names[i].code;
	if (strlen(s) == 1) {
		int sh;
		return char_keycode(tolower((unsigned char)s[0]), &sh);
	}
	return -1;
}

static int parse_conn_surf_sel(const char *sel, int *cid, uint32_t *surf)
{
	if (!sel || !isdigit((unsigned char)sel[0]))
		return 0;
	char *end = NULL;
	long c = strtol(sel, &end, 10);
	if (c <= 0 || c > INT32_MAX)
		return 0;
	if (*end == '\0') {
		*cid = (int)c;
		*surf = 0;
		return 1;
	}
	if (*end == ':' && isdigit((unsigned char)end[1])) {
		char *end2 = NULL;
		unsigned long s = strtoul(end + 1, &end2, 10);
		if (*end2 == '\0' && s > 0 && s <= UINT32_MAX) {
			*cid = (int)c;
			*surf = (uint32_t)s;
			return 2;
		}
	}
	return 0;
}

/* Find a proxied conn/toplevel by conn id, conn:surface, or
 * app_id/title substring across all live toplevels. */
static struct conn *find_conn(struct conn *conns, const char *sel,
			      struct dump_target *t)
{
	int id = 0;
	uint32_t surf = 0;
	int mode = parse_conn_surf_sel(sel, &id, &surf);
	for (struct conn *c = conns; c; c = c->next) {
		if (c->is_ctl || !c->ds)
			continue;
		if (mode == 2 && c->id == id) {
			if (dump_target_by_surface(c->ds, surf, t))
				return c;
			return NULL;
		}
		if (mode == 1 && c->id == id) {
			dump_target_info(c->ds, t);
			return c;
		}
		if (mode == 0) {
			struct dump_target list[64];
			int n = dump_target_list(c->ds, list, 64);
			for (int i = n - 1; i >= 0; i--) {
				if ((list[i].app_id[0] &&
				     strcasestr(list[i].app_id, sel)) ||
				    (list[i].title[0] &&
				     strcasestr(list[i].title, sel))) {
					*t = list[i];
					return c;
				}
			}
		}
	}
	return NULL;
}

/* Accumulate a popup's origin through its parent chain into
 * toplevel-surface (window) coordinates. */
static void popup_abs(const struct dump_target *t, int idx,
		      int32_t *ox, int32_t *oy)
{
	const struct dump_popup *p = &t->popups[idx];
	int32_t x = p->x, y = p->y;
	for (int i = 0; i < t->npopups; i++)
		if (t->popups[i].surface == p->parent) {
			int32_t px, py;
			popup_abs(t, i, &px, &py);
			x += px;
			y += py;
			break;
		}
	*ox = x;
	*oy = y;
}

/* Map window coords to the surface that owns them: a live popup
 * (context menu/dropdown) if the point is inside one, else the
 * toplevel. Returns the target wl_surface, sets *lx, *ly to
 * surface-local coords, and optionally *pw, *ph to popup size. */
static uint32_t pick_surface_dims(const struct dump_target *t, int x, int y,
				  int *lx, int *ly, int *pw, int *ph)
{
	for (int i = t->npopups - 1; i >= 0; i--) {
		const struct dump_popup *p = &t->popups[i];
		int32_t ox, oy;
		popup_abs(t, i, &ox, &oy);
		if (x >= ox && x < ox + p->w && y >= oy && y < oy + p->h) {
			*lx = x - (int)ox;
			*ly = y - (int)oy;
			if (pw) *pw = (int)p->w;
			if (ph) *ph = (int)p->h;
			return p->surface;
		}
	}
	*lx = x;
	*ly = y;
	if (pw) *pw = 0;
	if (ph) *ph = 0;
	return t->surface;
}

static uint32_t pick_surface(const struct dump_target *t, int x, int y,
			     int *lx, int *ly)
{
	return pick_surface_dims(t, x, y, lx, ly, NULL, NULL);
}

static void inj_ref_add(struct inj_ref *refs, int *nrefs,
			struct dump_state *ds, uint32_t id, const char *iface)
{
	if (!id || !iface || *nrefs >= INJ_MAX_REFS)
		return;
	for (int i = 0; i < *nrefs; i++)
		if (refs[i].id == id && !strcmp(refs[i].iface, iface))
			return;
	refs[*nrefs].id = id;
	refs[*nrefs].gen = ds ? dump_object_gen(ds, id, iface) : 0;
	refs[*nrefs].iface = iface;
	(*nrefs)++;
}

static void inj_collect_refs(struct dump_state *ds, const uint8_t *data,
			     size_t len, struct inj_ref *refs, int *nrefs)
{
	if (!ds)
		return;
	for (size_t off = 0; off + 8 <= len;) {
		uint32_t oid;
		uint16_t op, mlen;
		memcpy(&oid, data + off, 4);
		memcpy(&op, data + off + 4, 2);
		memcpy(&mlen, data + off + 6, 2);
		if (mlen < 8 || (mlen & 3) || off + mlen > len)
			break;
		if (dump_object_gen(ds, oid, "wl_pointer")) {
			inj_ref_add(refs, nrefs, ds, oid, "wl_pointer");
			if ((op == 0 && mlen >= 24) ||
			    (op == 1 && mlen >= 16)) {
				uint32_t surf;
				memcpy(&surf, data + off + 12, 4);
				inj_ref_add(refs, nrefs, ds, surf,
					    "wl_surface");
			}
		} else if (dump_object_gen(ds, oid, "wl_keyboard")) {
			inj_ref_add(refs, nrefs, ds, oid, "wl_keyboard");
			if ((op == 1 && mlen >= 20) ||
			    (op == 2 && mlen >= 16)) {
				uint32_t surf;
				memcpy(&surf, data + off + 12, 4);
				inj_ref_add(refs, nrefs, ds, surf,
					    "wl_surface");
			}
		}
		off += mlen;
	}
}

static int inj_obj_alive(struct dump_state *ds, const struct inj_ref *refs,
			 int nrefs, uint32_t id, const char *iface)
{
	uint64_t cur = dump_object_gen(ds, id, iface);
	if (!cur)
		return 0;
	for (int i = 0; i < nrefs; i++)
		if (refs[i].id == id && !strcmp(refs[i].iface, iface))
			return refs[i].gen != 0 && refs[i].gen == cur;
	return 1;
}

/* Drop forged events that reference destroyed or replaced Wayland objects
 * (e.g. a popup wl_surface destroyed before a delayed wl_pointer.leave),
 * and omit orphaned wl_pointer.frame events whose group was dropped. */
static void inj_filter(struct conn *c, const struct inj_ref *refs, int nrefs,
		       const uint8_t *src, size_t srclen, struct injbuf *dst)
{
	dst->len = 0;
	if (!srclen)
		return;
	if (!c->ds) {
		size_t n = srclen < sizeof(dst->data) ? srclen : sizeof(dst->data);
		memcpy(dst->data, src, n);
		dst->len = n;
		return;
	}
	uint32_t pending_ptrs[DUMP_MAX_SEAT_DEVS];
	int npending_ptrs = 0;
	for (size_t off = 0; off + 8 <= srclen;) {
		uint32_t oid;
		uint16_t op, mlen;
		memcpy(&oid, src + off, 4);
		memcpy(&op, src + off + 4, 2);
		memcpy(&mlen, src + off + 6, 2);
		if (mlen < 8 || (mlen & 3) || off + mlen > srclen)
			break;
		int keep = 0;
		if (inj_obj_alive(c->ds, refs, nrefs, oid, "wl_pointer")) {
			if (op == 5) {
				for (int pi = 0; pi < npending_ptrs; pi++) {
					if (pending_ptrs[pi] == oid) {
						keep = 1;
						pending_ptrs[pi] =
							pending_ptrs[--npending_ptrs];
						break;
					}
				}
			} else if ((op == 0 && mlen >= 24) ||
				   (op == 1 && mlen >= 16)) {
				uint32_t surf;
				memcpy(&surf, src + off + 12, 4);
				if (inj_obj_alive(c->ds, refs, nrefs, surf,
						  "wl_surface"))
					keep = 1;
			} else {
				keep = 1;
			}
			if (keep && op != 5) {
				int found = 0;
				for (int pi = 0; pi < npending_ptrs; pi++)
					if (pending_ptrs[pi] == oid) {
						found = 1;
						break;
					}
				if (!found && npending_ptrs < DUMP_MAX_SEAT_DEVS)
					pending_ptrs[npending_ptrs++] = oid;
			}
		} else if (inj_obj_alive(c->ds, refs, nrefs, oid,
					 "wl_keyboard")) {
			if ((op == 1 && mlen >= 20) ||
			    (op == 2 && mlen >= 16)) {
				uint32_t surf;
				memcpy(&surf, src + off + 12, 4);
				if (inj_obj_alive(c->ds, refs, nrefs, surf,
						  "wl_surface"))
					keep = 1;
			} else {
				keep = 1;
			}
		}
		if (keep && dst->len + mlen <= sizeof(dst->data)) {
			memcpy(dst->data + dst->len, src + off, mlen);
			dst->len += mlen;
		}
		off += mlen;
	}
}

/* Queue the forged batch to a conn's client-facing queue. */
static void inject_filtered(struct conn *c, const struct inj_ref *refs,
			    int nrefs, const struct injbuf *in)
{
	if (!in || !in->len)
		return;
	struct injbuf filtered;
	inj_filter(c, refs, nrefs, in->data, in->len, &filtered);
	if (!filtered.len)
		return;
	struct chunk *ck = calloc(1, sizeof(*ck));
	if (!ck)
		die("malloc");
	ck->len = filtered.len;
	memcpy(ck->data, filtered.data, filtered.len);
	queue_push(&c->to_cl, ck);
	if (c->ds) { /* also decode forged events into the dump */
		dump_set_injecting(c->ds, 1);
		dump_feed(c->ds, DUMP_EV, ck->data, ck->len, NULL, 0);
		dump_set_injecting(c->ds, 0);
	}
}

static void inject(struct conn *c, struct injbuf *in)
{
	inject_filtered(c, NULL, 0, in);
}

static uint64_t inj_base_ms(struct conn *c)
{
	uint64_t now = mstime64();
	if (c->inj_tail && c->inj_tail->due_ms + 5 > now)
		return c->inj_tail->due_ms + 5;
	return now;
}

static void inj_schedule(struct conn *c, const struct injbuf *in,
			 uint64_t due_ms, uint64_t seq, uint32_t gate_surf,
			 struct conn *reply_ctl, const char *reply)
{
	struct inj_step *s = calloc(1, sizeof(*s));
	if (!s)
		die("malloc");
	s->due_ms = due_ms;
	s->seq = seq;
	s->gate_surf = gate_surf;
	s->gate_surf_gen = (c->ds && gate_surf)
		? dump_object_gen(c->ds, gate_surf, "wl_surface") : 0;
	s->len = in ? in->len : 0;
	if (s->len) {
		memcpy(s->data, in->data, s->len);
		inj_collect_refs(c->ds, s->data, s->len, s->refs, &s->nrefs);
	}
	s->reply_ctl = reply_ctl;
	if (reply)
		snprintf(s->reply, sizeof(s->reply), "%s", reply);
	if (c->inj_tail)
		c->inj_tail->next = s;
	else
		c->inj_head = s;
	c->inj_tail = s;
}

static void inj_flush_due(struct conn *conns, int *timeout_ms)
{
	uint64_t now = mstime64();
	for (struct conn *c = conns; c; c = c->next) {
		if (c->is_ctl || c->dead)
			continue;
		while (c->inj_head && c->inj_head->due_ms <= now) {
			struct inj_step *s = c->inj_head;
			c->inj_head = s->next;
			if (!c->inj_head)
				c->inj_tail = NULL;
			if (s->len && s->gate_surf && c->ds) {
				uint64_t cur = dump_object_gen(
					c->ds, s->gate_surf, "wl_surface");
				if (!s->gate_surf_gen ||
				    cur != s->gate_surf_gen) {
					s->len = 0;
					if (s->seq) {
						for (struct inj_step *p = c->inj_head;
						     p; p = p->next)
							if (p->seq == s->seq)
								p->len = 0;
					}
				}
			}
			if (s->len) {
				struct injbuf tmp;
				tmp.len = s->len;
				memcpy(tmp.data, s->data, s->len);
				inject_filtered(c, s->refs, s->nrefs, &tmp);
			}
			if (s->reply_ctl)
				ctl_reply(s->reply_ctl, s->reply);
			free(s);
		}
		if (c->inj_head) {
			uint64_t diff = c->inj_head->due_ms - now;
			int ms = diff > 10000 ? 10000 : (int)diff;
			if (*timeout_ms < 0 || ms < *timeout_ms)
				*timeout_ms = ms;
		}
	}
}

/* Called when a `screen` capture job finishes: delivers the reply to
 * the ctl conn that started it, then lets it close. */
static void shot_done(void *ctx, int ok, const char *msg)
{
	struct conn *w = ctx;
	if (shot_waiter == w)
		shot_waiter = NULL;
	if (w)
		ctl_reply(w, msg);
	(void)ok;
}

/* Lazily open the proxy's own upstream connection for toplevel focus
 * tracking (mirrors the `screen` capture connection). */
static struct focus *focus_get(void)
{
	if (focus_conn && focus_dead(focus_conn)) {
		focus_free(focus_conn);
		focus_conn = NULL;
	}
	if (!focus_conn) {
		char path[sizeof(wayland_upstream)];
		if (!resolve_wayland_upstream(path, sizeof(path)))
			focus_conn = focus_connect(path);
	}
	return focus_conn;
}

/* Handle a `screen <path>` command: captures every output through the
 * proxy's own upstream connection (wlr-screencopy or ext-image-copy-
 * capture) and writes PNG files. Returns 0 when the line is another
 * command, 1 when it replied synchronously, 2 when the reply is
 * deferred until the capture completes. */
static int ctl_screen(struct conn *self, char *line,
		      char *out, size_t outlen)
{
	if (strncmp(line, "screen", 6) ||
	    (line[6] && !strchr(" \t\n", line[6])))
		return 0;
	char *save = NULL;
	strtok_r(line, " \t\n", &save);
	char *path = strtok_r(NULL, " \t\n", &save);
	if (!path) {
		snprintf(out, outlen, "err usage: screen <path.png>\n");
		return 1;
	}
	if (!shot_conn || shot_dead(shot_conn)) {
		if (shot_conn)
			shot_free(shot_conn);
		shot_conn = NULL;
		char upstream[sizeof(wayland_upstream)];
		const char *error = resolve_wayland_upstream(upstream, sizeof(upstream));
		if (error) {
			snprintf(out, outlen, "err screen: %s\n", error);
			return 1;
		}
		shot_conn = shot_connect(upstream);
		if (!shot_conn) {
			snprintf(out, outlen, "err screen: connect %s: %s\n",
				 upstream, strerror(errno));
			return 1;
		}
	}
	if (shot_busy(shot_conn))
		snprintf(out, outlen, "err another capture in progress\n");
	else if (shot_request(shot_conn, path, shot_done, self) < 0)
		snprintf(out, outlen, "err screen: %s\n", strerror(errno));
	else {
		shot_waiter = self;
		return 2;
	}
	return 1;
}

static int parse_int(const char *s, int *out)
{
	if (!s || !*s)
		return -1;
	char *end = NULL;
	errno = 0;
	long v = strtol(s, &end, 10);
	if (errno || *end || v < INT32_MIN || v > INT32_MAX)
		return -1;
	*out = (int)v;
	return 0;
}

static int parse_button(const char *s, uint32_t *out)
{
	if (!s || !*s)
		return -1;
	if (!strcasecmp(s, "left")) { *out = 0x110; return 0; }
	if (!strcasecmp(s, "right")) { *out = 0x111; return 0; }
	if (!strcasecmp(s, "middle")) { *out = 0x112; return 0; }
	char *end = NULL;
	errno = 0;
	long n = strtol(s, &end, 0);
	if (errno || *end || n <= 0 || n > UINT32_MAX)
		return -1;
	*out = (uint32_t)n;
	return 0;
}

static int parse_pointer_id(const char *s, int *out)
{
	if (!s || !*s)
		return -1;
	char *end = NULL;
	errno = 0;
	long n = strtol(s, &end, 10);
	if (errno || *end || n < 0 || n >= POINTER_LIMIT)
		return -1;
	*out = (int)n;
	return 0;
}

static bool ptr_is_held(struct conn *c)
{
	if (!c->ptr_surf || c->ptr_nbtns <= 0)
		return false;
	if (!c->ds)
		return true;
	uint64_t cur = dump_object_gen(c->ds, c->ptr_surf, "wl_surface");
	if (!cur || cur != c->ptr_surf_gen) {
		c->ptr_surf = 0;
		c->ptr_surf_gen = 0;
		c->ptr_root_surf = 0;
		c->ptr_nbtns = 0;
		return false;
	}
	return true;
}

static void ptr_btn_add(struct conn *c, uint32_t btn)
{
	c->ptr_last_btn = btn;
	for (int i = 0; i < c->ptr_nbtns; i++)
		if (c->ptr_btns[i] == btn)
			return;
	if (c->ptr_nbtns < 8)
		c->ptr_btns[c->ptr_nbtns++] = btn;
}

static void ptr_btn_remove(struct conn *c, uint32_t btn)
{
	for (int i = 0; i < c->ptr_nbtns; i++) {
		if (c->ptr_btns[i] == btn) {
			c->ptr_btns[i] = c->ptr_btns[--c->ptr_nbtns];
			return;
		}
	}
}

/* Release any dangling held buttons and leave the held surface before
 * starting a self-contained pointer gesture (click/doubleclick/dnd).
 * Returns the surface ID that was left, or 0 if nothing was held. */
static uint32_t ptr_release_held_into(struct conn *c, struct injbuf *in,
				      const struct dump_target *t,
				      uint32_t t_ms)
{
	if (!ptr_is_held(c))
		return 0;
	uint32_t left_surf = c->ptr_surf;
	for (int i = c->ptr_nbtns - 1; i >= 0; i--) {
		inj_ptr_button(in, t, inj_serial++, t_ms, c->ptr_btns[i], 0);
		inj_ptr_frame(in, t);
	}
	inj_ptr_leave(in, t, inj_serial++, left_surf);
	inj_ptr_frame(in, t);
	c->ptr_surf = 0;
	c->ptr_surf_gen = 0;
	c->ptr_root_surf = 0;
	c->ptr_nbtns = 0;
	return left_surf;
}

static int ctl_acquire_pointer(struct conn *conns, struct conn *c,
			       int pointer_id, int explicit_pointer,
			       struct pointer_overlay **out_o,
			       char *out, size_t outlen)
{
	const struct pointer_identity *identity =
		pointer_registry_get(&pointer_registry, pointer_id);
	if (!identity && !explicit_pointer && pointer_id == 0) {
		pointer_registry_create(&pointer_registry, 0, NULL);
		identity = pointer_registry_get(&pointer_registry, 0);
	}
	if (!identity) {
		snprintf(out, outlen, "err unknown pointer ID\n");
		return -1;
	}
	struct pointer_overlay *o = &c->overlays[pointer_id];
	for (struct conn *other = conns; other; other = other->next) {
		if (other != c && !other->is_ctl && other->ds &&
		    other->overlays[pointer_id].target_set &&
		    overlay_hide_transactional(other, &other->overlays[pointer_id]) < 0) {
			snprintf(out, outlen, "err cannot move pointer\n");
			return -1;
		}
	}
	if (!o->slot_assigned) {
		unsigned used = 0;
		for (int i = 0; i < POINTER_LIMIT; i++)
			if (c->overlays[i].slot_assigned)
				used |= 1u << c->overlays[i].slot;
		for (int i = 0; i < POINTER_LIMIT; i++)
			if (!(used & (1u << i))) {
				o->slot = i;
				o->slot_assigned = 1;
				break;
			}
		if (!o->slot_assigned) {
			snprintf(out, outlen, "err no pointer slots\n");
			return -1;
		}
	}
	o->pointer_id = pointer_id;
	o->color = identity->color;
	*out_o = o;
	return 0;
}

static void ctl_move_pointer_overlay(struct pointer_overlay *o,
				     uint32_t root_parent, int root_x, int root_y,
				     uint32_t surf, int lx, int ly)
{
	if (!o->target_set || o->target_parent != surf) {
		o->x = lx; o->y = ly;
		o->vx = o->vy = 0;
		o->angle = o->target_angle = -2.236;
		o->target_set = 1;
	} else if (hypot(lx - o->x, ly - o->y) > 2.0) {
		o->target_angle = o->angle + remainder(
			atan2(ly - o->y, lx - o->x) - o->angle, 2.0 * M_PI);
	}
	o->root_parent = root_parent;
	o->root_x = root_x; o->root_y = root_y;
	o->target_parent = surf;
	o->tx = lx; o->ty = ly; o->moving = o->dirty = 1;
	clock_gettime(CLOCK_MONOTONIC, &o->last_tick);
}

static void ctl_format_pointer_reply(struct conn *c, struct pointer_overlay *o,
				     char *out, size_t outlen)
{
	struct dump_globals globals = { 0 };
	if (o && !o->ready && c->events.guarded_mode)
		dump_globals_info(c->ds, &globals);
	if (o && !o->ready && c->events.guarded_mode && !c->guard_prepared &&
	    globals.registry && globals.subcompositor_name && globals.shm_version == 1 &&
	    !globals.shm && !c->events.permanent_id)
		snprintf(out, outlen, "ok pointer-pending: waiting for a reusable Wayland ID\n");
	else if (o && !o->ready && c->events.guarded_mode &&
	    (!c->guard_prepared || !c->events.borrowed_compositor || c->guard_teardown))
		snprintf(out, outlen, "ok pointer-pending: waiting for Wayland globals\n");
	else if (o && !o->ready && c->events.nids < (size_t)(10 + o->slot * 6))
		snprintf(out, outlen, "ok pointer-pending: Wayland IDs %zu/%d\n",
			 c->events.nids, 10 + o->slot * 6);
	else if (o && !o->ready && !c->events.guarded_mode &&
		 (c->guarded_requests.len || c->nrequest_fds || dump_request_fd_order_uncertain(c->ds)))
		snprintf(out, outlen, "ok pointer-pending: unknown FD ordering\n");
	else if (o && !o->ready && !c->events.guarded_mode &&
		 (!c->events.registry || !c->events.compositor_name ||
		  !c->events.shm_name || !c->events.subcompositor_name))
		snprintf(out, outlen, "ok pointer-pending: waiting for Wayland globals\n");
	else
		snprintf(out, outlen, "ok\n");
}

/* Process one ctl command line; writes reply into out (NUL-terminated).
 * Returns 1 when a synchronous reply was written to out, or 2 when
 * the reply is deferred to a scheduled injection step. */
static int ctl_process_ex(struct conn *conns, struct conn *self, char *line,
			  char *out, size_t outlen)
{
	char *save = NULL;
	char *cmd = strtok_r(line, " \t\n", &save);
	if (!cmd) {
		snprintf(out, outlen, "err empty\n");
		return 1;
	}


	if (!strcmp(cmd, "display")) {
		const char *dbus = dbus_conn ? dbus_proxy_address(dbus_conn) : NULL;
		if (xws_display >= 0) {
			if (dbus)
				snprintf(out, outlen, "wayland=%s x11=:%d dbus=%s\n",
					 wayland_name_str, xws_display, dbus);
			else
				snprintf(out, outlen, "wayland=%s x11=:%d\n",
					 wayland_name_str, xws_display);
		} else {
			if (dbus)
				snprintf(out, outlen, "wayland=%s x11=none dbus=%s\n",
					 wayland_name_str, dbus);
			else
				snprintf(out, outlen, "wayland=%s x11=none\n",
					 wayland_name_str);
		}
		return 1;
	}

	if (!strcmp(cmd, "picker")) {
		if (!dbus_conn) {
			snprintf(out, outlen, "err dbus proxy not active\n");
			return 1;
		}
		char *action = strtok_r(NULL, " \t\n", &save);
		if (action && !strcmp(action, "next")) {
			const char *uris[64];
			char ubuf[64][2048];
			size_t n = 0;
			int cancel = 0;
			char *tok;
			while ((tok = strtok_r(NULL, " \t\n", &save)) && n < 64) {
				if (!strcmp(tok, "--cancel") && n == 0) {
					cancel = 1;
					continue;
				}
				if (dbus_path_to_file_uri(tok, ubuf[n],
							  sizeof(ubuf[n])) < 0) {
					snprintf(out, outlen, "err invalid path\n");
					return 1;
				}
				uris[n] = ubuf[n];
				n++;
			}
			if (cancel) {
				if (dbus_proxy_picker_next(dbus_conn, NULL, 0, 1) < 0) {
					snprintf(out, outlen, "err picker next failed\n");
					return 1;
				}
			} else if (!n || dbus_proxy_picker_next(dbus_conn, uris, n, 0) < 0) {
				snprintf(out, outlen, "err invalid path\n");
				return 1;
			}
			snprintf(out, outlen, "ok\n");
			return 1;
		}
		if (action && !strcmp(action, "clear")) {
			dbus_proxy_picker_clear(dbus_conn);
			snprintf(out, outlen, "ok\n");
			return 1;
		}
		if (action && !strcmp(action, "list")) {
			memset(out, 0, outlen);
			dbus_proxy_picker_list(dbus_conn, out, outlen);
			return 1;
		}
		snprintf(out, outlen,
			 "err usage: picker next <path...>|--cancel | picker clear | picker list\n");
		return 1;
	}

	if (!strcmp(cmd, "pointer")) {
		char *action = strtok_r(NULL, " \t\n", &save);
		if (!action) {
			snprintf(out, outlen, "err usage: pointer create|list\n");
			return 1;
		}
		if (!strcmp(action, "list")) {
			size_t off = 0;
			for (int i = 0; i < POINTER_LIMIT && off < outlen; i++) {
				const struct pointer_identity *p = pointer_registry_get(&pointer_registry, i);
				if (!p) continue;
				int n = snprintf(out + off, outlen - off, "id=%d label=%s\n", i, p->label);
				if (n < 0 || (size_t)n >= outlen - off) { off = outlen - 1; break; }
				off += (size_t)n;
			}
			snprintf(out + off, outlen - off, "end\n");
			return 1;
		}
		if (!strcmp(action, "hide") || !strcmp(action, "delete")) {
			char *value = strtok_r(NULL, " \t\n", &save), *end;
			if (!value || !*value) { snprintf(out, outlen, "err invalid pointer ID\n"); return 1; }
			long id = strtol(value, &end, 10);
			if (*end || id < 0 || id >= POINTER_LIMIT || !pointer_registry_get(&pointer_registry, (int)id)) {
				snprintf(out, outlen, "err unknown pointer ID\n"); return 1;
			}
			for (struct conn *c = conns; c; c = c->next)
				if (!c->is_ctl && c->ds && overlay_hide_transactional(c, &c->overlays[id]) < 0) {
					snprintf(out, outlen, "err cannot hide pointer\n"); return 1;
				}
			if (!strcmp(action, "delete")) pointer_registry_remove(&pointer_registry, (int)id);
			snprintf(out, outlen, "ok\n");
			return 1;
		}
		if (!strcmp(action, "create")) {
			int id = -1, have_id = 0;
			char *label = NULL, *arg;
			while ((arg = strtok_r(NULL, " \t\n", &save))) {
				if (!strcmp(arg, "--id") && !have_id) {
					char *value = strtok_r(NULL, " \t\n", &save), *end;
					if (!value || !*value) { snprintf(out, outlen, "err invalid ID\n"); return 1; }
					long n = strtol(value, &end, 10);
					if (*end || n < 0 || n >= POINTER_LIMIT) { snprintf(out, outlen, "err invalid ID\n"); return 1; }
					id = (int)n; have_id = 1;
				} else if (!strcmp(arg, "--label")) {
					label = save + strspn(save, " \t");
					label[strcspn(label, "\n")] = 0;
					break;
				} else { snprintf(out, outlen, "err unknown pointer option\n"); return 1; }
			}
			int created = pointer_registry_create(&pointer_registry, id, label);
			if (created < 0) snprintf(out, outlen, "err pointer create: %s\n", strerror(errno));
			else snprintf(out, outlen, "id %d\n", created);
			return 1;
		}
		snprintf(out, outlen, "err unknown pointer command\n");
		return 1;
	}

	if (!strcmp(cmd, "focus") || !strcmp(cmd, "toplevels")) {
		struct focus *f = focus_get();
		if (!f) {
			snprintf(out, outlen, "err no upstream connection\n");
			return 1;
		}
		if (!focus_supported(f)) {
			snprintf(out, outlen,
				 "err no foreign-toplevel protocol (zwlr_foreign_toplevel_manager_v1)\n");
			return 1;
		}
		if (!strcmp(cmd, "toplevels")) {
			focus_toplevels(f, out, outlen);
			return 1;
		}
		char *sel = strtok_r(NULL, " \t\n", &save);
		if (!sel) {
			if (!focus_current(f, out, outlen))
				snprintf(out, outlen, "focus none\n");
			return 1;
		}
		if (focus_activate(f, sel) < 0)
			snprintf(out, outlen, "err focus: %s\n",
				 strerror(errno));
		else
			snprintf(out, outlen, "ok\n");
		return 1;
	}

	if (!strcmp(cmd, "list")) {
		size_t off = 0;
		for (struct conn *c = conns; c && off + 320 < outlen; c = c->next) {
			if (c->is_ctl || !c->ds)
				continue;
			struct dump_target list[64];
			int n = dump_target_list(c->ds, list, 64);
			if (n == 0) {
				dump_target_info(c->ds, &list[0]);
				n = 1;
			}
			for (int k = 0; k < n && off + 320 < outlen; k++) {
				struct dump_target *t = &list[k];
				off += snprintf(out + off, outlen - off,
						"conn=%d surface=%u pointer=%u keyboard=%u seatv=%u real_ser=%u popups=%d keymap=%d shotbuf=%u pid=%d geom=%d,%d,%d,%d app_id=\"%s\" title=\"%s\"\n",
						c->id, t->surface, t->pointer,
						t->keyboard, t->seat_version,
						t->real_serial, t->npopups,
						t->nkeymap, t->shotbuf,
						(int)c->peer_pid, t->geom_x, t->geom_y,
						t->geom_w, t->geom_h,
						t->app_id, t->title);
				for (int i = 0; i < t->npopups && off + 120 < outlen; i++)
					off += snprintf(out + off, outlen - off,
							"  popup surf=%u parent=%u %d,%d %dx%d\n",
							t->popups[i].surface,
							t->popups[i].parent,
							t->popups[i].x, t->popups[i].y,
							t->popups[i].w, t->popups[i].h);
			}
		}
		snprintf(out + off, outlen - off, "end\n");
		return 1;
	}

	char *sel = strtok_r(NULL, " \t\n", &save);
	if (!sel) {
		snprintf(out, outlen, "err usage: %s <sel> ...\n", cmd);
		return 1;
	}
	struct dump_target t;
	struct conn *c = find_conn(conns, sel, &t);
	if (!c) {
		snprintf(out, outlen, "err no conn matching '%s'\n", sel);
		return 1;
	}
	if (!t.surface) {
		snprintf(out, outlen, "err conn %d has no toplevel yet\n",
			 c->id);
		return 1;
	}

	struct injbuf in = { .len = 0 };
	uint32_t now = mstime();
	uint32_t ksurf = t.npopups ? t.popups[t.npopups - 1].surface
				   : t.surface;

	if (!strcmp(cmd, "type")) {
		char *text = strtok_r(NULL, "", &save);
		if (!text || !t.keyboard) {
			snprintf(out, outlen,
				 "err type needs text and a wl_keyboard\n");
			return 1;
		}
		while (*text == ' ' || *text == '\t')
			text++;
		if (c->is_xwayland && self) {
			uint64_t base = inj_base_ms(c);
			uint64_t seq = ++c->inj_seq;
			inj_kb_enter(&in, &t, inj_serial++, ksurf);
			inj_schedule(c, &in, base, seq, ksurf, NULL, NULL);
			in.len = 0;
			uint32_t kt = (uint32_t)(base + 30);
			for (char *p = text; *p && *p != '\n'; p++) {
				int sh;
				int code = cp_keycode(c, (unsigned char)*p, &sh);
				if (code < 0)
					continue;
				if (sh)
					inj_kb_mods(&in, &t, inj_serial++, 1);
				inj_kb_key(&in, &t, inj_serial++, kt, code, 1);
				inj_kb_key(&in, &t, inj_serial++, kt + 4, code, 0);
				if (sh)
					inj_kb_mods(&in, &t, inj_serial++, 0);
				kt += 8;
			}
			inj_schedule(c, &in, base + 30, seq, ksurf, NULL, NULL);
			in.len = 0;
			inj_kb_leave(&in, &t, inj_serial++, ksurf);
			inj_schedule(c, &in, base + 50, seq, 0, self, "ok\n");
			return 2;
		}
		inj_kb_enter(&in, &t, inj_serial++, ksurf);
		for (char *p = text; *p && *p != '\n'; p++) {
			int sh;
			int code = cp_keycode(c, (unsigned char)*p, &sh);
			if (code < 0)
				continue;
			if (sh)
				inj_kb_mods(&in, &t, inj_serial++, 1);
			inj_kb_key(&in, &t, inj_serial++, now, code, 1);
			inj_kb_key(&in, &t, inj_serial++, now + 4, code, 0);
			if (sh)
				inj_kb_mods(&in, &t, inj_serial++, 0);
			now += 8;
		}
		inj_kb_leave(&in, &t, inj_serial++, ksurf);
		inject(c, &in);
		snprintf(out, outlen, "ok\n");
		return 1;
	}

	if (!strcmp(cmd, "key") || !strcmp(cmd, "press") ||
	    !strcmp(cmd, "release")) {
		char *ks = strtok_r(NULL, " \t\n", &save);
		if (!ks || !t.keyboard) {
			snprintf(out, outlen, "err %s needs a keycode/name and a wl_keyboard\n", cmd);
			return 1;
		}
		int code = parse_keycode(ks);
		if (code < 0) {
			snprintf(out, outlen, "err unknown key '%s'\n", ks);
			return 1;
		}
		if (c->is_xwayland && self) {
			uint64_t base = inj_base_ms(c);
			uint64_t seq = ++c->inj_seq;
			inj_kb_enter(&in, &t, inj_serial++, ksurf);
			inj_schedule(c, &in, base, seq, ksurf, NULL, NULL);
			in.len = 0;
			uint32_t kt = (uint32_t)(base + 30);
			if (strcmp(cmd, "release"))
				inj_kb_key(&in, &t, inj_serial++, kt, code, 1);
			if (strcmp(cmd, "press"))
				inj_kb_key(&in, &t, inj_serial++, kt + 4, code, 0);
			inj_schedule(c, &in, base + 30, seq, ksurf, NULL, NULL);
			in.len = 0;
			inj_kb_leave(&in, &t, inj_serial++, ksurf);
			inj_schedule(c, &in, base + 50, seq, 0, self, "ok\n");
			return 2;
		}
		inj_kb_enter(&in, &t, inj_serial++, ksurf);
		if (strcmp(cmd, "release"))
			inj_kb_key(&in, &t, inj_serial++, now, code, 1);
		if (strcmp(cmd, "press"))
			inj_kb_key(&in, &t, inj_serial++, now + 4, code, 0);
		inj_kb_leave(&in, &t, inj_serial++, ksurf);
		inject(c, &in);
		snprintf(out, outlen, "ok\n");
		return 1;
	}

	if (!strcmp(cmd, "click") || !strcmp(cmd, "doubleclick") ||
	    !strcmp(cmd, "down") || !strcmp(cmd, "move")) {
		bool is_click = !strcmp(cmd, "click");
		bool is_dbl = !strcmp(cmd, "doubleclick");
		bool is_down = !strcmp(cmd, "down");
		bool is_move = !strcmp(cmd, "move");
		char *xs = strtok_r(NULL, " \t\n", &save);
		char *ys = strtok_r(NULL, " \t\n", &save);
		char *bs = NULL, *arg;
		int pointer_id = 0, explicit_pointer = 0;
		while ((arg = strtok_r(NULL, " \t\n", &save))) {
			if (!strcmp(arg, "--pointer") && !explicit_pointer) {
				char *value = strtok_r(NULL, " \t\n", &save);
				if (parse_pointer_id(value, &pointer_id) < 0) {
					snprintf(out, outlen, "err invalid pointer ID\n");
					return 1;
				}
				explicit_pointer = 1;
			} else if (!bs && !is_move && strcmp(arg, "--pointer")) {
				bs = arg;
			} else {
				snprintf(out, outlen, "err invalid %s options\n", cmd);
				return 1;
			}
		}
		if (!xs || !ys || !t.pointer) {
			snprintf(out, outlen,
				 "err %s needs x y and a wl_pointer\n", cmd);
			return 1;
		}
		int x = 0, y = 0;
		if (parse_int(xs, &x) < 0 || parse_int(ys, &y) < 0) {
			snprintf(out, outlen, "err invalid coordinates\n");
			return 1;
		}
		uint32_t button = 0x110; /* BTN_LEFT */
		if (bs && parse_button(bs, &button) < 0) {
			snprintf(out, outlen, "err invalid button\n");
			return 1;
		}

		bool held_here = ptr_is_held(c) && c->ptr_root_surf == t.surface;
		int lx, ly, pw = 0;
		uint32_t surf;
		if (is_move && held_here) {
			surf = c->ptr_surf;
			lx = x - c->ptr_surf_ox;
			ly = y - c->ptr_surf_oy;
		} else {
			surf = pick_surface_dims(&t, x, y, &lx, &ly, &pw, NULL);
		}

		struct pointer_overlay *o = NULL;
		if (!is_move || explicit_pointer) {
			if (ctl_acquire_pointer(conns, c, pointer_id,
						explicit_pointer, &o,
						out, outlen) < 0)
				return 1;
			ctl_move_pointer_overlay(o, t.surface, x, y, surf, lx, ly);
			ctl_format_pointer_reply(c, o, out, outlen);
		} else {
			snprintf(out, outlen, "ok\n");
			if (held_here && c->ptr_pointer_id >= 0 &&
			    c->ptr_pointer_id < POINTER_LIMIT &&
			    c->overlays[c->ptr_pointer_id].target_set) {
				ctl_move_pointer_overlay(
					&c->overlays[c->ptr_pointer_id],
					t.surface, x, y, surf, lx, ly);
			}
		}

		c->ptr_x = x;
		c->ptr_y = y;
		c->ptr_has_pos = 1;

		if (is_move && held_here) {
			if (c->is_xwayland && self) {
				uint64_t base = inj_base_ms(c);
				uint64_t seq = ++c->inj_seq;
				inj_ptr_motion(&in, &t, (uint32_t)base, lx, ly);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, base, seq, 0, self, out);
				return 2;
			}
			inj_ptr_motion(&in, &t, now, lx, ly);
			inj_ptr_frame(&in, &t);
			inject(c, &in);
			return 1;
		}

		if (is_down) {
			bool was_held = ptr_is_held(c);
			uint32_t prev_surf = was_held ? c->ptr_surf : 0;
			bool need_enter = (!was_held || prev_surf != surf);
			c->ptr_surf = surf;
			c->ptr_surf_gen = c->ds
				? dump_object_gen(c->ds, surf, "wl_surface")
				: 0;
			c->ptr_root_surf = t.surface;
			c->ptr_surf_ox = x - lx;
			c->ptr_surf_oy = y - ly;
			c->ptr_pointer_id = pointer_id;
			ptr_btn_add(c, button);

			if (c->is_xwayland && self) {
				uint64_t base = inj_base_ms(c);
				uint64_t seq = ++c->inj_seq;
				int is_popup = (surf != t.surface);
				if (need_enter) {
					if (was_held && prev_surf != surf) {
						inj_ptr_leave(&in, &t,
							      inj_serial++,
							      prev_surf);
						inj_ptr_frame(&in, &t);
					} else if (!was_held && is_popup) {
						inj_ptr_leave(&in, &t,
							      inj_serial++,
							      t.surface);
						inj_ptr_frame(&in, &t);
					}
					inj_ptr_enter(&in, &t, inj_serial++,
						      surf, lx, ly);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, base, seq, surf,
						     NULL, NULL);
					in.len = 0;
					if (is_popup) {
						int pre_x = lx > 0 ? lx - 1
							: (pw > 1 ? lx + 1 : lx);
						inj_ptr_motion(&in, &t,
							       (uint32_t)(base + 15),
							       pre_x, ly);
						inj_ptr_frame(&in, &t);
						inj_schedule(c, &in, base + 15,
							     seq, surf,
							     NULL, NULL);
						in.len = 0;
						inj_ptr_motion(&in, &t,
							       (uint32_t)(base + 30),
							       lx, ly);
						inj_ptr_frame(&in, &t);
						inj_schedule(c, &in, base + 30,
							     seq, surf,
							     NULL, NULL);
						in.len = 0;
						inj_ptr_button(&in, &t,
							       inj_serial++,
							       (uint32_t)(base + 45),
							       button, 1);
						inj_ptr_frame(&in, &t);
						inj_schedule(c, &in, base + 45,
							     seq, surf,
							     self, out);
					} else {
						inj_ptr_motion(&in, &t,
							       (uint32_t)(base + 25),
							       lx, ly);
						inj_ptr_frame(&in, &t);
						inj_ptr_button(&in, &t,
							       inj_serial++,
							       (uint32_t)(base + 25),
							       button, 1);
						inj_ptr_frame(&in, &t);
						inj_schedule(c, &in, base + 25,
							     seq, surf,
							     self, out);
					}
				} else {
					inj_ptr_motion(&in, &t, (uint32_t)base,
						       lx, ly);
					inj_ptr_frame(&in, &t);
					inj_ptr_button(&in, &t, inj_serial++,
						       (uint32_t)base,
						       button, 1);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, base, seq, surf,
						     self, out);
				}
				return 2;
			}
			if (need_enter) {
				if (was_held && prev_surf != surf) {
					inj_ptr_leave(&in, &t, inj_serial++,
						      prev_surf);
					inj_ptr_frame(&in, &t);
				} else if (!was_held && surf != t.surface) {
					inj_ptr_leave(&in, &t, inj_serial++,
						      t.surface);
					inj_ptr_frame(&in, &t);
				}
				inj_ptr_enter(&in, &t, inj_serial++,
					      surf, lx, ly);
			}
			inj_ptr_motion(&in, &t, now, lx, ly);
			inj_ptr_frame(&in, &t);
			inj_ptr_button(&in, &t, inj_serial++, now, button, 1);
			inj_ptr_frame(&in, &t);
			inject(c, &in);
			return 1;
		}

		if (is_dbl) {
			c->ptr_last_btn = button;
			if (self) {
				uint64_t base = inj_base_ms(c);
				uint64_t seq = ++c->inj_seq;
				int is_popup = (surf != t.surface);
				uint32_t prev_left = ptr_release_held_into(
					c, &in, &t, (uint32_t)base);
				if (is_popup && prev_left != t.surface) {
					inj_ptr_leave(&in, &t, inj_serial++,
						      t.surface);
					inj_ptr_frame(&in, &t);
				}
				inj_ptr_enter(&in, &t, inj_serial++,
					      surf, lx, ly);
				if (!c->is_xwayland)
					inj_ptr_motion(&in, &t, (uint32_t)base,
						       lx, ly);
				inj_ptr_frame(&in, &t);
				uint64_t t_click;
				if (c->is_xwayland) {
					inj_schedule(c, &in, base, seq, surf,
						     NULL, NULL);
					in.len = 0;
					if (is_popup) {
						int pre_x = lx > 0 ? lx - 1
							: (pw > 1 ? lx + 1 : lx);
						inj_ptr_motion(&in, &t,
							       (uint32_t)(base + 15),
							       pre_x, ly);
						inj_ptr_frame(&in, &t);
						inj_schedule(c, &in, base + 15,
							     seq, surf,
							     NULL, NULL);
						in.len = 0;
						inj_ptr_motion(&in, &t,
							       (uint32_t)(base + 30),
							       lx, ly);
						inj_ptr_frame(&in, &t);
						inj_schedule(c, &in, base + 30,
							     seq, surf,
							     NULL, NULL);
						in.len = 0;
						t_click = base + 45;
						inj_ptr_button(&in, &t,
							       inj_serial++,
							       (uint32_t)t_click,
							       button, 1);
						inj_ptr_frame(&in, &t);
						inj_schedule(c, &in, t_click,
							     seq, surf,
							     NULL, NULL);
						in.len = 0;
					} else {
						t_click = base + 25;
						inj_ptr_motion(&in, &t,
							       (uint32_t)t_click,
							       lx, ly);
						inj_ptr_frame(&in, &t);
						inj_ptr_button(&in, &t,
							       inj_serial++,
							       (uint32_t)t_click,
							       button, 1);
						inj_ptr_frame(&in, &t);
						inj_schedule(c, &in, t_click,
							     seq, surf,
							     NULL, NULL);
						in.len = 0;
					}
				} else {
					t_click = base;
					inj_ptr_button(&in, &t, inj_serial++,
						       (uint32_t)t_click,
						       button, 1);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, t_click, seq, surf,
						     NULL, NULL);
					in.len = 0;
				}
				/* Click 1 UP (gate=0 so button never sticks) */
				inj_ptr_button(&in, &t, inj_serial++,
					       (uint32_t)(t_click + 30),
					       button, 0);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, t_click + 30, seq, 0,
					     NULL, NULL);
				in.len = 0;
				/* Click 2 DOWN (gate=surf) */
				inj_ptr_button(&in, &t, inj_serial++,
					       (uint32_t)(t_click + 80),
					       button, 1);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, t_click + 80, seq, surf,
					     NULL, NULL);
				in.len = 0;
				/* Click 2 UP (gate=0) */
				inj_ptr_button(&in, &t, inj_serial++,
					       (uint32_t)(t_click + 110),
					       button, 0);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, t_click + 110, seq, 0,
					     NULL, NULL);
				in.len = 0;
				/* Leave */
				inj_ptr_leave(&in, &t, inj_serial++, surf);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, t_click + 130, seq, 0,
					     self, out);
				return 2;
			}
			uint32_t prev_left = ptr_release_held_into(
				c, &in, &t, now);
			if (surf != t.surface && prev_left != t.surface) {
				inj_ptr_leave(&in, &t, inj_serial++, t.surface);
				inj_ptr_frame(&in, &t);
			}
			inj_ptr_enter(&in, &t, inj_serial++, surf, lx, ly);
			inj_ptr_motion(&in, &t, now, lx, ly);
			inj_ptr_frame(&in, &t);
			inj_ptr_button(&in, &t, inj_serial++, now, button, 1);
			inj_ptr_frame(&in, &t);
			inj_ptr_button(&in, &t, inj_serial++, now + 30,
				       button, 0);
			inj_ptr_frame(&in, &t);
			inj_ptr_button(&in, &t, inj_serial++, now + 80,
				       button, 1);
			inj_ptr_frame(&in, &t);
			inj_ptr_button(&in, &t, inj_serial++, now + 110,
				       button, 0);
			inj_ptr_frame(&in, &t);
			inj_ptr_leave(&in, &t, inj_serial++, surf);
			inj_ptr_frame(&in, &t);
			inject(c, &in);
			return 1;
		}

		/* click or non-held move */
		if (is_click)
			c->ptr_last_btn = button;
		if (c->is_xwayland && self) {
			uint64_t base = inj_base_ms(c);
			uint64_t seq = ++c->inj_seq;
			int is_popup = (surf != t.surface);
			uint32_t prev_left = ptr_release_held_into(
				c, &in, &t, (uint32_t)base);
			if (is_popup && prev_left != t.surface) {
				inj_ptr_leave(&in, &t, inj_serial++, t.surface);
				inj_ptr_frame(&in, &t);
			}
			inj_ptr_enter(&in, &t, inj_serial++, surf, lx, ly);
			inj_ptr_frame(&in, &t);
			inj_schedule(c, &in, base, seq, surf, NULL, NULL);
			in.len = 0;
			if (is_popup) {
				/* xwayland-satellite defers wl_pointer.enter on
				 * popups (PendingEnter) until the first motion
				 * or button arrives, and GTK3 GtkMenu ignores
				 * enter / fast clicks until >= 2 motion events
				 * land inside the item. Send two separated
				 * motion steps (with a 1px delta) before press. */
				int pre_x = lx > 0 ? lx - 1
						   : (pw > 1 ? lx + 1 : lx);
				inj_ptr_motion(&in, &t, (uint32_t)(base + 15),
					       pre_x, ly);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, base + 15, seq, surf,
					     NULL, NULL);
				in.len = 0;
				inj_ptr_motion(&in, &t, (uint32_t)(base + 30),
					       lx, ly);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, base + 30, seq, surf,
					     NULL, NULL);
				in.len = 0;
				if (is_click) {
					inj_ptr_button(&in, &t, inj_serial++,
						       (uint32_t)(base + 45),
						       button, 1);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, base + 45, seq,
						     surf, NULL, NULL);
					in.len = 0;
					inj_ptr_button(&in, &t, inj_serial++,
						       (uint32_t)(base + 75),
						       button, 0);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, base + 75, seq, 0,
						     NULL, NULL);
					in.len = 0;
					inj_ptr_leave(&in, &t, inj_serial++,
						      surf);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, base + 95, seq, 0,
						     self, out);
				} else {
					inj_ptr_leave(&in, &t, inj_serial++,
						      surf);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, base + 50, seq, 0,
						     self, out);
				}
				return 2;
			}
			inj_ptr_motion(&in, &t, (uint32_t)(base + 25), lx, ly);
			inj_ptr_frame(&in, &t);
			if (is_click) {
				inj_ptr_button(&in, &t, inj_serial++,
					       (uint32_t)(base + 25),
					       button, 1);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, base + 25, seq, surf,
					     NULL, NULL);
				in.len = 0;
				inj_ptr_button(&in, &t, inj_serial++,
					       (uint32_t)(base + 55),
					       button, 0);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, base + 55, seq, 0,
					     NULL, NULL);
				in.len = 0;
				inj_ptr_leave(&in, &t, inj_serial++, surf);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, base + 75, seq, 0,
					     self, out);
			} else {
				inj_schedule(c, &in, base + 25, seq, surf,
					     NULL, NULL);
				in.len = 0;
				inj_ptr_leave(&in, &t, inj_serial++, surf);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, base + 45, seq, 0,
					     self, out);
			}
			return 2;
		}
		uint32_t t_down = (is_click && now > 0) ? now - 1 : now;
		uint32_t prev_left = ptr_release_held_into(c, &in, &t, t_down);
		if (surf != t.surface && prev_left != t.surface) {
			inj_ptr_leave(&in, &t, inj_serial++, t.surface);
			inj_ptr_frame(&in, &t);
		}
		inj_ptr_enter(&in, &t, inj_serial++, surf, lx, ly);
		inj_ptr_motion(&in, &t, t_down, lx, ly);
		inj_ptr_frame(&in, &t);
		if (is_click) {
			inj_ptr_button(&in, &t, inj_serial++, t_down,
				       button, 1);
			inj_ptr_frame(&in, &t);
			inj_ptr_button(&in, &t, inj_serial++, now,
				       button, 0);
			inj_ptr_frame(&in, &t);
		}
		inj_ptr_leave(&in, &t, inj_serial++, surf);
		inj_ptr_frame(&in, &t);
		inject(c, &in);
		return 1;
	}

	if (!strcmp(cmd, "up")) {
		if (!t.pointer) {
			snprintf(out, outlen, "err up needs a wl_pointer\n");
			return 1;
		}
		char *pos[3] = { NULL, NULL, NULL };
		int npos = 0;
		int pointer_id = 0, explicit_pointer = 0;
		char *arg;
		while ((arg = strtok_r(NULL, " \t\n", &save))) {
			if (!strcmp(arg, "--pointer") && !explicit_pointer) {
				char *value = strtok_r(NULL, " \t\n", &save);
				if (parse_pointer_id(value, &pointer_id) < 0) {
					snprintf(out, outlen, "err invalid pointer ID\n");
					return 1;
				}
				explicit_pointer = 1;
			} else if (npos < 3 && strcmp(arg, "--pointer")) {
				pos[npos++] = arg;
			} else {
				snprintf(out, outlen, "err invalid up options\n");
				return 1;
			}
		}

		bool was_held = ptr_is_held(c);
		if (!explicit_pointer && was_held)
			pointer_id = c->ptr_pointer_id;

		int x = c->ptr_has_pos ? c->ptr_x : 0;
		int y = c->ptr_has_pos ? c->ptr_y : 0;
		uint32_t button = c->ptr_nbtns > 0
			? c->ptr_btns[c->ptr_nbtns - 1]
			: (c->ptr_last_btn ? c->ptr_last_btn : 0x110u);
		int has_xy = 0;

		if (npos == 1) {
			if (parse_button(pos[0], &button) < 0) {
				snprintf(out, outlen, "err invalid button\n");
				return 1;
			}
		} else if (npos == 2) {
			if (parse_int(pos[0], &x) < 0 ||
			    parse_int(pos[1], &y) < 0) {
				snprintf(out, outlen, "err invalid coordinates\n");
				return 1;
			}
			has_xy = 1;
		} else if (npos == 3) {
			if (parse_int(pos[0], &x) < 0 ||
			    parse_int(pos[1], &y) < 0) {
				snprintf(out, outlen, "err invalid coordinates\n");
				return 1;
			}
			if (parse_button(pos[2], &button) < 0) {
				snprintf(out, outlen, "err invalid button\n");
				return 1;
			}
			has_xy = 1;
		}

		uint32_t prev_surf = was_held ? c->ptr_surf : 0;
		bool same_hold = was_held &&
			(!has_xy || c->ptr_root_surf == t.surface);
		int lx, ly;
		uint32_t surf;
		if (same_hold) {
			surf = c->ptr_surf;
			lx = x - c->ptr_surf_ox;
			ly = y - c->ptr_surf_oy;
		} else {
			surf = pick_surface(&t, x, y, &lx, &ly);
		}

		struct pointer_overlay *o = NULL;
		if (ctl_acquire_pointer(conns, c, pointer_id,
					explicit_pointer || (was_held && pointer_id != 0),
					&o, out, outlen) < 0)
			return 1;
		ctl_move_pointer_overlay(o, t.surface, x, y, surf, lx, ly);
		ctl_format_pointer_reply(c, o, out, outlen);

		c->ptr_x = x;
		c->ptr_y = y;
		c->ptr_has_pos = 1;
		ptr_btn_remove(c, button);
		bool do_leave = (!same_hold || c->ptr_nbtns == 0);
		if (do_leave) {
			c->ptr_surf = 0;
			c->ptr_surf_gen = 0;
			c->ptr_root_surf = 0;
			c->ptr_nbtns = 0;
		}

		if (same_hold) {
			if (c->is_xwayland && self) {
				uint64_t base = inj_base_ms(c);
				uint64_t seq = ++c->inj_seq;
				if (has_xy) {
					inj_ptr_motion(&in, &t, (uint32_t)base,
						       lx, ly);
					inj_ptr_frame(&in, &t);
				}
				inj_ptr_button(&in, &t, inj_serial++,
					       (uint32_t)base, button, 0);
				inj_ptr_frame(&in, &t);
				if (do_leave) {
					inj_schedule(c, &in, base, seq, 0,
						     NULL, NULL);
					in.len = 0;
					inj_ptr_leave(&in, &t, inj_serial++,
						      surf);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, base + 20, seq, 0,
						     self, out);
				} else {
					inj_schedule(c, &in, base, seq, 0,
						     self, out);
				}
				return 2;
			}
			if (has_xy) {
				inj_ptr_motion(&in, &t, now, lx, ly);
				inj_ptr_frame(&in, &t);
			}
			inj_ptr_button(&in, &t, inj_serial++, now, button, 0);
			inj_ptr_frame(&in, &t);
			if (do_leave) {
				inj_ptr_leave(&in, &t, inj_serial++, surf);
				inj_ptr_frame(&in, &t);
			}
			inject(c, &in);
			return 1;
		}

		/* Standalone up (no matching active hold) */
		if (c->is_xwayland && self) {
			uint64_t base = inj_base_ms(c);
			uint64_t seq = ++c->inj_seq;
			if (was_held && prev_surf) {
				inj_ptr_leave(&in, &t, inj_serial++, prev_surf);
				inj_ptr_frame(&in, &t);
			} else if (surf != t.surface) {
				inj_ptr_leave(&in, &t, inj_serial++, t.surface);
				inj_ptr_frame(&in, &t);
			}
			inj_ptr_enter(&in, &t, inj_serial++, surf, lx, ly);
			inj_ptr_frame(&in, &t);
			inj_schedule(c, &in, base, seq, surf, NULL, NULL);
			in.len = 0;
			inj_ptr_motion(&in, &t, (uint32_t)(base + 25), lx, ly);
			inj_ptr_frame(&in, &t);
			inj_ptr_button(&in, &t, inj_serial++,
				       (uint32_t)(base + 25), button, 0);
			inj_ptr_frame(&in, &t);
			inj_schedule(c, &in, base + 25, seq, 0, NULL, NULL);
			in.len = 0;
			inj_ptr_leave(&in, &t, inj_serial++, surf);
			inj_ptr_frame(&in, &t);
			inj_schedule(c, &in, base + 45, seq, 0, self, out);
			return 2;
		}
		if (was_held && prev_surf) {
			inj_ptr_leave(&in, &t, inj_serial++, prev_surf);
			inj_ptr_frame(&in, &t);
		} else if (surf != t.surface) {
			inj_ptr_leave(&in, &t, inj_serial++, t.surface);
			inj_ptr_frame(&in, &t);
		}
		inj_ptr_enter(&in, &t, inj_serial++, surf, lx, ly);
		inj_ptr_motion(&in, &t, now, lx, ly);
		inj_ptr_frame(&in, &t);
		inj_ptr_button(&in, &t, inj_serial++, now, button, 0);
		inj_ptr_frame(&in, &t);
		inj_ptr_leave(&in, &t, inj_serial++, surf);
		inj_ptr_frame(&in, &t);
		inject(c, &in);
		return 1;
	}

	if (!strcmp(cmd, "dnd")) {
		char *fxs = strtok_r(NULL, " \t\n", &save);
		char *fys = strtok_r(NULL, " \t\n", &save);
		char *txs = strtok_r(NULL, " \t\n", &save);
		char *tys = strtok_r(NULL, " \t\n", &save);
		char *bs = NULL, *arg;
		int pointer_id = 0, explicit_pointer = 0;
		while ((arg = strtok_r(NULL, " \t\n", &save))) {
			if (!strcmp(arg, "--pointer") && !explicit_pointer) {
				char *value = strtok_r(NULL, " \t\n", &save);
				if (parse_pointer_id(value, &pointer_id) < 0) {
					snprintf(out, outlen, "err invalid pointer ID\n");
					return 1;
				}
				explicit_pointer = 1;
			} else if (!bs && strcmp(arg, "--pointer")) {
				bs = arg;
			} else {
				snprintf(out, outlen, "err invalid dnd options\n");
				return 1;
			}
		}
		if (!fxs || !fys || !txs || !tys || !t.pointer) {
			snprintf(out, outlen,
				 "err dnd needs fromx fromy tox toy and a wl_pointer\n");
			return 1;
		}
		int fromx = 0, fromy = 0, tox = 0, toy = 0;
		if (parse_int(fxs, &fromx) < 0 || parse_int(fys, &fromy) < 0 ||
		    parse_int(txs, &tox) < 0 || parse_int(tys, &toy) < 0) {
			snprintf(out, outlen, "err invalid coordinates\n");
			return 1;
		}
		uint32_t button = 0x110; /* BTN_LEFT */
		if (bs && parse_button(bs, &button) < 0) {
			snprintf(out, outlen, "err invalid button\n");
			return 1;
		}

		int lx1, ly1, pw = 0;
		uint32_t surf = pick_surface_dims(&t, fromx, fromy,
						  &lx1, &ly1, &pw, NULL);
		int ox = fromx - lx1;
		int oy = fromy - ly1;
		int lx2 = tox - ox;
		int ly2 = toy - oy;

		struct pointer_overlay *o = NULL;
		if (ctl_acquire_pointer(conns, c, pointer_id, explicit_pointer,
					&o, out, outlen) < 0)
			return 1;
		/* Start the virtual cursor at the drag origin so it glides to
		 * the destination along the drag vector. */
		ctl_move_pointer_overlay(o, t.surface, fromx, fromy,
					 surf, lx1, ly1);
		o->x = lx1;
		o->y = ly1;
		o->vx = 0;
		o->vy = 0;
		ctl_move_pointer_overlay(o, t.surface, tox, toy,
					 surf, lx2, ly2);
		ctl_format_pointer_reply(c, o, out, outlen);

		c->ptr_x = tox;
		c->ptr_y = toy;
		c->ptr_has_pos = 1;
		c->ptr_last_btn = button;

		double dist = hypot((double)(lx2 - lx1), (double)(ly2 - ly1));
		int steps = 1;
		if (lx1 != lx2 || ly1 != ly2) {
			int max_steps = (int)ceil(dist);
			if (max_steps < 1)
				max_steps = 1;
			steps = (int)(dist / 12.0);
			if (steps < 5)
				steps = 5;
			if (steps > 20)
				steps = 20;
			if (steps > max_steps)
				steps = max_steps;
		}

		if (self) {
			uint64_t base = inj_base_ms(c);
			uint64_t seq = ++c->inj_seq;
			int is_popup = (surf != t.surface);
			uint32_t prev_left = ptr_release_held_into(
				c, &in, &t, (uint32_t)base);
			if (is_popup && prev_left != t.surface) {
				inj_ptr_leave(&in, &t, inj_serial++, t.surface);
				inj_ptr_frame(&in, &t);
			}
			inj_ptr_enter(&in, &t, inj_serial++, surf, lx1, ly1);
			if (!c->is_xwayland)
				inj_ptr_motion(&in, &t, (uint32_t)base,
					       lx1, ly1);
			inj_ptr_frame(&in, &t);
			inj_schedule(c, &in, base, seq, surf, NULL, NULL);
			in.len = 0;

			uint64_t t_down;
			if (c->is_xwayland) {
				if (is_popup) {
					int pre_x = lx1 > 0 ? lx1 - 1
						: (pw > 1 ? lx1 + 1 : lx1);
					inj_ptr_motion(&in, &t,
						       (uint32_t)(base + 15),
						       pre_x, ly1);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, base + 15, seq,
						     surf, NULL, NULL);
					in.len = 0;
					inj_ptr_motion(&in, &t,
						       (uint32_t)(base + 30),
						       lx1, ly1);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, base + 30, seq,
						     surf, NULL, NULL);
					in.len = 0;
					t_down = base + 45;
					inj_ptr_button(&in, &t, inj_serial++,
						       (uint32_t)t_down,
						       button, 1);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, t_down, seq, surf,
						     NULL, NULL);
					in.len = 0;
				} else {
					t_down = base + 25;
					inj_ptr_motion(&in, &t,
						       (uint32_t)t_down,
						       lx1, ly1);
					inj_ptr_frame(&in, &t);
					inj_ptr_button(&in, &t, inj_serial++,
						       (uint32_t)t_down,
						       button, 1);
					inj_ptr_frame(&in, &t);
					inj_schedule(c, &in, t_down, seq, surf,
						     NULL, NULL);
					in.len = 0;
				}
			} else {
				t_down = base + 15;
				inj_ptr_button(&in, &t, inj_serial++,
					       (uint32_t)t_down, button, 1);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, t_down, seq, surf,
					     NULL, NULL);
				in.len = 0;
			}

			/* After button DOWN, gate_surf=0 so button UP is never
			 * dropped if a popup disappears mid-drag. */
			uint64_t t_cur = t_down + 15;
			for (int k = 1; k <= steps; k++) {
				int mx = lx1 + (int)lround(
					(double)(lx2 - lx1) * k / steps);
				int my = ly1 + (int)lround(
					(double)(ly2 - ly1) * k / steps);
				inj_ptr_motion(&in, &t, (uint32_t)t_cur,
					       mx, my);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, t_cur, seq, 0, NULL, NULL);
				in.len = 0;
				t_cur += 12;
			}

			uint64_t t_up = t_cur + 15;
			inj_ptr_button(&in, &t, inj_serial++, (uint32_t)t_up,
				       button, 0);
			inj_ptr_frame(&in, &t);
			inj_schedule(c, &in, t_up, seq, 0, NULL, NULL);
			in.len = 0;

			uint64_t t_leave = t_up + 20;
			inj_ptr_leave(&in, &t, inj_serial++, surf);
			inj_ptr_frame(&in, &t);
			inj_schedule(c, &in, t_leave, seq, 0, self, out);
			return 2;
		}

		uint32_t prev_left = ptr_release_held_into(c, &in, &t, now);
		if (surf != t.surface && prev_left != t.surface) {
			inj_ptr_leave(&in, &t, inj_serial++, t.surface);
			inj_ptr_frame(&in, &t);
		}
		inj_ptr_enter(&in, &t, inj_serial++, surf, lx1, ly1);
		inj_ptr_motion(&in, &t, now, lx1, ly1);
		inj_ptr_frame(&in, &t);
		inj_ptr_button(&in, &t, inj_serial++, now + 15, button, 1);
		inj_ptr_frame(&in, &t);
		uint32_t mt = now + 30;
		for (int k = 1; k <= steps; k++) {
			int mx = lx1 + (int)lround(
				(double)(lx2 - lx1) * k / steps);
			int my = ly1 + (int)lround(
				(double)(ly2 - ly1) * k / steps);
			inj_ptr_motion(&in, &t, mt, mx, my);
			inj_ptr_frame(&in, &t);
			mt += 12;
		}
		inj_ptr_button(&in, &t, inj_serial++, mt + 15, button, 0);
		inj_ptr_frame(&in, &t);
		inj_ptr_leave(&in, &t, inj_serial++, surf);
		inj_ptr_frame(&in, &t);
		inject(c, &in);
		return 1;
	}

	if (!strcmp(cmd, "scroll")) {
		char *xs = strtok_r(NULL, " \t\n", &save);
		char *ys = strtok_r(NULL, " \t\n", &save);
		char *dxs = strtok_r(NULL, " \t\n", &save);
		char *dys = strtok_r(NULL, " \t\n", &save);
		if (!xs || !ys || !dxs || !dys || !t.pointer) {
			snprintf(out, outlen,
				 "err scroll needs x y dx dy and a wl_pointer\n");
			return 1;
		}
		int x = atoi(xs), y = atoi(ys);
		int dx = atoi(dxs), dy = atoi(dys);
		bool held_here = ptr_is_held(c) && c->ptr_root_surf == t.surface;
		int lx, ly;
		uint32_t surf = held_here
			? (lx = x - c->ptr_surf_ox, ly = y - c->ptr_surf_oy, c->ptr_surf)
			: pick_surface(&t, x, y, &lx, &ly);
		if (held_here) {
			if (c->is_xwayland && self) {
				uint64_t base = inj_base_ms(c);
				uint64_t seq = ++c->inj_seq;
				inj_ptr_motion(&in, &t, (uint32_t)base, lx, ly);
				if (dx)
					inj_ptr_axis(&in, &t, (uint32_t)base,
						     1, dx);
				if (dy)
					inj_ptr_axis(&in, &t, (uint32_t)base,
						     0, dy);
				inj_ptr_frame(&in, &t);
				inj_schedule(c, &in, base, seq, 0, self, "ok\n");
				return 2;
			}
			inj_ptr_motion(&in, &t, now, lx, ly);
			if (dx)
				inj_ptr_axis(&in, &t, now, 1, dx);
			if (dy)
				inj_ptr_axis(&in, &t, now, 0, dy);
			inj_ptr_frame(&in, &t);
			inject(c, &in);
			snprintf(out, outlen, "ok\n");
			return 1;
		}
		if (c->is_xwayland && self) {
			uint64_t base = inj_base_ms(c);
			uint64_t seq = ++c->inj_seq;
			if (surf != t.surface) {
				inj_ptr_leave(&in, &t, inj_serial++, t.surface);
				inj_ptr_frame(&in, &t);
			}
			inj_ptr_enter(&in, &t, inj_serial++, surf, lx, ly);
			inj_ptr_frame(&in, &t);
			inj_schedule(c, &in, base, seq, surf, NULL, NULL);
			in.len = 0;
			uint32_t st = (uint32_t)(base + 25);
			if (dx)
				inj_ptr_axis(&in, &t, st, 1, dx);
			if (dy)
				inj_ptr_axis(&in, &t, st, 0, dy);
			inj_ptr_frame(&in, &t);
			inj_schedule(c, &in, base + 25, seq, surf, NULL, NULL);
			in.len = 0;
			inj_ptr_leave(&in, &t, inj_serial++, surf);
			inj_ptr_frame(&in, &t);
			inj_schedule(c, &in, base + 45, seq, 0, self, "ok\n");
			return 2;
		}
		if (surf != t.surface) {
			inj_ptr_leave(&in, &t, inj_serial++, t.surface);
			inj_ptr_frame(&in, &t);
		}
		inj_ptr_enter(&in, &t, inj_serial++, surf, lx, ly);
		inj_ptr_frame(&in, &t);
		if (dx)
			inj_ptr_axis(&in, &t, now, 1, dx);
		if (dy)
			inj_ptr_axis(&in, &t, now, 0, dy);
		inj_ptr_frame(&in, &t);
		inj_ptr_leave(&in, &t, inj_serial++, surf);
		inj_ptr_frame(&in, &t);
		inject(c, &in);
		snprintf(out, outlen, "ok\n");
		return 1;
	}

	if (!strcmp(cmd, "shot")) {
		char *path = strtok_r(NULL, " \t\n", &save);
		if (!path) {
			snprintf(out, outlen,
				 "err usage: shot <sel> <path>\n");
			return 1;
		}
		int sw = 0, sh = 0;
		if (dump_shot_surface(c->ds, t.surface, path, &sw, &sh))
			snprintf(out, outlen, "err shot: %s\n",
				 strerror(errno));
		else
			snprintf(out, outlen, "ok %dx%d\n", sw, sh);
		return 1;
	}

	snprintf(out, outlen, "err unknown command '%s'\n", cmd);
	return 1;
}

static void ctl_read_frame(struct conn *conns, struct conn *c)
{
	if (c->rpc_dispatched) {
		unsigned char extra;
		ssize_t n = recv(c->cfd, &extra, 1, 0);
		if (!n)
			c->c_eof = true;
		else if (n > 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK))
			c->dead = true;
		return;
	}

	while (!c->rpc_body || c->rpc_body_read < c->rpc_len) {
		bool header = !c->rpc_body;
		unsigned char *buf = header ? c->rpc_header : c->rpc_body;
		size_t *read_count = header ? &c->rpc_header_read : &c->rpc_body_read;
		size_t size = header ? sizeof(c->rpc_header) : c->rpc_len;
		ssize_t n = recv(c->cfd, buf + *read_count, size - *read_count, 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			if (!n || (errno != EAGAIN && errno != EWOULDBLOCK))
				c->dead = true;
			return;
		}
		*read_count += (size_t)n;
		if (header && *read_count == size) {
			c->rpc_len = ctl_frame_length(c->rpc_header);
			if (!c->rpc_len || c->rpc_len > RPC_FRAME_LIMIT) {
				c->dead = true;
				return;
			}
			c->rpc_body = malloc(c->rpc_len);
			if (!c->rpc_body)
				die("malloc");
		}
	}

	c->rpc_dispatched = true;
	char command[8192] = "", output[8192] = "";
	unsigned char frame[RPC_FRAME_LIMIT + 4];
	size_t len = wayluse_rpc_decode(c->rpc_body, c->rpc_len,
				       command, sizeof(command), frame, sizeof(frame));
	if (len || !*command) {
		ctl_queue_frame(c, frame, len);
		return;
	}
	int status = ctl_screen(c, command, output, sizeof(output));
	if (!status)
		status = ctl_process_ex(conns, c, command, output, sizeof(output));
	if (status == 1)
		ctl_reply(c, output);
}

static void __attribute__((unused)) ctl_process(struct conn *conns, char *line,
						char *out, size_t outlen)
{
	ctl_process_ex(conns, NULL, line, out, outlen);
}

static void daemon_usage(FILE *f)
{
	fprintf(f,
		"usage: wayluse daemon [-n name] [-u upstream] [-X auto|off|:N] [-D auto|off] [-v] [-q] [-- command [args...]]\n"
		"       wayluse daemon -x DISPLAY [-u :upstream] [-v] [-q] [-- command [args...]]\n"
		"\n"
		"Run the transparent Wayland socket proxy daemon in the foreground.\n"
		"\n"
		"  -n NAME   socket name to create        (default: wayluse)\n"
		"  -u NAME   upstream display to proxy to\n"
		"            (default: $WAYLAND_DISPLAY, or autodetect)\n"
		"  -X MODE   managed X11 display via on-demand xwayland-satellite:\n"
		"            auto (default), off, or :N (0-99)\n"
		"  -D MODE   D-Bus FileChooser portal proxy: auto (default) or off\n"
		"  -x N      raw X11 mode: create display :N proxying $DISPLAY\n"
		"            (protocol dump only)\n"
		"  -q        quiet: relay only, no protocol dump\n"
		"  -v        verbose logging to stderr\n"
		"  -h        this help\n"
		"\n"
		"Examples:\n"
		"  wayluse daemon &\n"
		"  wayluse launch -- foot\n"
		"  wayluse launch -- xterm\n"
		"  wayluse daemon -x 66 &\n");
}

static int daemon_main(int argc, char **argv, const char *default_name)
{
	const char *name = (default_name && *default_name) ? default_name : "wayluse";
	const char *upstream = NULL;
	int x_display = -1;
	enum { XWS_AUTO = 0, XWS_OFF = 1, XWS_EXPLICIT = 2 };
	enum { DBUS_AUTO = 0, DBUS_OFF = 1 };
	int xws_mode = XWS_AUTO;
	int xws_req_disp = -1;
	int dbus_mode = DBUS_AUTO;

	optind = 1;
	int opt;
	while ((opt = getopt(argc, argv, "+n:u:x:X:D:vqh")) != -1) {
		switch (opt) {
		case 'n': name = optarg; break;
		case 'u': upstream = optarg; break;
		case 'x': x_display = atoi(optarg); break;
		case 'X':
			if (!strcmp(optarg, "off") || !strcmp(optarg, "none")) {
				xws_mode = XWS_OFF;
			} else if (!strcmp(optarg, "auto")) {
				xws_mode = XWS_AUTO;
			} else {
				const char *d = optarg;
				if (*d == ':')
					d++;
				char *end = NULL;
				long v = strtol(d, &end, 10);
				if (!*d || *end || v < 0 || v > 99) {
					fprintf(stderr,
						"wayluse: bad value '%s' for -X (use auto, off, or :N)\n",
						optarg);
					return 2;
				}
				xws_mode = XWS_EXPLICIT;
				xws_req_disp = (int)v;
			}
			break;
		case 'D':
			if (!strcmp(optarg, "off")) {
				dbus_mode = DBUS_OFF;
			} else if (strcmp(optarg, "auto")) {
				fprintf(stderr,
					"wayluse: bad value '%s' for -D (use auto or off)\n",
					optarg);
				return 2;
			}
			break;
		case 'v': verbose = 1; break;
		case 'q': dump_enabled = 0; break;
		case 'h': daemon_usage(stdout); return 0;
		default: daemon_usage(stderr); return 2;
		}
	}
	if (x_display < -1 || x_display > 99) {
		fprintf(stderr, "wayluse: bad display number for -x\n");
		return 2;
	}
	char **cmd = argv + optind;

	setvbuf(stdout, NULL, _IOLBF, 0);

	const char *runtime = getenv("XDG_RUNTIME_DIR");
	char sock_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	char up_path[sizeof(((struct sockaddr_un *)0)->sun_path)];

	if (x_display >= 0) {
		snprintf(sock_path, sizeof(sock_path),
			 "/tmp/.X11-unix/X%d", x_display);
		if (!upstream)
			upstream = getenv("DISPLAY");
		if (!upstream || !*upstream)
			upstream = ":0";
		if (upstream[0] == '/') {
			snprintf(up_path, sizeof(up_path), "%s", upstream);
		} else {
			const char *d = upstream;
			if (*d == ':')
				d++;
			snprintf(up_path, sizeof(up_path),
				 "/tmp/.X11-unix/X%d", atoi(d));
		}
	} else {
		if (!runtime || !*runtime) {
			fprintf(stderr, "wayluse: XDG_RUNTIME_DIR is not set\n");
			return 1;
		}
		if (xws_mode == XWS_EXPLICIT && !xws_binary_available()) {
			fprintf(stderr,
				"wayluse: -X requested but 'xwayland-satellite' was not found in PATH\n");
			return 1;
		}
		if (!upstream)
			upstream = getenv("WAYLAND_DISPLAY");
		if (upstream && !*upstream)
			upstream = NULL;

		int rl = snprintf(sock_path, sizeof(sock_path),
				  name[0] == '/' ? "%s" : "%s/%s",
				  name[0] == '/' ? name : runtime,
				  name[0] == '/' ? NULL : name);
		wayland_upstream[0] = 0;
		int ul = upstream
			? (upstream[0] == '/'
			   ? snprintf(wayland_upstream, sizeof(wayland_upstream), "%s", upstream)
			   : snprintf(wayland_upstream, sizeof(wayland_upstream), "%s/%s",
				      runtime, upstream))
			: 0;
		if (rl < 0 || (size_t)rl >= sizeof(sock_path) ||
		    ul < 0 || (size_t)ul >= sizeof(wayland_upstream)) {
			fprintf(stderr, "wayluse: socket path too long\n");
			return 1;
		}
		wayland_runtime = runtime;
		snprintf(wayland_listener, sizeof(wayland_listener), "%s", sock_path);
		snprintf(wayland_name_str, sizeof(wayland_name_str), "%s", name);
	}

	char *lock_path = NULL;
	int lock_fd = -1;
	char ctl_path[sizeof(sock_path)] = "";
	int ctl_lidx = -1;
	int listen_fds[3];
	int nlisten = 0;

	if (x_display >= 0) {
		/* Linux X clients try the abstract socket first, then the
		 * filesystem one; provide both. No .lock convention here. */
		int afd = listen_unix(sock_path, true);
		if (afd < 0) {
			fprintf(stderr,
				"wayluse: X display :%d is in use or unbindable: %s\n",
				x_display, strerror(errno));
			return 1;
		}
		listen_fds[nlisten++] = afd;
		int ffd = listen_unix(sock_path, false);
		if (ffd < 0)
			die("bind");
		listen_fds[nlisten++] = ffd;
	} else {
		/* Lock file reserves the display name, like libwayland-server. */
		size_t llen = strlen(sock_path) + 6;
		lock_path = malloc(llen);
		if (!lock_path)
			die("malloc");
		snprintf(lock_path, llen, "%s.lock", sock_path);

		lock_fd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
		if (lock_fd < 0)
			die("cannot create lock file");
		if (flock(lock_fd, LOCK_EX | LOCK_NB) < 0) {
			if (errno == EWOULDBLOCK)
				fprintf(stderr, "wayluse: display name '%s' is already in use\n",
					name);
			else
				perror("wayluse: flock");
			return 1;
		}

		int lfd = listen_unix(sock_path, false);
		if (lfd < 0)
			die("bind");
		listen_fds[nlisten++] = lfd;

		/* Control socket: injects forged input events into
		 * proxied connections. */
		const char *ctl_override = getenv("WAYLUSE_INTERNAL_CTL_SOCK");
		if (ctl_override && *ctl_override) {
			if (snprintf(ctl_path, sizeof(ctl_path), "%s",
				     ctl_override) >= (int)sizeof(ctl_path)) {
				fprintf(stderr, "wayluse: control socket path too long\n");
				return 1;
			}
		} else {
			snprintf(ctl_path, sizeof(ctl_path), "%s.ctl", sock_path);
		}
		int cfd = listen_unix(ctl_path, false);
		if (cfd < 0)
			die("bind ctl");
		ctl_lidx = nlisten;
		listen_fds[nlisten++] = cfd;

		if (xws_mode == XWS_EXPLICIT) {
			if (xws_setup_listen(xws_req_disp) < 0) {
				fprintf(stderr,
					"wayluse: X display :%d is in use or unbindable: %s\n",
					xws_req_disp, strerror(errno));
				for (int l = 0; l < nlisten; l++)
					close(listen_fds[l]);
				close(lock_fd);
				unlink(sock_path);
				unlink(ctl_path);
				unlink(lock_path);
				free(lock_path);
				return 1;
			}
		} else if (xws_mode == XWS_AUTO && xws_binary_available()) {
			if (xws_setup_listen(-1) < 0 && verbose) {
				fprintf(stderr,
					"wayluse: could not allocate X11 display: %s\n",
					strerror(errno));
			}
		}
	}

	if (x_display < 0 && dbus_mode != DBUS_OFF) {
		const char *up_dbus = getenv("DBUS_SESSION_BUS_ADDRESS");
		char dbus_fallback[sizeof(sock_path) + 16];
		if (!up_dbus || !*up_dbus) {
			snprintf(dbus_fallback, sizeof(dbus_fallback),
				 "%s/bus", runtime);
			if (access(dbus_fallback, F_OK) == 0) {
				snprintf(dbus_fallback, sizeof(dbus_fallback),
					 "unix:path=%s/bus", runtime);
				up_dbus = dbus_fallback;
			}
		}
		char dbus_sock_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
		int dl = snprintf(dbus_sock_path, sizeof(dbus_sock_path),
				  "%s.dbus", sock_path);
		if (up_dbus && *up_dbus && dl > 0 &&
		    (size_t)dl < sizeof(dbus_sock_path)) {
			dbus_conn = dbus_proxy_new(dbus_sock_path, up_dbus,
						   wayland_name_str, verbose);
		}
	}

	if (x_display >= 0) {
		fprintf(stderr, "wayluse: listening on %s (X :%d)\n",
			sock_path, x_display);
		fprintf(stderr, "wayluse: proxying to %s\n", up_path);
		fprintf(stderr,
			"wayluse: run clients with: DISPLAY=:%d <command>\n",
			x_display);
	} else {
		fprintf(stderr, "wayluse: listening on %s\n", sock_path);
		const char *error = resolve_wayland_upstream(up_path, sizeof(up_path));
		if (error)
			fprintf(stderr, "wayluse: %s\n", error);
		else
			fprintf(stderr, "wayluse: proxying to %s%s\n", up_path,
				*wayland_upstream ? "" : " (automatic; checked again on connection)");
		fprintf(stderr, "wayluse: control socket: %s\n", ctl_path);
		if (dbus_conn)
			fprintf(stderr, "wayluse: D-Bus proxy: %s\n",
				dbus_proxy_address(dbus_conn));
		if (xws_display >= 0) {
			fprintf(stderr,
				"wayluse: X11 display: :%d (on-demand via xwayland-satellite)\n",
				xws_display);
			fprintf(stderr,
				"wayluse: run clients with: WAYLAND_DISPLAY=%s DISPLAY=:%d <command>\n",
				name, xws_display);
		} else {
			fprintf(stderr,
				"wayluse: run clients with: WAYLAND_DISPLAY=%s <command>\n",
				name);
		}
	}

	struct sigaction sa = { .sa_handler = on_signal };
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGQUIT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	struct sigaction sc = { .sa_handler = on_sigchld };
	sigemptyset(&sc.sa_mask);
	sigaction(SIGCHLD, &sc, NULL);

	pid_t child = -1;
	bool cmd_exited = false;
	int cmd_status = 0;
	if (*cmd) {
		child = fork();
		if (child == 0) {
			if (x_display >= 0) {
				char disp[16];
				snprintf(disp, sizeof(disp), ":%d", x_display);
				setenv("DISPLAY", disp, 1);
			} else {
				setenv("WAYLAND_DISPLAY", name, 1);
				if (xws_display >= 0) {
					char disp[16];
					snprintf(disp, sizeof(disp), ":%d",
						 xws_display);
					setenv("DISPLAY", disp, 1);
					unsetenv("XAUTHORITY");
				}
				if (x_display < 0 && dbus_conn)
					setenv("DBUS_SESSION_BUS_ADDRESS",
					       dbus_proxy_address(dbus_conn), 1);
			}
			execvp(cmd[0], cmd);
			fprintf(stderr, "wayluse: execvp %s: %s\n",
				cmd[0], strerror(errno));
			_exit(127);
		}
		if (child < 0)
			perror("wayluse: fork");
	}

	struct conn *conns = NULL;
	int next_id = 0;
	while (!stop_flag && !cmd_exited) {
		if (child_flag) {
			child_flag = 0;
			int st = 0;
			pid_t p;
			while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
				if (dbus_conn)
					dbus_proxy_reap_pid(dbus_conn, p);
				if (child > 0 && p == child) {
					cmd_exited = true;
					cmd_status = st;
				} else if (xws_pid > 0 && p == xws_pid) {
					if (verbose)
						fprintf(stderr,
							"wayluse: xwayland-satellite (pid %d) exited\n",
							(int)p);
					xws_pid = -1;
					xws_running = false;
				}
			}
			if (cmd_exited)
				break;
		}

		int animate_timeout = -1, active_pointers = 0;
		for (struct conn *c = conns; c; c = c->next)
			if (!c->is_ctl && c->ds)
				for (int i = 0; i < POINTER_LIMIT; i++)
					active_pointers += c->overlays[i].target_set != 0;
		for (struct conn *c = conns; c; c = c->next) {
			if (!c->is_ctl && c->ds) {
				if (c->guard_move) {
					int moved = guard_move_progress(c);
					if (moved < 0) { c->dead = true; continue; }
					if (!moved) continue;
					if (c->guard_move || c->guard_rebind || c->guard_surface) continue;
				}
				if (c->guard_surface) {
					int done = guard_surface_progress(c);
					if (done < 0) { c->dead = true; continue; }
					if (!done) continue;
					if (c->guard_move || c->guard_rebind || c->guard_surface) continue;
				}
				if (c->guard_rebind) {
					struct wayland_events *e = &c->events;
					if (e->guarded_live[3] || e->guarded_live[0]) continue;
					size_t i = (size_t)c->guard_rebind - 1;
					e->ids[3] = e->ids[i];
					e->guarded_live[3] = 1; e->id_released[3] = 0;
					e->ids[i] = 0; e->guarded_live[i] = 0;
					c->guard_rebind = 0;
					if (guarded_request_feed(c, NULL, 0, NULL, 0) < 0) {
						c->dead = true;
						continue;
					}
					if (c->guard_rebind || c->guard_move || c->guard_surface) continue;
				}
				if (c->guard_teardown) {
					if (!overlay_guard_teardown(c)) continue;
					c->early_fds = 0;
					if (guarded_request_feed(c, NULL, 0, NULL, 0) < 0) {
						c->dead = true;
						continue;
					}
				}
				if (c->guard_rebind || c->guard_move || c->guard_surface) { animate_timeout = 0; continue; }
				if (guard_prepare(c) < 0) { c->guard_teardown = 1; animate_timeout = 0; continue; }
				early_barrier_finish(c);
				if (c->guard_teardown || c->guard_rebind || c->guard_move || c->guard_surface) { animate_timeout = 0; continue; }
				if (c->guard_prepared && c->early_fds && !c->early_barrier) {
					c->early_fds = 0;
					if (guarded_request_feed(c, NULL, 0, NULL, 0) < 0) {
						c->dead = true;
						continue;
					}
				}
				if (c->guard_teardown || c->guard_rebind || c->guard_move || c->guard_surface) { animate_timeout = 0; continue; }
				for (int i = 0; i < POINTER_LIMIT; i++) {
					struct pointer_overlay *o = &c->overlays[i];
					if (o->target_set && o->active_count != active_pointers) {
						o->active_count = active_pointers;
						o->dirty = 1;
					}
					overlay_update(c, o);
					if (o->ready && o->moving)
						animate_timeout = 16;
				}
			}
		}
		inj_flush_due(conns, &animate_timeout);
		reap_dead_conns(&conns);
		int shot_ms = shot_timeout_ms(shot_conn);
		if (shot_ms >= 0 &&
		    (animate_timeout < 0 || shot_ms < animate_timeout))
			animate_timeout = shot_ms;

		size_t nconn = 0;
		for (struct conn *c = conns; c; c = c->next)
			nconn++;

		size_t extra_poll_fds = 4;
		int ndbus = dbus_conn ? dbus_proxy_poll_count(dbus_conn) : 0;
		struct pollfd *pfds = malloc((nlisten + 2 * nconn + extra_poll_fds + (size_t)ndbus) * sizeof(*pfds));
		struct conn **carr = malloc((nconn ? nconn : 1) * sizeof(*carr));
		if (!pfds || !carr)
			die("malloc");

		for (int l = 0; l < nlisten; l++) {
			pfds[l].fd = listen_fds[l];
			pfds[l].events = POLLIN;
			pfds[l].revents = 0;
		}

		size_t i = 0;
		for (struct conn *c = conns; c; c = c->next, i++) {
			struct pollfd *pc = &pfds[nlisten + 2 * i];
			struct pollfd *pu = &pfds[nlisten + 2 * i + 1];
			carr[i] = c;
			pc->fd = c->cfd;
			pu->fd = c->ufd;
			pc->events = pu->events = 0;
			pc->revents = pu->revents = 0;
			if (!c->c_eof && !c->bootstrap_active && !c->guard_teardown && !c->guard_rebind && !c->guard_move &&
			    !c->guard_surface && !c->early_barrier && c->to_up.bytes < MAX_QUEUE_BYTES)
				pc->events |= POLLIN;
			if (c->to_cl.head)
				pc->events |= POLLOUT;
			if (!c->u_eof && c->to_cl.bytes < MAX_QUEUE_BYTES)
				pu->events |= POLLIN;
			if (c->to_up.head)
				pu->events |= POLLOUT;
		}
		size_t shot_i = nlisten + 2 * nconn;
		pfds[shot_i].fd = shot_fd(shot_conn);
		pfds[shot_i].events = shot_conn ? POLLIN : 0;
		pfds[shot_i].revents = 0;
		size_t focus_i = shot_i + 1;
		pfds[focus_i].fd = focus_fd(focus_conn);
		pfds[focus_i].events = focus_conn ? POLLIN : 0;
		pfds[focus_i].revents = 0;
		size_t xws_i = focus_i + 1;
		int watch_xws = (xws_display >= 0 && !xws_running &&
				 xws_listen_fds[0] >= 0 && xws_listen_fds[1] >= 0);
		for (int k = 0; k < 2; k++) {
			pfds[xws_i + (size_t)k].fd = watch_xws ? xws_listen_fds[k] : -1;
			pfds[xws_i + (size_t)k].events = watch_xws ? POLLIN : 0;
			pfds[xws_i + (size_t)k].revents = 0;
		}
		size_t dbus_i = xws_i + 2;
		int dbus_filled = 0;
		if (dbus_conn && ndbus > 0) {
			dbus_filled = dbus_proxy_poll_fill(dbus_conn,
							 &pfds[dbus_i],
							 ndbus, &animate_timeout);
			if (dbus_filled < 0)
				dbus_filled = 0;
		}

		int r = poll(pfds, nlisten + 2 * nconn + extra_poll_fds + (size_t)dbus_filled,
			     animate_timeout);
		if (r < 0) {
			free(pfds);
			free(carr);
			if (errno == EINTR)
				continue;
			perror("wayluse: poll");
			break;
		}

		if (watch_xws &&
		    ((pfds[xws_i].revents & POLLIN) ||
		     (pfds[xws_i + 1].revents & POLLIN))) {
			xws_spawn();
		}

		bool lerr = false;
		for (int l = 0; l < nlisten; l++) {
			if (pfds[l].revents & (POLLERR | POLLNVAL)) {
				fprintf(stderr, "wayluse: listen socket error\n");
				lerr = true;
				break;
			}
			if (!(pfds[l].revents & POLLIN))
				continue;
			for (;;) {
				int cfd = accept4(listen_fds[l], NULL, NULL,
						  SOCK_CLOEXEC | SOCK_NONBLOCK);
				if (cfd < 0)
					break;
				if (l == ctl_lidx) {
					struct conn *c = calloc(1, sizeof(*c));
					if (!c)
						die("malloc");
					c->cfd = cfd;
					c->ufd = -1;
					c->is_ctl = true;
					c->next = conns;
					conns = c;
					continue;
				}
				const char *error = x_display < 0
					? resolve_wayland_upstream(up_path, sizeof(up_path))
					: NULL;
				if (error) {
					if (verbose)
						fprintf(stderr, "wayluse: %s\n", error);
					close(cfd);
					continue;
				}
				int ufd = connect_upstream(up_path);
				if (ufd < 0) {
					if (verbose)
						fprintf(stderr,
							"wayluse: upstream connect failed: %s\n",
							strerror(errno));
					close(cfd);
					continue;
				}
				struct conn *c = calloc(1, sizeof(*c));
				if (!c)
					die("malloc");
				c->cfd = cfd;
				c->ufd = ufd;
				c->id = ++next_id;
				{
					struct ucred cred;
					socklen_t cred_len = sizeof(cred);
					if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0)
						c->peer_pid = cred.pid;
				}
				if (x_display >= 0) {
					if (dump_enabled)
						c->xs = x11_new(c->id);
				} else {
					/* ds also tracks pointer/keyboard/
					 * toplevel ids for ctl injection */
					c->is_xwayland = is_xwayland_peer(cfd);
					c->ds = dump_new(c->id, !dump_enabled);
					c->bootstrap_active = 1;
					for (;;) {
						struct chunk *part = calloc(1, sizeof(*part));
						if (!part) die("malloc");
						part->len = wayland_bootstrap_requests(&c->bootstrap, part->data, sizeof(part->data));
						if (!part->len) { free(part); break; }
						queue_push(&c->to_up, part);
					}
				}
				c->next = conns;
				conns = c;
				if (verbose)
					fprintf(stderr,
						"wayluse: client %d connected%s\n",
						c->id,
						c->is_xwayland ? " (xwayland)" : "");
			}
		}
		if (lerr) {
			free(pfds);
			free(carr);
			break;
		}

		for (i = 0; i < nconn; i++) {
			struct conn *c = carr[i];
			short rc = pfds[nlisten + 2 * i].revents;
			short ru = pfds[nlisten + 2 * i + 1].revents;

			if (c->is_ctl) {
				if (rc & (POLLHUP | POLLERR | POLLNVAL)) {
					c->dead = true;
					continue;
				}
				if ((rc & POLLIN) && !c->rpc_replied)
					ctl_read_frame(conns, c);
				if (!c->dead && (rc & POLLOUT) &&
				    pump_write(c->cfd, &c->to_cl, &c->bytes_down) < 0)
					c->dead = true;
				if (c->rpc_replied && !c->to_cl.head)
					c->dead = true;
				continue;
			}

			if (rc & (POLLERR | POLLNVAL) ||
			    ru & (POLLERR | POLLNVAL)) {
				c->dead = true;
				continue;
			}
			if ((rc & POLLOUT) &&
			    pump_write(c->cfd, &c->to_cl, &c->bytes_down) < 0) {
				c->dead = true;
				continue;
			}
			if ((ru & POLLOUT) &&
			    pump_write(c->ufd, &c->to_up, &c->bytes_up) < 0) {
				c->dead = true;
				continue;
			}
			if (!c->bootstrap_active && !c->guard_teardown && !c->guard_rebind && !c->guard_move && !c->guard_surface &&
			    !c->early_barrier && (rc & (POLLIN | POLLHUP))) {
				int pr = pump_read(c->cfd, &c->to_up,
						   c, DUMP_REQ);
				if (pr == 0)
					c->c_eof = true;
				else if (pr < 0) {
					c->dead = true;
					continue;
				}
			}
			if (ru & (POLLIN | POLLHUP)) {
				int pr = pump_read(c->ufd, &c->to_cl,
						   c, DUMP_EV);
				if (pr == 0)
					c->u_eof = true;
				else if (pr < 0) {
					c->dead = true;
					continue;
				}
			}

			if (c->c_eof && !c->up_shut && c->to_up.bytes == 0) {
				shutdown(c->ufd, SHUT_WR);
				c->up_shut = true;
			}
			if (c->u_eof && !c->cl_shut && c->to_cl.bytes == 0) {
				shutdown(c->cfd, SHUT_WR);
				c->cl_shut = true;
			}
			if (c->c_eof && c->u_eof &&
			    c->to_up.bytes == 0 && c->to_cl.bytes == 0)
				c->dead = true;
		}

		if (shot_conn &&
		    shot_pump(shot_conn, pfds[shot_i].revents) < 0) {
			if (verbose)
				fprintf(stderr,
					"wayluse: capture connection lost\n");
			shot_free(shot_conn);
			shot_conn = NULL;
		}
		if (focus_conn &&
		    focus_pump(focus_conn, pfds[focus_i].revents) < 0) {
			if (verbose)
				fprintf(stderr,
					"wayluse: focus connection lost\n");
			focus_free(focus_conn);
			focus_conn = NULL;
		}
		if (dbus_filled > 0)
			dbus_proxy_poll_dispatch(dbus_conn, &pfds[dbus_i],
						 dbus_filled);

		reap_dead_conns(&conns);

		free(pfds);
		free(carr);
	}

	while (conns) {
		struct conn *next = conns->next;
		if (conns->is_ctl)
			detach_ctl_waiter(next, conns);
		conn_free(conns);
		conns = next;
	}
	shot_free(shot_conn);
	focus_free(focus_conn);
	xws_shutdown();
	dbus_proxy_free(dbus_conn);
	dbus_conn = NULL;

	int code = 0;
	if (child > 0) {
		if (!cmd_exited) {
			int st = 0;
			pid_t p = waitpid(child, &st, WNOHANG);
			if (p == child) {
				cmd_exited = true;
				cmd_status = st;
			} else if (p == 0 && stop_flag) {
				kill(child, stop_flag);
				if (waitpid(child, &st, 0) == child) {
					cmd_exited = true;
					cmd_status = st;
				}
			}
		}
		if (cmd_exited) {
			if (WIFEXITED(cmd_status))
				code = WEXITSTATUS(cmd_status);
			else if (WIFSIGNALED(cmd_status))
				code = 128 + WTERMSIG(cmd_status);
		}
	}

	for (int l = 0; l < nlisten; l++)
		close(listen_fds[l]);
	if (lock_fd >= 0)
		close(lock_fd);
	unlink(sock_path);
	if (*ctl_path)
		unlink(ctl_path);
	if (lock_path) {
		unlink(lock_path);
		free(lock_path);
	}
	return code;
}

static void usage(FILE *f)
{
	fprintf(f,
		"usage: wayluse daemon [options] [-- command [args...]]\n"
		"       wayluse launch [-n NAME | -s SOCKET] [--] <command> [args...]\n"
		"       wayluse [-n NAME | -s SOCKET] <command> [args...]\n"
		"\n"
		"Daemon & launching:\n"
		"  daemon [opts]                 run the proxy daemon (see: wayluse daemon -h)\n"
		"  mcp                           serve MCP over stdio using the running daemon\n"
		"  mcp-token --store PATH ...    issue, list, or revoke HTTP MCP tokens\n"
		"  launch [--] <cmd> [args...]   run an app under the daemon (or a temporary proxy)\n"
		"\n"
		"Control commands:\n"
		"  display                       show Wayland and managed X11 displays\n"
		"  list                          list injectable windows\n"
		"  pointer create [--id N] [--label TEXT]\n"
		"  pointer list                  list pointer IDs\n"
		"  pointer hide|delete <ID>      hide or remove a pointer\n"
		"  type <sel> <text...>          type text into window\n"
		"  key|press|release <sel> <key> evdev keycode or name\n"
		"  click <sel> <x> <y> [btn] [--pointer ID]\n"
		"  doubleclick <sel> <x> <y> [btn] [--pointer ID]\n"
		"  down <sel> <x> <y> [btn] [--pointer ID]\n"
		"  up <sel> [<x> <y>] [btn] [--pointer ID]\n"
		"  dnd <sel> <fx> <fy> <tx> <ty> [btn] [--pointer ID]\n"
		"  move <sel> <x> <y> [--pointer ID]\n"
		"  scroll <sel> <x> <y> <dx> <dy>\n"
		"  shot <sel> <path>             window to PNG (.ppm for PPM)\n"
		"  screen <path>                 screen capture to PNG\n"
#ifdef WAYLUSE_RUST_ENTRY
		"  screenshot -t tab:<id> <path> Chrome tab to PNG\n"
#endif
		"  toplevels                     list all compositor toplevels\n"
		"  focus                         print the activated window\n"
		"  focus <sel>|back              move real focus to a window\n"
		"  picker next <path...>|--cancel\n"
		"                                answer the next file-picker portal call\n"
		"  picker clear                  clear queued picker answers\n"
		"  picker list                   show queued picker answers\n"
		"\n"
		"Global options (before command):\n"
		"  -n NAME                       daemon socket name (default: wayluse)\n"
		"  -s SOCKET                     control socket path (overrides $WAYLUSE_SOCK)\n"
		"  -h, --help                    this help\n"
		"\n"
		"<sel>: conn id, conn:surface, or app_id/title substring\n");
}

static void launch_usage(FILE *f)
{
	fprintf(f,
		"usage: wayluse launch [-n NAME | -s SOCKET] [--] <command> [args...]\n"
		"\n"
		"Run COMMAND with WAYLAND_DISPLAY (and managed DISPLAY) pointed at the\n"
		"running wayluse daemon. If no daemon is running and -s was not given,\n"
		"starts a temporary quiet proxy for COMMAND and exits with it.\n"
		"\n"
		"When the daemon's D-Bus FileChooser proxy is active (wayluse daemon\n"
		"-D auto), COMMAND also receives DBUS_SESSION_BUS_ADDRESS pointing at\n"
		"the proxy, so its portal file pickers can be answered headlessly:\n"
		"  wayluse picker next <path...> | --cancel\n"
		"  wayluse picker clear\n"
		"  wayluse picker list\n");
}

static int resolve_ctl_socket(const char *sock_arg, const char *name_arg,
			      char *out, size_t outlen)
{
	if (sock_arg && *sock_arg) {
		int n = snprintf(out, outlen, "%s", sock_arg);
		if (n < 0 || (size_t)n >= outlen) {
			errno = ENAMETOOLONG;
			return -1;
		}
		return 0;
	}
	if (!name_arg || !*name_arg) {
		const char *env = getenv("WAYLUSE_SOCK");
		if (!env || !*env)
			env = getenv("WAYCTL_SOCK");
		if (env && *env) {
			int n = snprintf(out, outlen, "%s", env);
			if (n < 0 || (size_t)n >= outlen) {
				errno = ENAMETOOLONG;
				return -1;
			}
			return 0;
		}
		name_arg = "wayluse";
	}
	int n;
	if (name_arg[0] == '/') {
		n = snprintf(out, outlen, "%s.ctl", name_arg);
	} else {
		const char *rt = getenv("XDG_RUNTIME_DIR");
		if (!rt || !*rt) {
			fprintf(stderr, "wayluse: XDG_RUNTIME_DIR is not set\n");
			errno = ENOENT;
			return -1;
		}
		n = snprintf(out, outlen, "%s/%s.ctl", rt, name_arg);
	}
	if (n < 0 || (size_t)n >= outlen) {
		errno = ENAMETOOLONG;
		return -1;
	}
	return 0;
}

static int ctl_connect_sock(const char *sock)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	if (strlen(sock) >= sizeof(a.sun_path)) {
		close(fd);
		errno = ENAMETOOLONG;
		return -1;
	}
	strcpy(a.sun_path, sock);
	if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
		int e = errno;
		close(fd);
		errno = e;
		return -1;
	}
	return fd;
}

static int ctl_write_all(int fd, const char *buf, size_t len)
{
	size_t off = 0;
	while (off < len) {
		ssize_t n = write(fd, buf + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		off += (size_t)n;
	}
	return 0;
}

static int ctl_read_all(int fd, unsigned char *buf, size_t len)
{
	while (len) {
		ssize_t n = read(fd, buf, len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return -1;
		buf += n;
		len -= (size_t)n;
	}
	return 0;
}

static int ctl_exchange(int fd, const char *line, char *reply, size_t cap)
{
	unsigned char frame[RPC_FRAME_LIMIT + 4];
	size_t len = wayluse_rpc_encode_command(line, frame, sizeof(frame));
	if (!len || ctl_write_all(fd, (const char *)frame, len) < 0 ||
	    ctl_read_all(fd, frame, 4) < 0)
		return -1;
	len = ctl_frame_length(frame);
	if (!len || len > RPC_FRAME_LIMIT || ctl_read_all(fd, frame, len) < 0 ||
	    !wayluse_rpc_decode_reply(frame, len, reply, cap))
		return -1;
	return 0;
}

static int ctl_client_main(int argc, char **argv,
			   const char *sock_arg, const char *name_arg)
{
	char sock[sizeof(((struct sockaddr_un *)0)->sun_path)];
	if (resolve_ctl_socket(sock_arg, name_arg, sock, sizeof(sock)) < 0) {
		if (errno == ENAMETOOLONG)
			fprintf(stderr, "wayluse: socket path too long\n");
		return 1;
	}

	char line[8192];
	size_t off = 0;
	if (argc >= 2 && !strcmp(argv[0], "picker") &&
	    !strcmp(argv[1], "next")) {
		if (argc < 3) {
			fprintf(stderr,
				"usage: wayluse picker next <path...> | --cancel\n");
			return 2;
		}
		off = (size_t)snprintf(line, sizeof(line), "picker next");
		if (argc == 3 && !strcmp(argv[2], "--cancel")) {
			off += (size_t)snprintf(line + off, sizeof(line) - off,
						" --cancel");
		} else {
			char cwd[4096];
			for (int i = 2; i < argc; i++) {
				const char *arg = argv[i];
				char abs[8192], uri[8192];
				if (arg[0] != '/' && strncmp(arg, "file://", 7)) {
					if (!getcwd(cwd, sizeof(cwd))) {
						perror("wayluse: getcwd");
						return 1;
					}
					snprintf(abs, sizeof(abs), "%s/%s", cwd, arg);
					arg = abs;
				}
				if (dbus_path_to_file_uri(arg, uri, sizeof(uri)) < 0) {
					fprintf(stderr,
						"wayluse: invalid path '%s'\n",
						argv[i]);
					return 2;
				}
				if (off + strlen(uri) + 2 >= sizeof(line)) {
					fprintf(stderr,
						"wayluse: command too long\n");
					return 2;
				}
				off += (size_t)snprintf(line + off,
							sizeof(line) - off,
							" %s", uri);
			}
		}
		line[off++] = '\n';
	} else {
		for (int i = 0; i < argc; i++) {
			if (off + strlen(argv[i]) + 2 >= sizeof(line)) {
				fprintf(stderr, "wayluse: command too long\n");
				return 2;
			}
			off += (size_t)snprintf(line + off, sizeof(line) - off, "%s%s",
						off ? " " : "", argv[i]);
		}
		line[off++] = '\n';
	}

	int fd = ctl_connect_sock(sock);
	if (fd < 0) {
		perror(sock);
		return 1;
	}
	line[off] = 0;
	char reply[8192];
	int status = ctl_exchange(fd, line, reply, sizeof(reply));
	close(fd);
	if (status < 0) {
		fprintf(stderr, "wayluse: invalid or incomplete JSON-RPC reply\n");
		return 1;
	}
	fputs(reply, stdout);
	return !strcmp(argv[0], "screen") && !strncmp(reply, "err ", 4);
}

static int launch_main(int argc, char **argv,
		       const char *sock_arg, const char *name_arg)
{
	optind = 1;
	int opt;
	while ((opt = getopt(argc, argv, "+s:n:h")) != -1) {
		switch (opt) {
		case 's': sock_arg = optarg; break;
		case 'n': name_arg = optarg; sock_arg = NULL; break;
		case 'h': launch_usage(stdout); return 0;
		default: launch_usage(stderr); return 2;
		}
	}
	char **cmd = argv + optind;
	if (!*cmd) {
		launch_usage(stderr);
		return 2;
	}

	char sock[sizeof(((struct sockaddr_un *)0)->sun_path)];
	if (resolve_ctl_socket(sock_arg, name_arg, sock, sizeof(sock)) < 0) {
		if (errno == ENAMETOOLONG)
			fprintf(stderr, "wayluse: socket path too long\n");
		return 1;
	}

	int fd = ctl_connect_sock(sock);
	if (fd < 0) {
		int err = errno;
		const char *env_sock = getenv("WAYLUSE_SOCK");
		if (!env_sock || !*env_sock)
			env_sock = getenv("WAYCTL_SOCK");
		bool explicit_sock = (sock_arg && *sock_arg) ||
				     (env_sock && *env_sock);
		if (!explicit_sock &&
		    (err == ENOENT || err == ECONNREFUSED)) {
			const char *dname = (name_arg && *name_arg)
					    ? name_arg : "wayluse";
			int ncmd = argc - optind;
			char **dargv = malloc(((size_t)ncmd + 6) * sizeof(*dargv));
			if (!dargv)
				die("malloc");
			int k = 0;
			dargv[k++] = "daemon";
			dargv[k++] = "-q";
			dargv[k++] = "-n";
			dargv[k++] = (char *)dname;
			dargv[k++] = "--";
			for (int j = 0; j < ncmd; j++)
				dargv[k++] = cmd[j];
			dargv[k] = NULL;
			int rc = daemon_main(k, dargv, dname);
			free(dargv);
			return rc;
		}
		errno = err;
		perror(sock);
		return 1;
	}

	char rb[1024];
	int status = ctl_exchange(fd, "display", rb, sizeof(rb));
	close(fd);
	if (status < 0) {
		fprintf(stderr, "wayluse: invalid or incomplete display reply\n");
		return 1;
	}

	char wl_disp[256] = "";
	char x11_disp[64] = "";
	char dbus_addr[512] = "";
	char *save = NULL;
	for (char *tok = strtok_r(rb, " \t\r\n", &save); tok;
	     tok = strtok_r(NULL, " \t\r\n", &save)) {
		if (!strncmp(tok, "wayland=", 8))
			snprintf(wl_disp, sizeof(wl_disp), "%s", tok + 8);
		else if (!strncmp(tok, "x11=", 4))
			snprintf(x11_disp, sizeof(x11_disp), "%s", tok + 4);
		else if (!strncmp(tok, "dbus=", 5))
			snprintf(dbus_addr, sizeof(dbus_addr), "%s", tok + 5);
	}
	if (!wl_disp[0]) {
		fprintf(stderr, "wayluse: unexpected display reply from %s\n", sock);
		return 1;
	}

	setenv("WAYLAND_DISPLAY", wl_disp, 1);
	if (dbus_addr[0] && strcmp(dbus_addr, "none"))
		setenv("DBUS_SESSION_BUS_ADDRESS", dbus_addr, 1);
	if (x11_disp[0] == ':') {
		setenv("DISPLAY", x11_disp, 1);
		unsetenv("XAUTHORITY");
	}

	execvp(cmd[0], cmd);
	fprintf(stderr, "wayluse: execvp %s: %s\n", cmd[0], strerror(errno));
	return 127;
}

static bool is_ctl_command(const char *cmd)
{
	static const char *const cmds[] = {
		"display", "list", "pointer", "type",
		"key", "press", "release", "click",
		"doubleclick", "down", "up", "dnd",
		"move", "scroll", "shot", "screen",
		"toplevels", "focus", "picker",
	};
	for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++)
		if (!strcmp(cmd, cmds[i]))
			return true;
	return false;
}

#ifdef WAYLUSE_RUST_ENTRY
int wayluse_c_stopped(void)
{
	return stop_flag != 0;
}

void wayluse_c_set_stop_notify_fd(int fd)
{
	stop_notify_fd = fd;
}

int wayland_use_run(int argc, char **argv)
#else
int main(int argc, char **argv)
#endif
{
	const char *sock_arg = NULL;
	const char *name_arg = NULL;
	int i = 1;
	while (i < argc) {
		if (!strcmp(argv[i], "-s") || !strcmp(argv[i], "-n")) {
			if (i + 1 >= argc) {
				fprintf(stderr,
					"wayluse: %s requires an argument\n",
					argv[i]);
				return 2;
			}
			if (!strcmp(argv[i], "-s"))
				sock_arg = argv[i + 1];
			else
				name_arg = argv[i + 1];
			i += 2;
		} else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			usage(stdout);
			return 0;
		} else {
			break;
		}
	}
	if (i >= argc) {
		usage(stderr);
		return 2;
	}

	const char *sub = argv[i];
	if (!strcmp(sub, "help")) {
		usage(stdout);
		return 0;
	}
	if (!strcmp(sub, "daemon") || !strcmp(sub, "deamon"))
		return daemon_main(argc - i, argv + i, name_arg);
	if (!strcmp(sub, "launch"))
		return launch_main(argc - i, argv + i, sock_arg, name_arg);
	if (is_ctl_command(sub))
		return ctl_client_main(argc - i, argv + i, sock_arg, name_arg);

	fprintf(stderr, "wayluse: unknown command '%s'\n", sub);
	usage(stderr);
	return 2;
}
