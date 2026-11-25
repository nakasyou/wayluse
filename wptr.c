/* wptr - virtual agent pointer overlay for Wayland.
 *
 * Draws Sky-style fake cursors on a layer-shell overlay surface: they
 * sit above all windows but pass every input event straight through
 * (empty input region), so the user's real pointer is never affected.
 * One overlay surface per output; pointers are distinguished by color
 * + number badge; positions glide toward their target for smooth
 * motion.
 *
 * Daemon:    wptr                     (listens on $XDG_RUNTIME_DIR/wptr.ctl)
 * Control:   wptr set <id> <x> <y>    show/move pointer id 0..7
 *            wptr hide <id>           hide one pointer
 *            wptr clear               hide all
 * Coordinates are global compositor coordinates (same space as
 * `wayctl click`).
 *
 * Zero dependencies: the needed Wayland protocol subset is marshaled
 * by hand (same wire format as dump.c).
 */

#define _GNU_SOURCE

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* ---------------- wire marshaling ----------------
 * header: object u32, opcode u16, size u16 */

struct mbuf {
	uint8_t b[512];
	size_t l;
};

static void m32(struct mbuf *m, uint32_t v)
{
	memcpy(m->b + m->l, &v, 4);
	m->l += 4;
}

static void mstr(struct mbuf *m, const char *s)
{
	uint32_t n = (uint32_t)strlen(s) + 1;
	m32(m, n);
	memcpy(m->b + m->l, s, n);
	m->l += n;
	while (m->l & 3)
		m->b[m->l++] = 0;
}

static struct mbuf msg_new(uint32_t obj, uint16_t op)
{
	struct mbuf m = { .l = 0 };
	uint16_t z = 0;
	m32(&m, obj);
	memcpy(m.b + m.l, &op, 2);
	m.l += 2;
	memcpy(m.b + m.l, &z, 2); /* len, patched in msg_send */
	m.l += 2;
	return m;
}

static int wfd = -1;

static void msg_send(struct mbuf *m, int fd)
{
	uint16_t l = (uint16_t)m->l;
	memcpy(m->b + 6, &l, 2);
	struct msghdr mh = { 0 };
	struct iovec io = { m->b, m->l };
	char cbuf[CMSG_SPACE(sizeof(int))] = { 0 };
	mh.msg_iov = &io;
	mh.msg_iovlen = 1;
	if (fd >= 0) {
		mh.msg_control = cbuf;
		mh.msg_controllen = sizeof(cbuf);
		struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
		c->cmsg_level = SOL_SOCKET;
		c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(c), &fd, 4);
	}
	if (getenv("WPTR_DEBUG")) {
		fprintf(stderr, "wptr: send");
		for (size_t i = 0; i < m->l && i < 64; i++)
			fprintf(stderr, " %02x", m->b[i]);
		fprintf(stderr, " fd=%d\n", fd);
	}
	if (sendmsg(wfd, &mh, MSG_NOSIGNAL) < 0) {
		fprintf(stderr, "wptr: compositor gone (%s)\n",
			strerror(errno));
		exit(1);
	}
}

#define SEND(obj, op, ...)                        \
	do {                                     \
		struct mbuf m_ = msg_new(obj, op); \
		__VA_ARGS__;                     \
		msg_send(&m_, -1);               \
	} while (0)

/* ---------------- object registry ---------------- */

enum otype {
	O_DISP, O_REG, O_SHM, O_POOL, O_BUF, O_COMP, O_SURF,
	O_REGION, O_LSH, O_LSURF, O_OUT, O_FRAME,
};

struct obj {
	uint32_t id;
	uint8_t type;
};

static struct obj objs[256];
static int nobj;

static void obj_add(uint32_t id, int type)
{
	if (nobj < 256) {
		objs[nobj].id = id;
		objs[nobj].type = type;
		nobj++;
	}
}

