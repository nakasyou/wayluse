/* focus - window focus tracking and activation on a private upstream
 * Wayland connection.
 *
 * The proxy opens its own socket to the compositor and binds
 * zwlr_foreign_toplevel_manager_v1 plus a wl_seat. The manager streams
 * a handle per mapped toplevel; title/app_id/state events accumulate
 * until `done`, and `activate(seat)` requests real focus for a chosen
 * window. An activation history of one (`prev`) implements `focus
 * back`: return focus to whatever was activated before the current
 * window. The connection stays up so the list keeps tracking focus
 * changes between commands.
 */

#define _GNU_SOURCE

#include "focus.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAXTOP 32
#define INIT_MS 3000

enum ftype {
	F_NONE, F_REG, F_SYNC, F_SEAT, F_MGR, F_HANDLE, F_OTHER,
};

/* zwlr_foreign_toplevel_handle_v1 state enum, as a bitmask. */
enum {
	ST_MAXIMIZED = 1 << 0,
	ST_MINIMIZED = 1 << 1,
	ST_ACTIVATED = 1 << 2,
	ST_FULLSCREEN = 1 << 3,
};

struct fobj {
	uint32_t id;
	uint8_t type;
};

struct ftop {
	uint32_t id;     /* zwlr_foreign_toplevel_handle_v1 object id */
	int seq;         /* stable list number shown as id= */
	char app_id[64];
	char title[160];
	uint8_t st;      /* committed state bitmask */
	/* pending values since the last `done` */
	char p_app_id[64];
	char p_title[160];
	uint8_t p_st;
	int p_seen;
};

struct focus {
	int fd;
	int dead;
	uint32_t next_id;
	struct fobj objs[64];
	int nobj;
	uint32_t registry;
	int ready, supported;
	uint8_t in[16384];
	size_t in_len;

	uint32_t seat_name, seat;
	uint32_t mgr_name, mgr_ver, mgr;
	struct ftop tops[MAXTOP];
	int ntops;
	int next_seq;
	int cur;             /* tops index of the activated toplevel */
	int prev_seq;        /* seq activated before the current one */

	int init_phase;      /* 1: registry round-trip, 2: post-bind */
	uint32_t sync_cb;
	double deadline;
	char err[160];
};

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static uint32_t le32(const void *p)
{
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}

/* ---------------- object table ---------------- */

static int obj_type(struct focus *s, uint32_t id)
{
	for (int i = 0; i < s->nobj; i++)
		if (s->objs[i].id == id)
			return s->objs[i].type;
	return F_NONE;
}

static void obj_drop(struct focus *s, uint32_t id)
{
	for (int i = 0; i < s->nobj; i++)
		if (s->objs[i].id == id) {
			s->objs[i] = s->objs[--s->nobj];
			return;
		}
}

static uint32_t obj_new(struct focus *s, int type)
{
	uint32_t id = s->next_id++;
	if (s->nobj < (int)(sizeof(s->objs) / sizeof(s->objs[0]))) {
		s->objs[s->nobj].id = id;
		s->objs[s->nobj].type = (uint8_t)type;
		s->nobj++;
	}
	return id;
}

/* Register a server-assigned object id (new_id inside an event, e.g.
 * a toplevel handle). These live in the client namespace but are
 * allocated by the compositor, so next_id is not involved. */
static void obj_add(struct focus *s, uint32_t id, int type)
{
	if (s->nobj < (int)(sizeof(s->objs) / sizeof(s->objs[0]))) {
		s->objs[s->nobj].id = id;
		s->objs[s->nobj].type = (uint8_t)type;
		s->nobj++;
	}
}

/* ---------------- wire marshaling ---------------- */

struct mbuf {
	uint8_t b[256];
	size_t l;
};

static void m32(struct mbuf *m, uint32_t v)
{
	memcpy(m->b + m->l, &v, 4);
	m->l += 4;
}

static void mstr(struct mbuf *m, const char *t)
{
	uint32_t n = (uint32_t)strlen(t) + 1;
	m32(m, n);
	memcpy(m->b + m->l, t, n);
	m->l += n;
	while (m->l & 3)
		m->b[m->l++] = 0;
}

static int msg_send(struct focus *s, uint32_t obj, uint16_t op,
		    const uint32_t *args, int nargs)
{
	struct mbuf m = { .l = 0 };
	uint16_t z = 0;
	m32(&m, obj);
	memcpy(m.b + m.l, &op, 2);
	m.l += 2;
	memcpy(m.b + m.l, &z, 2);
	m.l += 2;
	if (args)
		for (int i = 0; i < nargs; i++)
			m32(&m, args[i]);
	uint16_t l = (uint16_t)m.l;
	memcpy(m.b + 6, &l, 2);
	ssize_t n;
	do {
		n = send(s->fd, m.b, m.l, MSG_NOSIGNAL | MSG_DONTWAIT);
	} while (n < 0 && errno == EINTR);
	if (n != (ssize_t)m.l) {
		s->dead = 1;
		return -1;
	}
	return 0;
}

