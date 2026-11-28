/* niri_client - zero-dependency hand-marshaled Wayland client for the
 * live-compositor integration test (tests/niri_integration.sh).
 *
 * Maps a tiny xdg_toplevel (so wayluse can click/target it), binds a
 * wl_pointer (required by wayluse click), then floods
 * wl_compositor.create_region until its new_id counter crosses
 * WAYLUSE_TEST_FLOOD_TARGET (default 6017), colliding with every
 * proxy-reserved ID on the way: registry, borrowed globals, and the
 * slot-0 overlay surface/subsurface/pool/region.
 *
 * Prints "mapped" once the toplevel is up, "flood done" once the burst
 * is sent, and stays connected so the test can re-click and confirm
 * the overlay resurfaced. Exits 0 on "alive" timeout, 2 on protocol
 * error or compositor disconnect.
 *
 * Env:
 *   WAYLUSE_TEST_FLOOD_DELAY_MS  ms after map before flooding (default 8000)
 *   WAYLUSE_TEST_FLOOD_TARGET    stop allocating once next_id >= this
 *                                (default 6017)
 *   WAYLUSE_TEST_FLOOD_BATCH     regions per send burst (default 6000)
 *   WAYLUSE_TEST_EXIT_MS         ms after map before exiting (default 30000;
 *                                the test usually kills us first)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int wfd;
static uint32_t next_id = 3; /* 1=display, 2=registry */
static uint32_t new_obj(void) { return next_id++; }

static uint32_t g_compositor, g_shm, g_xdg_base, g_seat, g_pointer;
static uint32_t surf, xsurf, toplevel, pool, buf;
static int mapped, died;
static int nregions;

static long env_long(const char *name, long fallback)
{
	const char *v = getenv(name);
	return (v && *v) ? strtol(v, NULL, 10) : fallback;
}

/* ---- mbuf / send ---- */
struct mbuf { unsigned char b[256]; size_t l; };
static void m32(struct mbuf *m, uint32_t v) { memcpy(m->b + m->l, &v, 4); m->l += 4; }
static void mstr(struct mbuf *m, const char *s) {
	uint32_t n = (uint32_t)strlen(s) + 1;
	m32(m, n);
	memcpy(m->b + m->l, s, n);
	m->l += n;
	while (m->l & 3) m->b[m->l++] = 0;
}
static struct mbuf msg_new(uint32_t obj, uint16_t op) {
	struct mbuf m; m.l = 0;
	m32(&m, obj); m32(&m, op); /* size patched at send */
	return m;
}
static void msg_send(struct mbuf *m, int fd) {
	uint16_t sz = (uint16_t)m->l;
	memcpy(m->b + 6, &sz, 2); /* header word: size<<16 | opcode */
	struct iovec io = { m->b, m->l };
	char cbuf[CMSG_SPACE(sizeof(int))];
	struct msghdr mh = {0};
	mh.msg_iov = &io; mh.msg_iovlen = 1;
	if (fd >= 0) {
		mh.msg_control = cbuf; mh.msg_controllen = sizeof(cbuf);
		struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
		c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(c), &fd, sizeof(int));
		mh.msg_controllen = c->cmsg_len;
	}
	if (sendmsg(wfd, &mh, MSG_NOSIGNAL) < 0) {
		fprintf(stderr, "send failed (%s) — connection dead\n", strerror(errno));
		exit(1);
	}
}
#define SEND(obj, op, ...) do { \
	struct mbuf m_ = msg_new(obj, op); __VA_ARGS__; msg_send(&m_, -1); \
} while (0)

static void registry_bind(uint32_t name, const char *iface, uint32_t ver, uint32_t id) {
	struct mbuf m = msg_new(2, 0);
	m32(&m, name); mstr(&m, iface); m32(&m, ver); m32(&m, id);
	msg_send(&m, -1);
}

/* ---- event parsing ---- */
static uint32_t evbuf[8192];
static size_t evlen;
static uint32_t rd32(uint32_t **p) { return *(*p)++; }

static void handle_registry_global(uint32_t *a) {
	uint32_t name = rd32(&a);
	uint32_t slen = rd32(&a);
	char iface[64];
	memset(iface, 0, sizeof(iface));
	uint32_t words = (slen + 3) / 4;
	memcpy(iface, a, slen < sizeof(iface) ? slen : sizeof(iface) - 1);
	a += words;
	uint32_t ver = rd32(&a);
	if (!strcmp(iface, "wl_compositor") && !g_compositor) {
		g_compositor = new_obj();
		registry_bind(name, "wl_compositor", ver < 4 ? ver : 4, g_compositor);
	} else if (!strcmp(iface, "wl_shm") && !g_shm) {
		g_shm = new_obj();
		registry_bind(name, "wl_shm", 1, g_shm);
	} else if (!strcmp(iface, "xdg_wm_base") && !g_xdg_base) {
		g_xdg_base = new_obj();
		registry_bind(name, "xdg_wm_base", 1, g_xdg_base);
	} else if (!strcmp(iface, "wl_seat") && !g_seat) {
		g_seat = new_obj();
		registry_bind(name, "wl_seat", ver < 5 ? ver : 5, g_seat);
		g_pointer = new_obj();
		SEND(g_seat, 0, { m32(&m_, g_pointer); }); /* get_pointer */
	}
}

static void create_toplevel(void) {
	surf = new_obj();
	SEND(g_compositor, 0, { m32(&m_, surf); }); /* create_surface */
	xsurf = new_obj();
	SEND(g_xdg_base, 2, { m32(&m_, xsurf); m32(&m_, surf); }); /* get_xdg_surface */
	toplevel = new_obj();
	SEND(xsurf, 1, { m32(&m_, toplevel); }); /* get_toplevel */
	SEND(toplevel, 4, { mstr(&m_, "wayluse-niri-test"); }); /* set_app_id */
	SEND(toplevel, 3, { mstr(&m_, "niri test"); });         /* set_title */
	SEND(surf, 6, {});                                     /* commit */
}