static int obj_type(uint32_t id)
{
	for (int i = 0; i < nobj; i++)
		if (objs[i].id == id)
			return objs[i].type;
	return -1;
}

static uint32_t next_id = 3; /* 1=wl_display, 2=wl_registry */

static uint32_t new_obj(int type)
{
	uint32_t id = next_id++;
	obj_add(id, type);
	return id;
}

/* ---------------- globals / outputs ---------------- */

static uint32_t g_compositor, g_shm, g_lsh;

#define MAXOUT 4
struct output {
	uint32_t wl;     /* wl_output id */
	uint32_t surf;   /* wl_surface id */
	uint32_t lsurf;  /* zwlr_layer_surface_v1 id */
	char name[32];   /* from wl_output.name (v4) */
	int x, y, w, h;  /* logical geometry */
	int mapped;      /* first configure seen */
	uint32_t *px[2]; /* double buffer */
	uint32_t bufid[2];
	uint32_t pool;
	int cur;
	int busy;        /* frame callback in flight */
	uint32_t frame;
	size_t size;     /* bytes per buffer */
};

struct drect {
	int x, y, w, h, on;
};

static struct output outs[MAXOUT];
static int nouts;

/* wl_output globals seen before zxdg_output_manager was bound */
static struct {
	uint32_t name, ver;
} pend_out[MAXOUT];
static int npend;

/* ---------------- pointers ---------------- */

#define MAXPTR 8

struct vptr {
	int on;
	double x, y;   /* current (animated) pos */
	double tx, ty; /* target pos */
};

static struct vptr ptrs[MAXPTR];
static int any_motion, need_draw;

static const uint32_t palette[MAXPTR] = {
	0xffff00ff, /* magenta */
	0xffff8800, /* orange */
	0xff00ddff, /* cyan */
	0xff44ff44, /* lime */
	0xffffdd00, /* yellow */
	0xffff3333, /* red */
	0xff3388ff, /* blue */
	0xffffffff, /* white */
};

/* ---------------- sprite ----------------
 * Paper-plane cursor rendered as a signed-distance field: subtle
 * soft shadow, rounded white edge, flat saturated-blue body.
 * The plane rotates to face its direction of travel; at rest the
 * nose points up-right. A colored numbered badge distinguishes
 * pointers. */

/* Convex kite traced from the real browser-agent-cursor asset in
 * the ChatGPT desktop app (46x48 PNG): nose, tail, left and top
 * corners — rotated so the nose aims NE at rest.  Vertices are at
 * extrapolated sharp corners (centroid origin); the SDF bands below
 * round every corner like the asset. */
static const float arrow[][2] = {
	{ 18.0f, -11.7f },  /* nose tip */
	{ 11.4f, 18.0f },   /* tail bottom */
	{ -14.5f, 2.0f },   /* left corner */
	{ -15.4f, -9.1f },  /* top corner */
};
#define NARROW 4
#define SPRSCALE 0.42f

static float heading[MAXPTR];

/* signed distance to polygon (<0 inside) via winding number */
static float poly_dist(float px, float py, const float (*p)[2], int n)
{
	float dmin = 1e9f;
	int wn = 0;
	for (int i = 0, j = n - 1; i < n; j = i++) {
		float ax = p[j][0], ay = p[j][1];
		float bx = p[i][0], by = p[i][1];
		float ex = bx - ax, ey = by - ay;
		float wx = px - ax, wy = py - ay;
		float t = (wx * ex + wy * ey) / (ex * ex + ey * ey);
		if (t < 0)
			t = 0;
		if (t > 1)
			t = 1;
		float dx = wx - t * ex, dy = wy - t * ey;
		float d2 = dx * dx + dy * dy;
		if (d2 < dmin)
			dmin = d2;
		if (ay <= py) {
			if (by > py && ex * wy - ey * wx > 0)
				wn++;
		} else if (by <= py && ex * wy - ey * wx < 0)
			wn--;
	}
	return wn ? -sqrtf(dmin) : sqrtf(dmin);
}