static int bind_global(struct focus *s, uint32_t name, const char *iface,
		       uint32_t version, uint32_t id)
{
	struct mbuf m = { .l = 0 };
	uint16_t op = 0, z = 0;
	m32(&m, s->registry);
	memcpy(m.b + m.l, &op, 2);
	m.l += 2;
	memcpy(m.b + m.l, &z, 2);
	m.l += 2;
	m32(&m, name);
	mstr(&m, iface);
	m32(&m, version);
	m32(&m, id);
	uint16_t l = (uint16_t)m.l;
	memcpy(m.b + 6, &l, 2);
	size_t off = 0;
	for (int tries = 0; off < m.l && tries < 64; tries++) {
		ssize_t n = send(s->fd, m.b + off, m.l - off, MSG_NOSIGNAL);
		if (n < 0 && errno != EAGAIN && errno != EINTR)
			break;
		if (n > 0)
			off += (size_t)n;
	}
	if (off != m.l) {
		s->dead = 1;
		return -1;
	}
	return 0;
}

/* ---------------- toplevel list ---------------- */

static struct ftop *top_find(struct focus *s, uint32_t handle)
{
	for (int i = 0; i < s->ntops; i++)
		if (s->tops[i].id == handle)
			return &s->tops[i];
	return NULL;
}

static int top_index(struct focus *s, const struct ftop *t)
{
	return (int)(t - s->tops);
}

static void top_commit(struct focus *s, struct ftop *t)
{
	memcpy(t->app_id, t->p_app_id, sizeof(t->app_id));
	memcpy(t->title, t->p_title, sizeof(t->title));
	t->st = t->p_st;
	t->p_seen = 0;
	int idx = top_index(s, t);
	if (t->st & ST_ACTIVATED) {
		s->cur = idx;
	} else if (s->cur == idx) {
		/* The most recently deactivated toplevel is where `focus
		 * back` returns: it was active right before the current. */
		s->prev_seq = t->seq;
		s->cur = -1;
		for (int i = 0; i < s->ntops; i++)
			if (s->tops[i].st & ST_ACTIVATED)
				s->cur = i;
	}
}

static void top_add(struct focus *s, uint32_t handle)
{
	obj_add(s, handle, F_HANDLE);
	if (s->ntops >= MAXTOP)
		return;
	struct ftop *t = &s->tops[s->ntops++];
	memset(t, 0, sizeof(*t));
	t->id = handle;
	t->seq = s->next_seq++;
}

static void top_drop(struct focus *s, int idx)
{
	struct ftop *t = &s->tops[idx];
	if (t->st & ST_ACTIVATED)
		s->prev_seq = t->seq;
	msg_send(s, t->id, 7, NULL, 0); /* handle.destroy */
	obj_drop(s, t->id);
	if (s->cur == idx)
		s->cur = -1;
	else if (s->cur > idx)
		s->cur--;
	memmove(t, t + 1, (size_t)(s->ntops - idx - 1) * sizeof(*t));
	s->ntops--;
	if (s->cur < 0)
		for (int i = 0; i < s->ntops; i++)
			if (s->tops[i].st & ST_ACTIVATED)
				s->cur = i;
}

static void copy_str(char *dst, size_t cap, const uint8_t *m, uint32_t size,
		     uint32_t off)
{
	uint32_t slen;
	if (off + 4 > size)
		return;
	slen = le32(m + off);
	if (!slen || slen - 1 >= cap || off + 4 + ((slen + 3) & ~3u) > size)
		return;
	if (m[off + 4 + slen - 1])
		return;
	memcpy(dst, m + off + 4, slen - 1);
	dst[slen - 1] = 0;
}

/* ---------------- globals / init ---------------- */

static void registry_global(struct focus *s, const uint8_t *m, uint32_t size)
{
	uint32_t name = le32(m + 8), slen = le32(m + 12);
	size_t padded = ((size_t)slen + 3) & ~(size_t)3;
	if (!slen || padded > size - 20 || m[16 + slen - 1])
		return;
	const char *iface = (const char *)m + 16;
	uint32_t ver = le32(m + 16 + padded);
	if (!strcmp(iface, "wl_seat")) {
		s->seat_name = name;
	} else if (!strcmp(iface, "zwlr_foreign_toplevel_manager_v1")) {
		s->mgr_name = name;
		s->mgr_ver = ver < 3 ? ver : 3;
	}
}