static void attach_and_map(void) {
	int fd = syscall(SYS_memfd_create, "niri-test", 0);
	if (fd < 0 || ftruncate(fd, 400 * 400 * 4)) { perror("memfd"); exit(1); }
	uint32_t *px = mmap(NULL, 400 * 400 * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (px != MAP_FAILED) {
		for (int i = 0; i < 400 * 400; i++) px[i] = 0xff3060a0;
		munmap(px, 400 * 400 * 4);
	}
	pool = new_obj();
	struct mbuf mm = msg_new(g_shm, 0);
	m32(&mm, pool); m32(&mm, 400 * 400 * 4);
	msg_send(&mm, fd);
	close(fd);
	buf = new_obj();
	SEND(pool, 0, { m32(&m_, buf); m32(&m_, 0); m32(&m_, 400); m32(&m_, 400); m32(&m_, 1600); m32(&m_, 0); });
	SEND(pool, 1, {}); /* destroy pool — buffer stays */
	SEND(surf, 1, { m32(&m_, buf); m32(&m_, 0); m32(&m_, 0); }); /* attach */
	SEND(surf, 2, { m32(&m_, 0); m32(&m_, 0); m32(&m_, 400); m32(&m_, 400); }); /* damage */
	SEND(surf, 6, {}); /* commit */
	mapped = 1;
	fprintf(stderr, "mapped\n");
	fflush(stderr);
}

static void flood_regions(int batch, uint32_t target) {
	while (next_id < target) {
		for (int i = 0; i < batch && next_id < target; i++, nregions++) {
			uint32_t r = new_obj();
			SEND(g_compositor, 1, { m32(&m_, r); }); /* create_region */
		}
	}
	fprintf(stderr, "flood done next_id=%u\n", next_id);
	fflush(stderr);
}

static void process_events(void) {
	uint32_t *p = evbuf;
	while (evlen >= 8) {
		uint32_t obj = p[0], hdr = p[1];
		uint32_t size = hdr >> 16, op = hdr & 0xffff;
		if (size < 8 || size > evlen) break;
		uint32_t *a = p + 2;
		if (obj == 2 && op == 0) handle_registry_global(a);
		else if (obj == g_xdg_base && op == 0) { /* ping */
			SEND(g_xdg_base, 3, { m32(&m_, a[0]); });
		} else if (obj == xsurf && op == 0) { /* xdg_surface.configure */
			SEND(xsurf, 4, { m32(&m_, a[0]); }); /* ack_configure */
			if (!mapped) attach_and_map();
			else SEND(surf, 6, {}); /* commit */
		} else if (obj == 1 && op == 1) { /* delete_id */
			if (a[0] >= 6000 && a[0] <= 6070) {
				fprintf(stderr, "leaked delete_id(%u)\n", a[0]);
				fflush(stderr);
			}
		} else if (obj == 1 && op == 0) { /* wl_display.error */
			fprintf(stderr, "protocol error obj=%u code=%u\n", a[0], a[1]);
			fflush(stderr);
			died = 1;
		}
		memmove(evbuf, p + size / 4, evlen - size);
		evlen -= size;
		p = evbuf;
	}
}

static uint64_t msec(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000ull + ts.tv_nsec / 1000000;
}

int main(void) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	const char *disp = getenv("WAYLAND_DISPLAY");
	if (!rt || !disp) { fprintf(stderr, "need XDG_RUNTIME_DIR+WAYLAND_DISPLAY\n"); return 1; }
	wfd = socket(AF_UNIX, SOCK_STREAM, 0);
	struct sockaddr_un sa = {0};
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s/%s", rt, disp);
	if (connect(wfd, (void *)&sa, sizeof(sa))) { perror("connect"); return 1; }
	SEND(1, 1, { m32(&m_, 2); }); /* get_registry */

	long delay = env_long("WAYLUSE_TEST_FLOOD_DELAY_MS", 8000);
	uint32_t target = (uint32_t)env_long("WAYLUSE_TEST_FLOOD_TARGET", 6017);
	int batch = (int)env_long("WAYLUSE_TEST_FLOOD_BATCH", 6000);
	long exit_after = env_long("WAYLUSE_TEST_EXIT_MS", 30000);

	uint64_t tmap = 0;
	int flooded = 0;
	while (!died) {
		struct pollfd pfd = { wfd, POLLIN, 0 };
		int timeout = mapped ? 50 : 3000;
		if (poll(&pfd, 1, timeout) < 0) { perror("poll"); return 1; }
		if (pfd.revents & POLLIN) {
			ssize_t n = recv(wfd, evbuf + evlen / 4, sizeof(evbuf) - evlen, 0);
			if (n <= 0) { fprintf(stderr, "compositor closed connection\n"); return 2; }
			evlen += n;
			process_events();
			if (g_compositor && g_xdg_base && g_shm && !surf) create_toplevel();
			if (mapped && !tmap) tmap = msec();
		}
		if (tmap && !flooded && msec() - tmap > (uint64_t)delay) {
			flood_regions(batch, target);
			flooded = 1;
		}
		if (tmap && msec() - tmap > (uint64_t)exit_after) {
			fprintf(stderr, "alive next_id=%u regions=%d\n", next_id, nregions);
			fflush(stderr);
			return 0;
		}
	}
	fprintf(stderr, "died\n");
	fflush(stderr);
	return 2;
}