static float clampf(float v)
{
	return v < 0 ? 0 : v > 1 ? 1 : v;
}

/* premultiplied src-over */
static void blendpx(uint32_t *b, int bw, int bh, int x, int y,
		    uint32_t c, float a)
{
	if (x < 0 || y < 0 || x >= bw || y >= bh || a <= 0)
		return;
	if (a > 1)
		a = 1;
	int sa = (int)(a * ((c >> 24) & 0xff) + 0.5f);
	int inv = 255 - sa;
	uint32_t d = b[y * bw + x];
	int oa = sa + (((d >> 24) & 0xff) * inv >> 8);
	int r = ((((c >> 16) & 0xff) * sa) +
		 (((d >> 16) & 0xff) * inv)) >> 8;
	int g = ((((c >> 8) & 0xff) * sa) +
		 (((d >> 8) & 0xff) * inv)) >> 8;
	int bl = (((c & 0xff) * sa) + ((d & 0xff) * inv)) >> 8;
	b[y * bw + x] = (uint32_t)oa << 24 | (uint32_t)r << 16 |
			(uint32_t)g << 8 | (uint32_t)bl;
}

static const char digits[][16] = {
	"###" "#.#" "#.#" "#.#" "###", /* 0 */
	".#." "##." ".#." ".#." "###", /* 1 */
	"###" "..#" "###" "#.." "###", /* 2 */
	"###" "..#" "##." "..#" "###", /* 3 */
	"#.#" "#.#" "###" "..#" "..#", /* 4 */
	"###" "#.." "###" "..#" "###", /* 5 */
	"###" "#.." "###" "#.#" "###", /* 6 */
	"###" "..#" "..#" ".#." ".#.", /* 7 */
};

static struct drect last[MAXOUT][MAXPTR];

static void draw_ptr(uint32_t *b, int bw, int bh, int gx, int gy, int id)
{
	uint32_t col = palette[id & 7];
	/* rest aim = tip -> body centroid; rotate it onto the heading */
	float cx = 0, cy = 0;
	for (int i = 1; i < NARROW; i++) {
		cx += arrow[i][0];
		cy += arrow[i][1];
	}
	cx /= NARROW - 1;
	cy /= NARROW - 1;
	float th = heading[id] - atan2f(-cy, -cx);
	float c = cosf(th) * SPRSCALE, s = sinf(th) * SPRSCALE;
	float p[NARROW][2];
	int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	for (int i = 0; i < NARROW; i++) {
		p[i][0] = arrow[i][0] * c - arrow[i][1] * s;
		p[i][1] = arrow[i][0] * s + arrow[i][1] * c;
		if (p[i][0] < x0)
			x0 = (int)p[i][0];
		if (p[i][0] > x1)
			x1 = (int)p[i][0];
		if (p[i][1] < y0)
			y0 = (int)p[i][1];
		if (p[i][1] > y1)
			y1 = (int)p[i][1];
	}
	x0 -= 8;
	y0 -= 8;
	x1 += 8;
	y1 += 8;
	for (int y = y0; y <= y1; y++)
		for (int x = x0; x <= x1; x++) {
			float d = poly_dist((float)x, (float)y,
					    (const float (*)[2])p, NARROW);
			/* subtle centered glow, like the real cursor */
			float as = clampf(1.0f - d / 5.0f);
			blendpx(b, bw, bh, gx + x, gy + y, 0xff000000,
				as * as * 0.30f);
			/* white edge: silhouette rounded at +2.8px */
			float ae = clampf(2.8f - d);
			if (ae > 0)
				blendpx(b, bw, bh, gx + x, gy + y,
					0xffffffff, ae);
			/* body: flat saturated blue, band to +1.5px */
			float af = clampf(1.5f - d);
			if (af > 0)
				blendpx(b, bw, bh, gx + x, gy + y,
					0xff0d13fa, af);
		}
	/* id badge only when multiple pointers are on screen */
	int active = 0;
	for (int i = 0; i < MAXPTR; i++)
		active += ptrs[i].on;
	if (active < 2)
		return;
	int bx = gx + (int)(cosf(heading[id]) * 14.0f);
	int by = gy + (int)(sinf(heading[id]) * 14.0f);
	for (int y = -7; y <= 7; y++)
		for (int x = -7; x <= 7; x++) {
			float dc = sqrtf((float)(x * x + y * y));
			blendpx(b, bw, bh, bx + x, by + y, 0xffffffff,
				clampf(5.2f - dc));
			blendpx(b, bw, bh, bx + x, by + y, col,
				clampf(4.0f - dc));
		}
	const char *d = digits[id & 7];
	for (int y = 0; y < 5; y++)
		for (int x = 0; x < 3; x++)
			if (d[y * 3 + x] == '#')
				blendpx(b, bw, bh, bx - 2 + x, by - 2 + y,
					0xff202020, 1.0f);
}