static void bind_globals(struct focus *s)
{
	if (s->seat_name && !s->seat) {
		s->seat = obj_new(s, F_SEAT);
		if (bind_global(s, s->seat_name, "wl_seat", 1, s->seat))
			s->seat = 0;
	}
	if (s->mgr_name && !s->mgr) {
		s->mgr = obj_new(s, F_MGR);
		if (bind_global(s, s->mgr_name,
				"zwlr_foreign_toplevel_manager_v1", s->mgr_ver, s->mgr))
			s->mgr = 0;
	}
	s->supported = s->mgr != 0;
}

static int send_sync(struct focus *s)
{
	s->sync_cb = obj_new(s, F_SYNC);
	uint32_t a[] = { s->sync_cb };
	return msg_send(s, 1, 0, a, 1); /* wl_display.sync */
}

static void focus_event(struct focus *s, const uint8_t *m, uint32_t size)
{
	uint32_t obj = le32(m), op = le32(m + 4) & 0xffff;
	int type = obj_type(s, obj);
	if (obj == 1 && op == 0) { /* wl_display.error */
		uint32_t code = le32(m + 12), eid = le32(m + 8);
		snprintf(s->err, sizeof(s->err),
			 "protocol error %u on object %u", code, eid);
		s->dead = 1;
		return;
	}
	if (obj == 1 && op == 1 && size >= 12) { /* delete_id */
		obj_drop(s, le32(m + 8));
		return;
	}
	if (type == F_REG && op == 0) {
		registry_global(s, m, size);
		return;
	}
	if (type == F_REG && op == 1 && size >= 12) { /* global_remove */
		uint32_t name = le32(m + 8);
		if (name == s->seat_name) s->seat_name = 0;
		if (name == s->mgr_name) {
			s->mgr_name = 0;
			s->supported = 0;
		}
		return;
	}
	if (type == F_SYNC && obj == s->sync_cb) {
		obj_drop(s, obj);
		s->sync_cb = 0;
		if (s->init_phase == 1) {
			s->init_phase = 2;
			bind_globals(s);
			send_sync(s);
		} else {
			s->ready = 1;
		}
		return;
	}
	if (type == F_MGR) {
		if (op == 0 && size >= 12) /* toplevel: new_id handle */
			top_add(s, le32(m + 8));
		else if (op == 1) {        /* finished */
			obj_drop(s, obj);
			s->mgr = 0;
			s->supported = 0;
		}
		return;
	}
	if (type != F_HANDLE)
		return;
	struct ftop *t = top_find(s, obj);
	if (!t)
		return;
	switch (op) {
	case 0: /* title */
		copy_str(t->p_title, sizeof(t->p_title), m, size, 8);
		t->p_seen = 1;
		break;
	case 1: /* app_id */
		copy_str(t->p_app_id, sizeof(t->p_app_id), m, size, 8);
		t->p_seen = 1;
		break;
	case 4: /* state: array of uint32 enum values */
		if (size >= 12) {
			uint32_t alen = le32(m + 8);
			uint8_t st = 0;
			if (12 + alen <= size)
				for (uint32_t i = 0; i + 4 <= alen; i += 4) {
					uint32_t v = le32(m + 12 + i);
					if (v < 8)
						st |= 1u << v;
				}
			t->p_st = st;
			t->p_seen = 1;
		}
		break;
	case 5: /* done */
		if (t->p_seen)
			top_commit(s, t);
		break;
	case 6: /* closed */
		top_drop(s, top_index(s, t));
		break;
	default: /* output_enter/leave, parent */
		break;
	}
}

/* ---------------- public API ---------------- */

int focus_fd(const struct focus *s) { return s ? s->fd : -1; }
int focus_ready(const struct focus *s) { return s && s->ready; }
int focus_supported(const struct focus *s) { return s && s->supported; }
int focus_dead(const struct focus *s) { return !s || s->dead; }

struct focus *focus_connect(const char *path)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return NULL;
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(addr.sun_path)) {
		close(fd);
		return NULL;
	}
	strcpy(addr.sun_path, path);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(fd);
		return NULL;
	}
	int fl = fcntl(fd, F_GETFL);
	fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	struct focus *s = calloc(1, sizeof(*s));
	if (!s) {
		close(fd);
		return NULL;
	}
	s->fd = fd;
	s->next_id = 2;
	s->cur = -1;
	s->prev_seq = -1;
	s->registry = obj_new(s, F_REG);
	uint32_t a[] = { s->registry };
	if (msg_send(s, 1, 1, a, 1) || send_sync(s)) {
		focus_free(s);
		return NULL;
	}
	s->init_phase = 1;
	/* Run the two round-trips inline, bounded: registry globals,
	 * then the initial toplevel burst after binding the manager. */
	s->deadline = now_ms() + INIT_MS;
	while (!s->ready && !s->dead) {
		double left = s->deadline - now_ms();
		struct pollfd p = { s->fd, POLLIN, 0 };
		if (left <= 0 || poll(&p, 1, (int)left) <= 0)
			break;
		if (focus_pump(s, p.revents) < 0)
			break;
	}
	return s;
}

