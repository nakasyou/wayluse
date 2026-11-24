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
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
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

#define CHUNK_SIZE      (16 * 1024)
#define MAX_FDS         253 /* SCM_MAX_FD */
#define MAX_QUEUE_BYTES (4 * 1024 * 1024)

static int verbose;
static int dump_enabled = 1;
static volatile sig_atomic_t stop_flag;
static volatile sig_atomic_t child_flag;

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

struct conn {
	int cfd, ufd;        /* client socket / upstream socket */
	bool c_eof, u_eof;   /* that side's read reached EOF */
	bool up_shut, cl_shut; /* shutdown(SHUT_WR) already sent */
	bool dead;
	bool is_ctl;
	int id;
	struct dump_state *ds;
	struct x11_state *xs;
	uint64_t bytes_up, bytes_down;
	struct queue to_up;  /* client -> upstream */
	struct queue to_cl;  /* upstream -> client */
	struct conn *next;
};

static void on_signal(int sig) { stop_flag = sig; }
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
		if (cn->ds && dir == DUMP_REQ && c->nfds == 0) {
			/* request-direction filter: serial args on
			 * grabs/moves get rewritten to the last real
			 * input serial; grabs with none are dropped so
			 * popups still map (non-grabbing). Chunks with
			 * fds bypass the filter - serial requests
			 * never carry fds. */
			c->len = dump_splice_req(cn->ds, c->data, c->len);
			if (c->len)
				queue_push(q, c);
			else
				free(c);
			for (;;) { /* drain buffered complete messages */
				struct chunk *x = calloc(1, sizeof(*x));
				if (!x)
					die("malloc");
				x->len = dump_splice_flush(cn->ds, x->data,
							 sizeof(x->data));
				if (!x->len) {
					free(x);
					break;
				}
				queue_push(q, x);
			}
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
	if (abstract) {
		size_t pl = strlen(path);
		if (pl + 1 >= sizeof(addr.sun_path)) {
			close(fd);
			errno = ENAMETOOLONG;
			return -1;
		}
		memcpy(addr.sun_path + 1, path, pl);
	} else {
		if (strlen(path) >= sizeof(addr.sun_path)) {
			close(fd);
			errno = ENAMETOOLONG;
			return -1;
		}
		strcpy(addr.sun_path, path);
		unlink(path);
	}
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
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

static void conn_free(struct conn *c)
{
	if (verbose)
		fprintf(stderr,
			"wayluse: client %d disconnected "
			"(%llu bytes up, %llu down)\n",
			c->id, (unsigned long long)c->bytes_up,
			(unsigned long long)c->bytes_down);
	dump_free(c->ds);
	x11_free(c->xs);
	close(c->cfd);
	if (c->ufd >= 0)
		close(c->ufd);
	queue_free(&c->to_up);
	queue_free(&c->to_cl);
	free(c);
}

/* ---------------- control socket + event injection ----------------
 *
 * wayluse also listens on <socket>.ctl (e.g. wayluse.ctl), a
 * line-protocol command socket. Commands inject forged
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
 *   move <sel> <x> <y>            pointer enter+motion at coords
 *   scroll <sel> <x> <y> <dx> <dy>
 *   shot <sel> <path>             shm screenshot as binary PPM
 *
 * <sel> is a conn id number or a substring of app_id/title.
 * Replies: "ok", "err <msg>", or `list` output ended by "end".
 */

static uint32_t inj_serial = 1;

static uint32_t mstime(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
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

/* wl_pointer events */
#define P_ENTER(ptr, ser, surf, x, y) \
	INJ(&in, ptr, 0, ser, surf, (uint32_t)(x) * 256, (uint32_t)(y) * 256)
#define P_LEAVE(ptr, ser, surf) INJ(&in, ptr, 1, ser, surf)
#define P_MOTION(ptr, t, x, y) \
	INJ(&in, ptr, 2, t, (uint32_t)(x) * 256, (uint32_t)(y) * 256)
#define P_BUTTON(ptr, ser, t, btn, st) INJ(&in, ptr, 3, ser, t, btn, st)
#define P_AXIS(ptr, t, ax, v) INJ(&in, ptr, 4, t, ax, (uint32_t)(v) * 256)
#define P_DISCRETE(ptr, ax, n) INJ(&in, ptr, 8, ax, (uint32_t)(int32_t)(n))

/* wl_keyboard events */
#define K_ENTER(kb, ser, surf) INJ(&in, kb, 1, ser, surf, 0)
#define K_LEAVE(kb, ser, surf) INJ(&in, kb, 2, ser, surf)
#define K_KEY(kb, ser, t, key, st) INJ(&in, kb, 3, ser, t, key, st)
#define K_MODS(kb, ser, dep) INJ(&in, kb, 4, ser, dep, 0, 0, 0)

static void inj_frame(struct injbuf *in, uint32_t ptr)
{
	inj_ev(in, ptr, 5, NULL, 0);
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

/* Find a proxied conn by id or app_id/title substring. */
static struct conn *find_conn(struct conn *conns, const char *sel,
			      struct dump_target *t)
{
	int numeric = isdigit((unsigned char)sel[0]);
	int id = atoi(sel);
	for (struct conn *c = conns; c; c = c->next) {
		if (c->is_ctl || !c->ds)
			continue;
		if (numeric && c->id == id) {
			dump_target_info(c->ds, t);
			return c;
		}
		if (!numeric) {
			struct dump_target tt;
			dump_target_info(c->ds, &tt);
			if ((tt.app_id[0] && strcasestr(tt.app_id, sel)) ||
			    (tt.title[0] && strcasestr(tt.title, sel))) {
				*t = tt;
				return c;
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
 * surface-local coords. */
static uint32_t pick_surface(const struct dump_target *t, int x, int y,
			     int *lx, int *ly)
{
	for (int i = t->npopups - 1; i >= 0; i--) {
		const struct dump_popup *p = &t->popups[i];
		int32_t ox, oy;
		popup_abs(t, i, &ox, &oy);
		if (x >= ox && x < ox + p->w && y >= oy && y < oy + p->h) {
			*lx = x - (int)ox;
			*ly = y - (int)oy;
			return p->surface;
		}
	}
	*lx = x;
	*ly = y;
	return t->surface;
}

/* Queue the forged batch to a conn's client-facing queue. */
static void inject(struct conn *c, struct injbuf *in)
{
	struct chunk *ck = calloc(1, sizeof(*ck));
	if (!ck)
		die("malloc");
	ck->len = in->len;
	memcpy(ck->data, in->data, in->len);
	queue_push(&c->to_cl, ck);
	if (c->ds) { /* also decode forged events into the dump */
		dump_set_injecting(c->ds, 1);
		dump_feed(c->ds, DUMP_EV, ck->data, ck->len, NULL, 0);
		dump_set_injecting(c->ds, 0);
	}
}

/* Process one ctl command line; writes reply into out (NUL-terminated). */
static void ctl_process(struct conn *conns, char *line,
			char *out, size_t outlen)
{
	char *save = NULL;
	char *cmd = strtok_r(line, " \t\n", &save);
	if (!cmd) {
		snprintf(out, outlen, "err empty\n");
		return;
	}

	if (!strcmp(cmd, "list")) {
		size_t off = 0;
		for (struct conn *c = conns; c && off < outlen - 240; c = c->next) {
			if (c->is_ctl || !c->ds)
				continue;
			struct dump_target t;
			dump_target_info(c->ds, &t);
			off += snprintf(out + off, outlen - off,
					"conn=%d surface=%u pointer=%u keyboard=%u seatv=%u real_ser=%u popups=%d keymap=%d shotbuf=%u app_id=\"%s\" title=\"%s\"\n",
					c->id, t.surface, t.pointer,
					t.keyboard, t.seat_version,
					t.real_serial, t.npopups,
					t.nkeymap, t.shotbuf,
					t.app_id, t.title);
			for (int i = 0; i < t.npopups; i++)
				off += snprintf(out + off, outlen - off,
						"  popup surf=%u parent=%u %d,%d %dx%d\n",
						t.popups[i].surface,
						t.popups[i].parent,
						t.popups[i].x, t.popups[i].y,
						t.popups[i].w, t.popups[i].h);
		}
		snprintf(out + off, outlen - off, "end\n");
		return;
	}

	char *sel = strtok_r(NULL, " \t\n", &save);
	if (!sel) {
		snprintf(out, outlen, "err usage: %s <sel> ...\n", cmd);
		return;
	}
	struct dump_target t;
	struct conn *c = find_conn(conns, sel, &t);
	if (!c) {
		snprintf(out, outlen, "err no conn matching '%s'\n", sel);
		return;
	}
	if (!t.surface) {
		snprintf(out, outlen, "err conn %d has no toplevel yet\n",
			 c->id);
		return;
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
			return;
		}
		while (*text == ' ' || *text == '\t')
			text++;
		K_ENTER(t.keyboard, inj_serial++, ksurf);
		for (char *p = text; *p && *p != '\n'; p++) {
			int sh;
			int code = cp_keycode(c, (unsigned char)*p, &sh);
			if (code < 0)
				continue;
			if (sh)
				K_MODS(t.keyboard, inj_serial++, 1);
			K_KEY(t.keyboard, inj_serial++, now, code, 1);
			K_KEY(t.keyboard, inj_serial++, now + 4, code, 0);
			if (sh)
				K_MODS(t.keyboard, inj_serial++, 0);
			now += 8;
		}
		K_LEAVE(t.keyboard, inj_serial++, ksurf);
		inject(c, &in);
		snprintf(out, outlen, "ok\n");
		return;
	}

	if (!strcmp(cmd, "key") || !strcmp(cmd, "press") ||
	    !strcmp(cmd, "release")) {
		char *ks = strtok_r(NULL, " \t\n", &save);
		if (!ks || !t.keyboard) {
			snprintf(out, outlen, "err %s needs a keycode/name and a wl_keyboard\n", cmd);
			return;
		}
		int code = parse_keycode(ks);
		if (code < 0) {
			snprintf(out, outlen, "err unknown key '%s'\n", ks);
			return;
		}
		K_ENTER(t.keyboard, inj_serial++, ksurf);
		if (strcmp(cmd, "release"))
			K_KEY(t.keyboard, inj_serial++, now, code, 1);
		if (strcmp(cmd, "press"))
			K_KEY(t.keyboard, inj_serial++, now + 4, code, 0);
		K_LEAVE(t.keyboard, inj_serial++, ksurf);
		inject(c, &in);
		snprintf(out, outlen, "ok\n");
		return;
	}

	if (!strcmp(cmd, "click") || !strcmp(cmd, "move")) {
		char *xs = strtok_r(NULL, " \t\n", &save);
		char *ys = strtok_r(NULL, " \t\n", &save);
		char *bs = strtok_r(NULL, " \t\n", &save);
		if (!xs || !ys || !t.pointer) {
			snprintf(out, outlen,
				 "err %s needs x y and a wl_pointer\n", cmd);
			return;
		}
		int x = atoi(xs), y = atoi(ys);
		int lx, ly;
		uint32_t surf = pick_surface(&t, x, y, &lx, &ly);
		if (surf != t.surface)
			P_LEAVE(t.pointer, inj_serial++, t.surface);
		P_ENTER(t.pointer, inj_serial++, surf, lx, ly);
		P_MOTION(t.pointer, now, lx, ly);
		if (!strcmp(cmd, "click")) {
			uint32_t btn = 0x110; /* BTN_LEFT */
			if (bs) {
				if (!strcasecmp(bs, "right")) btn = 0x111;
				else if (!strcasecmp(bs, "middle")) btn = 0x112;
				else btn = atoi(bs);
			}
			P_BUTTON(t.pointer, inj_serial++, now, btn, 1);
			P_BUTTON(t.pointer, inj_serial++, now + 30, btn, 0);
		}
		inj_frame(&in, t.pointer);
		P_LEAVE(t.pointer, inj_serial++, surf);
		inject(c, &in);
		snprintf(out, outlen, "ok\n");
		return;
	}

	if (!strcmp(cmd, "scroll")) {
		char *xs = strtok_r(NULL, " \t\n", &save);
		char *ys = strtok_r(NULL, " \t\n", &save);
		char *dxs = strtok_r(NULL, " \t\n", &save);
		char *dys = strtok_r(NULL, " \t\n", &save);
		if (!xs || !ys || !dxs || !dys || !t.pointer) {
			snprintf(out, outlen,
				 "err scroll needs x y dx dy and a wl_pointer\n");
			return;
		}
		int x = atoi(xs), y = atoi(ys);
		int dx = atoi(dxs), dy = atoi(dys);
		int lx, ly;
		uint32_t surf = pick_surface(&t, x, y, &lx, &ly);
		if (surf != t.surface)
			P_LEAVE(t.pointer, inj_serial++, t.surface);
		P_ENTER(t.pointer, inj_serial++, surf, lx, ly);
		if (dx) {
			P_DISCRETE(t.pointer, 1, dx / 15);
			P_AXIS(t.pointer, now, 1, dx);
		}
		if (dy) {
			P_DISCRETE(t.pointer, 0, dy / 15);
			P_AXIS(t.pointer, now, 0, dy);
		}
		inj_frame(&in, t.pointer);
		P_LEAVE(t.pointer, inj_serial++, surf);
		inject(c, &in);
		snprintf(out, outlen, "ok\n");
		return;
	}

	if (!strcmp(cmd, "shot")) {
		char *path = strtok_r(NULL, " \t\n", &save);
		if (!path) {
			snprintf(out, outlen,
				 "err usage: shot <sel> <path>\n");
			return;
		}
		if (dump_shot(c->ds, path))
			snprintf(out, outlen, "err shot: %s\n",
				 strerror(errno));
		else
			snprintf(out, outlen, "ok\n");
		return;
	}

	snprintf(out, outlen, "err unknown command '%s'\n", cmd);
}

static void usage(FILE *f)
{
	fprintf(f,
		"usage: wayluse [-n name] [-u upstream] [-v] [-q] [-- command [args...]]\n"
		"       wayluse -x DISPLAY [-u :upstream] [-v] [-q] [-- command [args...]]\n"
		"\n"
		"Transparent Wayland socket proxy. Creates a socket in\n"
		"$XDG_RUNTIME_DIR that relays clients to the real compositor\n"
		"and dumps the parsed protocol to stdout.\n"
		"\n"
		"  -n NAME   socket name to create        (default: wayluse)\n"
		"  -u NAME   upstream display to proxy to\n"
		"            (default: $WAYLAND_DISPLAY, or wayland-0)\n"
		"  -x N      X11 mode: create display :N proxying $DISPLAY\n"
		"            (use with XWayland/xwayland-satellite)\n"
		"  -q        quiet: relay only, no protocol dump\n"
		"  -v        verbose logging to stderr\n"
		"  -h        this help\n"
		"\n"
		"Without COMMAND, runs in the foreground until killed:\n"
		"  wayluse &\n"
		"  WAYLAND_DISPLAY=wayluse foot\n"
		"  wayluse -x 66 &\n"
		"  DISPLAY=:66 xterm\n"
		"\n"
		"With COMMAND, spawns it with WAYLAND_DISPLAY/DISPLAY set and exits with it:\n"
		"  wayluse -- foot\n"
		"  wayluse -x 66 -- xterm\n");
}

int main(int argc, char **argv)
{
	const char *name = "wayluse";
	const char *upstream = NULL;
	int x_display = -1;

	int opt;
	while ((opt = getopt(argc, argv, "n:u:x:vqh")) != -1) {
		switch (opt) {
		case 'n': name = optarg; break;
		case 'u': upstream = optarg; break;
		case 'x': x_display = atoi(optarg); break;
		case 'v': verbose = 1; break;
		case 'q': dump_enabled = 0; break;
		case 'h': usage(stdout); return 0;
		default: usage(stderr); return 2;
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
		if (!upstream)
			upstream = getenv("WAYLAND_DISPLAY");
		if (!upstream || !*upstream)
			upstream = "wayland-0";

		int rl = snprintf(sock_path, sizeof(sock_path),
				  name[0] == '/' ? "%s" : "%s/%s",
				  name[0] == '/' ? name : runtime,
				  name[0] == '/' ? NULL : name);
		int ul = snprintf(up_path, sizeof(up_path),
				  upstream[0] == '/' ? "%s" : "%s/%s",
				  upstream[0] == '/' ? upstream : runtime,
				  upstream[0] == '/' ? NULL : upstream);
		if (rl < 0 || (size_t)rl >= sizeof(sock_path) ||
		    ul < 0 || (size_t)ul >= sizeof(up_path)) {
			fprintf(stderr, "wayluse: socket path too long\n");
			return 1;
		}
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
		snprintf(ctl_path, sizeof(ctl_path), "%s.ctl", sock_path);
		int cfd = listen_unix(ctl_path, false);
		if (cfd < 0)
			die("bind ctl");
		ctl_lidx = nlisten;
		listen_fds[nlisten++] = cfd;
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
		fprintf(stderr, "wayluse: proxying to %s\n", up_path);
		fprintf(stderr, "wayluse: control socket: %s\n", ctl_path);
		fprintf(stderr, "wayluse: run clients with: WAYLAND_DISPLAY=%s <command>\n",
			name);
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
	if (*cmd) {
		char disp[16];
		snprintf(disp, sizeof(disp), ":%d", x_display);
		child = fork();
		if (child == 0) {
			if (x_display >= 0)
				setenv("DISPLAY", disp, 1);
			else
				setenv("WAYLAND_DISPLAY", name, 1);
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

	while (!stop_flag && !(child_flag && child > 0)) {
		size_t nconn = 0;
		for (struct conn *c = conns; c; c = c->next)
			nconn++;

		struct pollfd *pfds = malloc((nlisten + 2 * nconn) * sizeof(*pfds));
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
			if (!c->c_eof && c->to_up.bytes < MAX_QUEUE_BYTES)
				pc->events |= POLLIN;
			if (c->to_cl.head)
				pc->events |= POLLOUT;
			if (!c->u_eof && c->to_cl.bytes < MAX_QUEUE_BYTES)
				pu->events |= POLLIN;
			if (c->to_up.head)
				pu->events |= POLLOUT;
		}

		int r = poll(pfds, nlisten + 2 * nconn, -1);
		if (r < 0) {
			free(pfds);
			free(carr);
			if (errno == EINTR)
				continue;
			perror("wayluse: poll");
			break;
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
				if (x_display >= 0) {
					if (dump_enabled)
						c->xs = x11_new(c->id);
				} else {
					/* ds also tracks pointer/keyboard/
					 * toplevel ids for ctl injection */
					c->ds = dump_new(c->id, !dump_enabled);
				}
				c->next = conns;
				conns = c;
				if (verbose)
					fprintf(stderr,
						"wayluse: client %d connected\n",
						c->id);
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
				if (rc & (POLLIN | POLLHUP | POLLERR |
					  POLLNVAL)) {
					char buf[4096], out[8192];
					ssize_t n = recv(c->cfd, buf,
							 sizeof(buf) - 1,
							 MSG_DONTWAIT);
					if (n > 0) {
						buf[n] = 0;
						char *nl = strchr(buf, '\n');
						if (nl)
							nl[1] = 0;
						ctl_process(conns, buf, out,
							    sizeof(out));
						send(c->cfd, out, strlen(out),
						     MSG_NOSIGNAL);
					}
					c->dead = true;
				}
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
			if (rc & (POLLIN | POLLHUP)) {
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

		struct conn **pp = &conns;
		while (*pp) {
			struct conn *c = *pp;
			if (c->dead) {
				*pp = c->next;
				conn_free(c);
			} else {
				pp = &c->next;
			}
		}

		free(pfds);
		free(carr);
	}

	while (conns) {
		struct conn *next = conns->next;
		conn_free(conns);
		conns = next;
	}

	int code = 0;
	if (child > 0) {
		int status;
		if (waitpid(child, &status, WNOHANG) == 0 && stop_flag) {
			kill(child, stop_flag);
			waitpid(child, &status, 0);
		}
		if (WIFEXITED(status))
			code = WEXITSTATUS(status);
		else if (WIFSIGNALED(status))
			code = 128 + WTERMSIG(status);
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