/* ---------------- shm buffers ---------------- */

static void make_pool(struct output *o)
{
	o->size = (size_t)o->w * o->h * 4;
	int fd = (int)syscall(SYS_memfd_create, "wptr", 0);
	if (fd < 0 || ftruncate(fd, (off_t)o->size * 2)) {
		perror("memfd");
		return;
	}
	uint8_t *mem = mmap(NULL, o->size * 2, PROT_READ | PROT_WRITE,
			    MAP_SHARED, fd, 0);
	if (mem == MAP_FAILED) {
		perror("mmap");
		close(fd);
		return;
	}
	o->pool = new_obj(O_POOL);
	struct mbuf mm = msg_new(g_shm, 0); /* wl_shm.create_pool */
	m32(&mm, o->pool);
	m32(&mm, (uint32_t)(o->size * 2));
	msg_send(&mm, fd);
	close(fd);
	for (int k = 0; k < 2; k++) {
		o->px[k] = (uint32_t *)(mem + k * o->size);
		o->bufid[k] = new_obj(O_BUF);
		SEND(o->pool, 0, { /* wl_shm_pool.create_buffer */
			m32(&m_, o->bufid[k]);
			m32(&m_, (uint32_t)(k * o->size));
			m32(&m_, (uint32_t)o->w);
			m32(&m_, (uint32_t)o->h);
			m32(&m_, (uint32_t)o->w * 4);
			m32(&m_, 0); /* ARGB8888: alpha 0 = see-through */
		});
	}
}

/* ---------------- surface ops ---------------- */