int focus_pump(struct focus *s, short revents)
{
	if (!s || s->dead)
		return -1;
	if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
		s->dead = 1;
		return -1;
	}
	if (revents & POLLIN) {
		uint8_t buf[8192];
		for (;;) {
			ssize_t n = recv(s->fd, buf, sizeof(buf),
					 MSG_DONTWAIT);
			if (n == 0) {
				s->dead = 1;
				return -1;
			}
			if (n < 0) {
				if (errno == EAGAIN || errno == EWOULDBLOCK ||
				    errno == EINTR)
					break;
				s->dead = 1;
				return -1;
			}
			if (s->in_len + (size_t)n > sizeof(s->in)) {
				s->dead = 1;
				return -1;
			}
			memcpy(s->in + s->in_len, buf, (size_t)n);
			s->in_len += (size_t)n;
		}
		size_t off = 0;
		while (off + 8 <= s->in_len) {
			uint32_t size = le32(s->in + off + 4) >> 16;
			if (size < 8 || size % 4) {
				s->dead = 1;
				return -1;
			}
			if (off + size > s->in_len)
				break;
			focus_event(s, s->in + off, size);
			off += size;
		}
		if (off)
			memmove(s->in, s->in + off, s->in_len - off);
		s->in_len -= off;
	}
	return s->dead ? -1 : 0;
}

static size_t top_line(const struct ftop *t, char *out, size_t cap)
{
	char st[64];
	size_t n = 0;
	st[0] = 0;
	if (t->st & ST_ACTIVATED) n += snprintf(st + n, sizeof(st) - n, "%sactivated", n ? "," : "");
	if (t->st & ST_MAXIMIZED) n += snprintf(st + n, sizeof(st) - n, "%smaximized", n ? "," : "");
	if (t->st & ST_MINIMIZED) n += snprintf(st + n, sizeof(st) - n, "%sminimized", n ? "," : "");
	if (t->st & ST_FULLSCREEN) n += snprintf(st + n, sizeof(st) - n, "%sfullscreen", n ? "," : "");
	int w = snprintf(out, cap, "id=%d app_id=\"%s\" title=\"%s\" state=%s\n",
			 t->seq, t->app_id, t->title, st);
	return w < 0 ? 0 : (size_t)w < cap ? (size_t)w : cap - 1;
}

int focus_current(struct focus *s, char *out, size_t cap)
{
	if (!s || s->cur < 0 || s->cur >= s->ntops)
		return 0;
	return (int)top_line(&s->tops[s->cur], out, cap) > 0;
}

size_t focus_toplevels(struct focus *s, char *out, size_t cap)
{
	size_t off = 0;
	if (!s)
		goto end;
	for (int i = 0; i < s->ntops && off + 280 < cap; i++)
		off += top_line(&s->tops[i], out + off, cap - off);
end:
	snprintf(out + off, cap - off, "end\n");
	return off + 4;
}

static int activate_idx(struct focus *s, int idx)
{
	if (idx < 0 || idx >= s->ntops) {
		errno = ENOENT;
		return -1;
	}
	uint32_t a[] = { s->seat };
	if (msg_send(s, s->tops[idx].id, 4, a, 1)) /* handle.activate */
		return -1;
	return 0;
}

int focus_activate(struct focus *s, const char *sel)
{
	if (!s || s->dead) {
		errno = ENOTCONN;
		return -1;
	}
	if (!s->supported || !s->seat) {
		errno = ENOTSUP;
		return -1;
	}
	if (!strcmp(sel, "back") || !strcmp(sel, "-")) {
		for (int i = 0; i < s->ntops; i++)
			if (s->tops[i].seq == s->prev_seq)
				return activate_idx(s, i);
		errno = ENOENT;
		return -1;
	}
	if (isdigit((unsigned char)sel[0])) {
		int seq = atoi(sel);
		for (int i = 0; i < s->ntops; i++)
			if (s->tops[i].seq == seq)
				return activate_idx(s, i);
		errno = ENOENT;
		return -1;
	}
	for (int i = 0; i < s->ntops; i++)
		if ((s->tops[i].app_id[0] &&
		     strcasestr(s->tops[i].app_id, sel)) ||
		    (s->tops[i].title[0] &&
		     strcasestr(s->tops[i].title, sel)))
			return activate_idx(s, i);
	errno = ENOENT;
	return -1;
}

void focus_free(struct focus *s)
{
	if (!s)
		return;
	close(s->fd);
	free(s);
}