static void surf_redraw(struct output *o)
{
	uint32_t *b = o->px[o->cur];
	memset(b, 0, o->size);
	struct drect uni = { 0, 0, 0, 0, 0 };
	int oi = (int)(o - outs);
	for (int i = 0; i < MAXPTR; i++) {
		struct drect *L = &last[oi][i];
		if (ptrs[i].on) {
			int lx = (int)ptrs[i].x - o->x;
			int ly = (int)ptrs[i].y - o->y;
			draw_ptr(b, o->w, o->h, lx, ly, i);
			struct drect r = { lx - 32, ly - 32, 64, 64, 1 };
			if (!uni.on)
				uni = r;
			else {
				int x2 = uni.x + uni.w > r.x + r.w
					? uni.x + uni.w : r.x + r.w;
				int y2 = uni.y + uni.h > r.y + r.h
					? uni.y + uni.h : r.y + r.h;
				uni.x = uni.x < r.x ? uni.x : r.x;
				uni.y = uni.y < r.y ? uni.y : r.y;
				uni.w = x2 - uni.x;
				uni.h = y2 - uni.y;
			}
			*L = r;
		}
		if (L->on && !(ptrs[i].on &&
			       ptrs[i].x - 32 < o->x + o->w &&
			       ptrs[i].x + 32 > o->x &&
			       ptrs[i].y - 32 < o->y + o->h &&
			       ptrs[i].y + 32 > o->y)) {
			/* was drawn on this output, now gone: damage it */
			int x2 = uni.on && uni.x + uni.w > L->x + L->w
				? uni.x + uni.w : L->x + L->w;
			int y2 = uni.on && uni.y + uni.h > L->y + L->h
				? uni.y + uni.h : L->y + L->h;
			if (uni.on) {
				uni.x = uni.x < L->x ? uni.x : L->x;
				uni.y = uni.y < L->y ? uni.y : L->y;
			} else {
				uni.x = L->x;
				uni.y = L->y;
			}
			uni.w = x2 - uni.x;
			uni.h = y2 - uni.y;
			uni.on = 1;
			L->on = 0;
		}
	}
	SEND(o->surf, 1, { /* wl_surface.attach */
		m32(&m_, o->bufid[o->cur]);
		m32(&m_, 0);
		m32(&m_, 0);
	});
	if (uni.on)
		SEND(o->surf, 2, { /* wl_surface.damage */
			m32(&m_, (uint32_t)(uni.x < 0 ? 0 : uni.x));
			m32(&m_, (uint32_t)(uni.y < 0 ? 0 : uni.y));
			m32(&m_, (uint32_t)uni.w);
			m32(&m_, (uint32_t)uni.h);
		});
	else
		SEND(o->surf, 2, {
			m32(&m_, 0); m32(&m_, 0); m32(&m_, 1);
			m32(&m_, 1);
		});
	o->cur ^= 1;
	o->frame = new_obj(O_FRAME);
	SEND(o->surf, 3, { m32(&m_, o->frame); }); /* frame */
	SEND(o->surf, 6, {}); /* commit */
	o->busy = 1;
}

/* ---------------- outputs ---------------- */

static void out_realize(struct output *o)
{
	if (o->surf || !g_lsh || !g_compositor)
		return;
	o->surf = new_obj(O_SURF);
	SEND(g_compositor, 0, { m32(&m_, o->surf); }); /* create_surface */
	o->lsurf = new_obj(O_LSURF);
	SEND(g_lsh, 0, { /* get_layer_surface */
		m32(&m_, o->lsurf);
		m32(&m_, o->surf);
		m32(&m_, o->wl); /* its own output */
		m32(&m_, 3);   /* overlay layer */
		mstr(&m_, "wptr");
	});
	uint32_t reg = new_obj(O_REGION);
	SEND(g_compositor, 1, { m32(&m_, reg); }); /* create_region */
	/* anchor all edges + size 0 = cover the output; exclusive -1 =
	 * reserve nothing; kb interactivity 0; empty input region =
	 * every event falls through to the windows below */
	SEND(o->lsurf, 0, { m32(&m_, 0); m32(&m_, 0); });
	SEND(o->lsurf, 1, { m32(&m_, 15); });
	SEND(o->lsurf, 2, { m32(&m_, (uint32_t)-1); });
	SEND(o->lsurf, 4, { m32(&m_, 0); });
	SEND(o->surf, 5, { m32(&m_, reg); }); /* set_input_region */
	SEND(o->surf, 6, {}); /* commit -> get configure */
}

static void add_output(uint32_t name, uint32_t ver)
{
	if (nouts >= MAXOUT)
		return;
	struct output *o = &outs[nouts++];
	memset(o, 0, sizeof(*o));
	struct mbuf m = msg_new(2, 0); /* wl_registry.bind */
	m32(&m, name);
	mstr(&m, "wl_output");
	m32(&m, ver < 4 ? ver : 4);
	o->wl = new_obj(O_OUT);
	m32(&m, o->wl);
	msg_send(&m, -1);
	out_realize(o);
}

static void bind_global(uint32_t name, const char *iface, uint32_t ver)
{
	uint32_t id = 0;
	if (!strcmp(iface, "wl_compositor"))
		g_compositor = id = new_obj(O_COMP);
	else if (!strcmp(iface, "wl_shm"))
		g_shm = id = new_obj(O_SHM);
	else if (!strcmp(iface, "zwlr_layer_shell_v1"))
		g_lsh = id = new_obj(O_LSH);
	else if (!strcmp(iface, "wl_output")) {
		if (npend < MAXOUT) {
			pend_out[npend].name = name;
			pend_out[npend].ver = ver;
			npend++;
		}
		return;
	} else
		return;
	struct mbuf m = msg_new(2, 0);
	m32(&m, name);
	mstr(&m, iface);
	m32(&m, ver);
	m32(&m, id);
	msg_send(&m, -1);
}

static void drain_outputs(void)
{
	while (npend) {
		npend--;
		add_output(pend_out[npend].name, pend_out[npend].ver);
	}
}

/* niri's zxdg_output_manager_v1 drops the connection on this setup,
 * so logical positions come from `niri msg outputs` instead. */
static int geo_done;

static void geo_query(void)
{
	FILE *f = popen("niri msg outputs 2>/dev/null", "r");
	if (!f) {
		geo_done = 1;
		return;
	}
	char l[256], cur[32] = { 0 };
	while (fgets(l, sizeof(l), f)) {
		char *lp = strstr(l, "Logical position:");
		char *ls = strstr(l, "Logical size:");
		char *op = strstr(l, "Output ");
		if (op) {
			char *a = strrchr(l, '(');
			char *z = strrchr(l, ')');
			if (a && z && z > a) {
				size_t n = (size_t)(z - a - 1);
				if (n > 31)
					n = 31;
				memcpy(cur, a + 1, n);
				cur[n] = 0;
			}
		} else if (lp && cur[0]) {
			int x, y;
			if (sscanf(lp + 17, "%d, %d", &x, &y) == 2)
				for (int i = 0; i < nouts; i++)
					if (!strcmp(outs[i].name, cur)) {
						outs[i].x = x;
						outs[i].y = y;
					}
		} else if (ls && cur[0]) {
			int w, h;
			if (sscanf(ls + 13, "%dx%d", &w, &h) == 2)
				for (int i = 0; i < nouts; i++)
					if (!strcmp(outs[i].name, cur)) {
						outs[i].w = w;
						outs[i].h = h;
					}
		}
	}
	pclose(f);
	geo_done = 1;
}

/* ---------------- event dispatch ---------------- */

static uint8_t evbuf[1 << 20];
static size_t evlen;

static uint32_t ev32(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}

static void on_event(uint32_t obj, uint16_t op, const uint8_t *b,
		     uint32_t blen)
{
	switch (obj_type(obj)) {
	case O_DISP:
		if (op == 0)
			fprintf(stderr,
				"wptr: wl_display.error obj=%u code=%u\n",
				ev32(b), ev32(b + 4));
		else if (op == 1 && blen >= 4) {
			uint32_t d = ev32(b);
			for (int i = 0; i < nobj; i++)
				if (objs[i].id == d) {
					objs[i] = objs[--nobj];
					break;
				}
		}
		break;
	case O_REG:
		if (op == 0 && blen >= 12) {
			uint32_t name = ev32(b);
			uint32_t il = ev32(b + 4);
			char iname[64];
			if (il > 63)
				il = 63;
			memcpy(iname, b + 8, il - 1);
			iname[il - 1] = 0;
			uint32_t off = 8 + ((il + 3) & ~3u);
			uint32_t ver = off + 4 <= blen ? ev32(b + off) : 1;
			bind_global(name, iname, ver);
		}
		break;
	case O_OUT:
		for (int i = 0; i < nouts; i++) {
			struct output *o = &outs[i];
			if (o->wl != obj)
				continue;
			if (op == 4 && blen >= 4) { /* name (v4) */
				uint32_t sl = ev32(b);
				if (sl > 31)
					sl = 31;
				memcpy(o->name, b + 4, sl);
				o->name[sl ? sl - 1 : 0] = 0;
			}
		}
		break;
	case O_LSURF:
		for (int i = 0; i < nouts; i++) {
			struct output *o = &outs[i];
			if (o->lsurf != obj)
				continue;
			if (op == 0 && blen >= 4) { /* configure */
				SEND(o->lsurf, 6, { m32(&m_, ev32(b)); });
				if (blen >= 12) {
					int w = (int)ev32(b + 4);
					int h = (int)ev32(b + 8);
					if (w && h) {
						o->w = w;
						o->h = h;
					}
				}
				if (!o->pool)
					make_pool(o);
				o->mapped = 1;
				surf_redraw(o);
			} else if (op == 1)
				o->mapped = 0;
		}
		break;
	case O_FRAME:
		for (int i = 0; i < nouts; i++)
			if (outs[i].frame == obj) {
				outs[i].frame = 0;
				outs[i].busy = 0;
			}
		break;
	default:
		break;
	}
	(void)blen;
}

static void wl_read(void)
{
	char cbuf[CMSG_SPACE(16 * sizeof(int))];
	struct iovec io = { evbuf + evlen, sizeof(evbuf) - evlen };
	struct msghdr mh = { 0 };
	mh.msg_iov = &io;
	mh.msg_iovlen = 1;
	mh.msg_control = cbuf;
	mh.msg_controllen = sizeof(cbuf);
	ssize_t n = recvmsg(wfd, &mh, 0);
	if (n <= 0) {
		fprintf(stderr, "wptr: compositor closed\n");
		exit(0);
	}
	if (getenv("WPTR_DEBUG")) {
		fprintf(stderr, "wptr: recv");
		for (ssize_t i = 0; i < n && i < 1024; i++)
			fprintf(stderr, " %02x",
				(uint8_t)evbuf[evlen + i]);
		fprintf(stderr, "\n");
	}
	evlen += (size_t)n;
	size_t off = 0;
	while (evlen - off >= 8) {
		uint32_t obj = ev32(evbuf + off);
		uint16_t op = evbuf[off + 4] | evbuf[off + 5] << 8;
		uint32_t sz = evbuf[off + 6] | evbuf[off + 7] << 8;
		if (sz < 8 || sz > evlen - off)
			break;
		on_event(obj, op, evbuf + off + 8, sz - 8);
		off += sz;
	}
	evlen -= off;
	memmove(evbuf, evbuf + off, evlen);
}

/* ---------------- ctl socket ---------------- */

static int cfd;

static void ctl_setup(void)
{
	const char *rt = getenv("XDG_RUNTIME_DIR");
	char path[108];
	snprintf(path, sizeof(path), "%s/wptr.ctl", rt);
	unlink(path);
	cfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strcpy(a.sun_path, path);
	if (bind(cfd, (struct sockaddr *)&a, sizeof(a)) < 0 ||
	    listen(cfd, 4) < 0) {
		perror(path);
		exit(1);
	}
	fprintf(stderr, "wptr: ctl=%s\n", path);
}

static void ctl_cmd(char *l)
{
	char *cmd = strtok(l, " \t\n");
	if (!cmd)
		return;
	need_draw = 1;
	if (!strcmp(cmd, "set")) {
		char *i = strtok(NULL, " \t\n");
		char *x = strtok(NULL, " \t\n");
		char *y = strtok(NULL, " \t\n");
		if (i && x && y) {
			int id = atoi(i) & 7;
			double nx = atof(x), ny = atof(y);
			if (!ptrs[id].on) {
				ptrs[id].x = nx;
				ptrs[id].y = ny;
				ptrs[id].on = 1;
				heading[id] = -0.53f; /* rest pose: nose up-right */
			}
			if (ptrs[id].tx != nx || ptrs[id].ty != ny)
				any_motion = 1;
			ptrs[id].tx = nx;
			ptrs[id].ty = ny;
		}
	} else if (!strcmp(cmd, "hide")) {
		char *i = strtok(NULL, " \t\n");
		if (i)
			ptrs[atoi(i) & 7].on = 0;
	} else if (!strcmp(cmd, "clear")) {
		for (int i = 0; i < MAXPTR; i++)
			ptrs[i].on = 0;
	}
}

static void ctl_read(void)
{
	int s = accept(cfd, NULL, NULL);
	if (s < 0)
		return;
	char buf[256];
	ssize_t n = read(s, buf, sizeof(buf) - 1);
	if (n > 0) {
		buf[n] = 0;
		ctl_cmd(buf);
	}
	write(s, "ok\n", 3);
	close(s);
}

/* ---------------- client mode ---------------- */

static int client(int argc, char **argv)
{
	const char *rt = getenv("XDG_RUNTIME_DIR");
	char p[108];
	snprintf(p, sizeof(p), "%s/wptr.ctl", rt);
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strcpy(a.sun_path, p);
	if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
		perror(p);
		return 1;
	}
	char line[256];
	size_t off = 0;
	for (int i = 1; i < argc; i++)
		off += snprintf(line + off, sizeof(line) - off, "%s%s",
				i > 1 ? " " : "", argv[i]);
	line[off++] = '\n';
	if (write(fd, line, off) != (ssize_t)off) {
		perror("write");
		return 1;
	}
	char rb[64];
	ssize_t n = read(fd, rb, sizeof(rb));
	if (n > 0)
		fwrite(rb, 1, (size_t)n, stdout);
	close(fd);
	return 0;
}

/* ---------------- main ---------------- */

static void animate(void)
{
	int moved = 0;
	for (int i = 0; i < MAXPTR; i++) {
		if (!ptrs[i].on)
			continue;
		double dx = ptrs[i].tx - ptrs[i].x;
		double dy = ptrs[i].ty - ptrs[i].y;
		if (fabs(dx) < 0.5 && fabs(dy) < 0.5) {
			ptrs[i].x = ptrs[i].tx;
			ptrs[i].y = ptrs[i].ty;
			continue;
		}
		heading[i] = atan2(dy, dx);
		ptrs[i].x += dx * 0.30;
		ptrs[i].y += dy * 0.30;
		moved = 1;
	}
	any_motion = moved;
	if (!moved && !need_draw)
		return;
	need_draw = 0;
	for (int i = 0; i < nouts; i++)
		if (outs[i].mapped && !outs[i].busy)
			surf_redraw(&outs[i]);
}

int main(int argc, char **argv)
{
	if (argc > 1)
		return client(argc, argv);

	const char *rt = getenv("XDG_RUNTIME_DIR");
	const char *disp = getenv("WAYLAND_DISPLAY");
	char p[108];
	if (!disp)
		disp = "wayland-0";
	if (disp[0] == '/')
		snprintf(p, sizeof(p), "%s", disp);
	else
		snprintf(p, sizeof(p), "%s/%s", rt, disp);
	wfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strcpy(a.sun_path, p);
	if (connect(wfd, (struct sockaddr *)&a, sizeof(a)) < 0) {
		perror(p);
		return 1;
	}

	obj_add(1, O_DISP);
	SEND(1, 1, { m32(&m_, 2); }); /* get_registry */
	obj_add(2, O_REG);

	ctl_setup();

	for (;;) {
		struct pollfd pf[2] = {
			{ wfd, POLLIN, 0 },
			{ cfd, POLLIN, 0 },
		};
		int ms = any_motion ? 8 : -1;
		if (poll(pf, 2, ms) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (pf[0].revents)
			wl_read();
		if (pf[1].revents)
			ctl_read();
		drain_outputs();
		for (int i = 0; i < nouts; i++)
			out_realize(&outs[i]); /* no-op once realized */
		if (!geo_done && nouts > 0) {
			int all = 1;
			for (int i = 0; i < nouts; i++)
				if (!outs[i].name[0])
					all = 0;
			if (all)
				geo_query();
		}
		if (any_motion || need_draw)
			animate();
	}
	return 0;
}
