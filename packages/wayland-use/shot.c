/* shot - screen capture on a private upstream Wayland connection.
 *
 * The proxy opens its own socket to the compositor, binds wl_shm,
 * wl_output and whichever capture protocol exists, then drives one
 * capture job at a time:
 *   zwlr_screencopy_unstable_v1:  capture_output -> buffer -> copy -> ready
 *   ext_image_copy_capture_v1:    create_source -> create_session -> done
 *                                 -> create_frame -> attach/damage/capture
 *                                 -> ready
 * Buffers are anonymous memfd shm; frames land in PNG files written by
 * a built-in encoder: DEFLATE through a dlopen'd libz when one is
 * present, zlib stored blocks otherwise. Either way there are no
 * link-time dependencies.
 */

#define _GNU_SOURCE

#include "shot.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAXOUT 8
#define MAXFMT 8
#define JOB_MS 10000

enum otype {
	T_NONE, T_REG, T_SYNC, T_OUT, T_WLR_FRAME, T_SESSION, T_EXT_FRAME,
	T_SOURCE, T_POOL, T_BUF, T_OTHER,
};

struct sobj {
	uint32_t id;
	uint8_t type;
};

struct soutput {
	uint32_t id;
	char name[40];
};

struct shot {
	int fd;
	int dead;
	uint32_t next_id;
	struct sobj objs[96];
	int nobj;
	uint32_t registry, sync_cb;
	int ready;
	uint8_t in[16384];
	size_t in_len;

	uint32_t shm_name, shm_ver, shm;
	uint32_t wlr_name, wlr_ver, wlr_mgr;
	uint32_t esrc_name, ext_name, esrc_mgr, ext_mgr;
	struct soutput outs[MAXOUT];
	int nouts;

	int busy;
	char path[256];
	char files[2048];
	size_t files_len;
	int out_idx;
	uint32_t frame, session, source, pool, buf;
	int proto; /* 1 = wlr, 2 = ext */
	uint32_t fmt, w, h, stride;
	uint32_t shm_fmts[MAXFMT];
	int nshm_fmts, got_buffer, ext_done, transform, yinvert;
	uint8_t *map;
	size_t mapsz;
	int memfd;
	double deadline;
	shot_done_fn done;
	void *done_ctx;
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

static int obj_type(struct shot *s, uint32_t id)
{
	for (int i = 0; i < s->nobj; i++)
		if (s->objs[i].id == id)
			return s->objs[i].type;
	return T_NONE;
}

static void obj_drop(struct shot *s, uint32_t id)
{
	for (int i = 0; i < s->nobj; i++)
		if (s->objs[i].id == id) {
			s->objs[i] = s->objs[--s->nobj];
			return;
		}
}

static uint32_t obj_new(struct shot *s, int type)
{
	uint32_t id = s->next_id++;
	if (s->nobj < (int)(sizeof(s->objs) / sizeof(s->objs[0]))) {
		s->objs[s->nobj].id = id;
		s->objs[s->nobj].type = (uint8_t)type;
		s->nobj++;
	}
	return id;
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

static int msg_send(struct shot *s, uint32_t obj, uint16_t op,
		    const uint32_t *args, int nargs, int fd)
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
	struct msghdr mh = { 0 };
	struct iovec io = { m.b, m.l };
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
	ssize_t n;
	do {
		n = sendmsg(s->fd, &mh, MSG_NOSIGNAL | MSG_DONTWAIT);
	} while (n < 0 && errno == EINTR);
	if (n != (ssize_t)m.l) {
		s->dead = 1;
		return -1;
	}
	return 0;
}

static int bind_global(struct shot *s, uint32_t name, const char *iface,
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

/* ---------------- PNG writer (zlib stored blocks) ---------------- */

static uint32_t crc_table[256];
static int crc_ready;

static uint32_t crc32_png(uint32_t crc, const uint8_t *p, size_t n)
{
	if (!crc_ready) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++)
				c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
			crc_table[i] = c;
		}
		crc_ready = 1;
	}
	crc = ~crc;
	while (n--)
		crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
	return ~crc;
}

static int png_chunk(FILE *f, const char type[4], const uint8_t *data,
		     size_t len)
{
	uint8_t hdr[8];
	uint32_t l = (uint32_t)len;
	hdr[0] = l >> 24; hdr[1] = l >> 16; hdr[2] = l >> 8; hdr[3] = l;
	memcpy(hdr + 4, type, 4);
	if (fwrite(hdr, 1, 8, f) != 8)
		return -1;
	if (len && fwrite(data, 1, len, f) != len)
		return -1;
	uint32_t crc = crc32_png(0, (const uint8_t *)type, 4);
	crc = ~crc;
	uint8_t *q = (uint8_t *)data;
	for (size_t i = 0; i < len; i++)
		crc = crc_table[(crc ^ q[i]) & 0xff] ^ (crc >> 8);
	crc = ~crc;
	uint8_t cb[4] = { crc >> 24, crc >> 16, crc >> 8, crc };
	return fwrite(cb, 1, 4, f) != 4 ? -1 : 0;
}

static uint32_t adler32_png(const uint8_t *p, size_t n)
{
	uint32_t a = 1, b = 0;
	while (n) {
		size_t block = n < 5552 ? n : 5552;
		n -= block;
		while (block--) {
			a += *p++;
			b += a;
		}
		a %= 65521;
		b %= 65521;
	}
	return (b << 16) | a;
}

/* Wrap scan in a zlib stream of stored blocks. *out is malloc'd. */
static int zlib_store(const uint8_t *scan, size_t raw, uint8_t **out,
		      size_t *outlen)
{
	uint8_t *z = malloc(raw + raw / 65535 * 5 + 11);
	if (!z)
		return -1;
	uint8_t *o = z;
	*o++ = 0x78; /* zlib: 32K window, stored */
	*o++ = 0x01;
	size_t left = raw;
	const uint8_t *p = scan;
	while (left) {
		uint16_t n = left > 65535 ? 65535 : (uint16_t)left;
		left -= n;
		*o++ = left == 0 ? 1 : 0;
		*o++ = n & 0xff;
		*o++ = n >> 8;
		uint16_t nn = ~n;
		*o++ = nn & 0xff;
		*o++ = nn >> 8;
		memcpy(o, p, n);
		o += n;
		p += n;
	}
	uint32_t ad = adler32_png(scan, raw);
	*o++ = ad >> 24; *o++ = ad >> 16; *o++ = ad >> 8; *o++ = ad;
	*out = z;
	*outlen = (size_t)(o - z);
	return 0;
}

/* ---------------- DEFLATE through a dlopen'd libz ----------------
 *
 * Same runtime-resolution pattern as dmabuf_read's libgbm: the
 * binary keeps no link-time dependency, and systems without libz
 * fall back to the stored encoder above. The z_stream layout is
 * zlib's stable public ABI.
 */
struct z_stream_png {
	uint8_t *next_in;
	uint32_t avail_in;
	size_t total_in;
	uint8_t *next_out;
	uint32_t avail_out;
	size_t total_out;
	char *msg;
	void *state;
	void *zalloc, *zfree, *opaque;
	int data_type;
	size_t adler;
	size_t reserved;
};

static struct {
	void *lib;
	int tried;
	const char *(*version)(void);
	int (*init)(struct z_stream_png *, int, int, int, int, int,
		    const char *, int);
	int (*deflate)(struct z_stream_png *, int);
	int (*end)(struct z_stream_png *);
} z;

static int zlib_load(void)
{
	if (z.tried)
		return z.lib != NULL;
	z.tried = 1;
	static const char *names[] = { "libz.so.1", "libz.so" };
	for (size_t i = 0; i < sizeof(names) / sizeof(*names) && !z.lib; i++)
		z.lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
	if (!z.lib)
		return 0;
#define ZSYM(n, field) do { \
		union { void *p; typeof(z.field) f; } u = \
			{ dlsym(z.lib, n) }; \
		if (!u.p) { dlclose(z.lib); z.lib = NULL; return 0; } \
		z.field = u.f; \
	} while (0)
	ZSYM("zlibVersion", version);
	ZSYM("deflateInit2_", init);
	ZSYM("deflate", deflate);
	ZSYM("deflateEnd", end);
#undef ZSYM
	return 1;
}

/* Compress scan into a zlib stream with DEFLATE. *out is malloc'd.
 * Returns -1 when libz is unavailable or compression fails. */
static int zlib_deflate(const uint8_t *scan, size_t raw, uint8_t **out,
			size_t *outlen)
{
	if (raw > 0x3fffffffu || !zlib_load())
		return -1;
	struct z_stream_png zs;
	memset(&zs, 0, sizeof(zs));
	/* level 6, DEFLATED, 15 window bits (zlib wrapper), default
	 * strategy: the stream carries its own header and adler32. */
	if (z.init(&zs, 6, 8, 15, 8, 0, z.version(), (int)sizeof(zs)))
		return -1;
	size_t cap = raw + raw / 8 + 4096;
	uint8_t *buf = malloc(cap);
	if (!buf) {
		z.end(&zs);
		return -1;
	}
	zs.next_in = (uint8_t *)scan;
	zs.avail_in = (uint32_t)raw;
	zs.next_out = buf;
	zs.avail_out = (uint32_t)(cap > 0x3fffffffu ? 0x3fffffffu : cap);
	int ret;
	do {
		if (!zs.avail_out) {
			size_t used = (size_t)(zs.next_out - buf);
			uint8_t *nb = realloc(buf, cap * 2);
			if (!nb) {
				free(buf);
				z.end(&zs);
				return -1;
			}
			buf = nb;
			zs.next_out = buf + used;
			zs.avail_out = (uint32_t)(cap > 0x3fffffffu
						  ? 0x3fffffffu : cap);
			cap *= 2;
		}
		ret = z.deflate(&zs, 4 /* Z_FINISH */);
	} while (ret == 0 /* Z_OK */);
	size_t total = zs.total_out;
	z.end(&zs);
	if (ret != 1 /* Z_STREAM_END */) {
		free(buf);
		return -1;
	}
	*out = buf;
	*outlen = total;
	return 0;
}

/* RGB rows, stride bytes, no alpha. */
int shot_write_png(const char *path, const uint8_t *rgb, uint32_t w,
		   uint32_t h, uint32_t stride)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return -1;
	static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
	uint8_t ihdr[13] = { w >> 24, w >> 16, w >> 8, w,
			     h >> 24, h >> 16, h >> 8, h,
			     8, 2, 0, 0, 0 };
	size_t raw = (size_t)h * (1 + (size_t)w * 3);
	uint8_t *scan = malloc(raw);
	uint8_t *z = NULL;
	size_t zlen = 0;
	int bad = !scan;
	if (!bad) {
		uint8_t *d = scan;
		for (uint32_t y = 0; y < h; y++) {
			*d++ = 0;
			memcpy(d, rgb + y * stride, w * 3);
			d += w * 3;
		}
		if (zlib_deflate(scan, raw, &z, &zlen) &&
		    zlib_store(scan, raw, &z, &zlen))
			bad = 1;
		if (!bad &&
		    (fwrite(sig, 1, 8, f) != 8 ||
		     png_chunk(f, "IHDR", ihdr, sizeof(ihdr)) ||
		     png_chunk(f, "IDAT", z, zlen)))
			bad = 1;
	}
	free(scan);
	free(z);
	if (!bad && png_chunk(f, "IEND", NULL, 0))
		bad = 1;
	if (fclose(f) != 0)
		bad = 1;
	if (bad) {
		if (!errno)
			errno = EIO;
		return -1;
	}
	return 0;
}

/* ---------------- job state machine ---------------- */

static void job_reply(struct shot *s, int ok, const char *msg)
{
	shot_done_fn done = s->done;
	void *ctx = s->done_ctx;
	s->done = NULL;
	s->done_ctx = NULL;
	s->busy = 0;
	if (done)
		done(ctx, ok, msg);
}

static void frame_cleanup(struct shot *s)
{
	if (s->frame && s->proto == 1) {
		if (s->wlr_ver >= 3)
			msg_send(s, s->frame, 1, NULL, 0, -1); /* frame.destroy */
		obj_drop(s, s->frame);
	}
	if (s->frame && s->proto == 2) {
		msg_send(s, s->frame, 0, NULL, 0, -1); /* frame.destroy */
		obj_drop(s, s->frame);
	}
	s->frame = 0;
	if (s->session) {
		msg_send(s, s->session, 1, NULL, 0, -1); /* session.destroy */
		obj_drop(s, s->session);
		s->session = 0;
	}
	if (s->source) {
		msg_send(s, s->source, 0, NULL, 0, -1); /* source.destroy */
		obj_drop(s, s->source);
		s->source = 0;
	}
	if (s->buf) {
		msg_send(s, s->buf, 0, NULL, 0, -1); /* wl_buffer.destroy */
		obj_drop(s, s->buf);
		s->buf = 0;
	}
	if (s->pool) {
		msg_send(s, s->pool, 1, NULL, 0, -1); /* wl_shm_pool.destroy */
		obj_drop(s, s->pool);
		s->pool = 0;
	}
	if (s->map) {
		munmap(s->map, s->mapsz);
		s->map = NULL;
	}
	if (s->memfd >= 0) {
		close(s->memfd);
		s->memfd = -1;
	}
}

static int fmt_known(uint32_t f)
{
	/* ARGB8888, XRGB8888, ABGR8888, XBGR8888 */
	return f == 0 || f == 1 || f == 0x34324241 || f == 0x34324258;
}

static void job_fail(struct shot *s, const char *msg)
{
	frame_cleanup(s);
	snprintf(s->err, sizeof(s->err), "err %s\n", msg);
	job_reply(s, 0, s->err);
}

static void out_path(struct shot *s, int idx, char *dst, size_t cap)
{
	const char *base = s->path;
	char tmp[224];
	if (s->nouts > 1) {
		size_t bl = strlen(base);
		if (bl >= sizeof(tmp))
			bl = sizeof(tmp) - 1;
		memcpy(tmp, base, bl);
		tmp[bl] = 0;
		char *dot = strrchr(tmp, '.');
		const char *name = s->outs[idx].name[0] ? s->outs[idx].name : "out";
		char clean[32];
		size_t n = 0;
		for (const char *p = name; *p && n < sizeof(clean) - 1; p++)
			if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
			    (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')
				clean[n++] = *p;
		clean[n] = 0;
		if (dot)
			snprintf(dst, cap, "%.*s-%s%s", (int)(dot - tmp), tmp,
				 clean, dot);
		else
			snprintf(dst, cap, "%s-%s", tmp, clean);
	} else {
		snprintf(dst, cap, "%s", base);
	}
}

static int frame_buffer_alloc(struct shot *s)
{
	uint64_t need = (uint64_t)s->stride * s->h;
	if (!s->w || !s->h || !s->stride || !fmt_known(s->fmt) || need > 1u << 31)
		return -1;
	int fd = memfd_create("wayluse-shot", MFD_CLOEXEC);
	if (fd < 0)
		return -1;
	if (ftruncate(fd, (off_t)need) < 0) {
		close(fd);
		return -1;
	}
	uint8_t *m = mmap(NULL, need, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) {
		close(fd);
		return -1;
	}
	s->map = m;
	s->mapsz = need;
	s->memfd = fd;
	s->pool = obj_new(s, T_POOL);
	s->buf = obj_new(s, T_BUF);
	uint32_t pool_args[] = { s->pool, (uint32_t)need };
	uint32_t bargs[] = { s->buf, 0, s->w, s->h, s->stride, s->fmt };
	if (msg_send(s, s->shm, 0, pool_args, 2, fd) ||
	    msg_send(s, s->pool, 0, bargs, 6, -1))
		return -1;
	return 0;
}

static void start_output(struct shot *s)
{
	s->frame = s->session = s->source = s->pool = s->buf = 0;
	s->fmt = s->w = s->h = s->stride = 0;
	s->nshm_fmts = s->got_buffer = s->ext_done = s->transform = s->yinvert = 0;
	s->map = NULL;
	s->memfd = -1;
	s->proto = s->wlr_mgr ? 1 : 2;
	s->deadline = now_ms() + JOB_MS;
	uint32_t out = s->outs[s->out_idx].id;
	if (s->proto == 1) {
		s->frame = obj_new(s, T_WLR_FRAME);
		uint32_t a[] = { s->frame, 1, out }; /* overlay_cursor=1 */
		msg_send(s, s->wlr_mgr, 0, a, 3, -1);
	} else {
		s->source = obj_new(s, T_SOURCE);
		uint32_t sa[] = { s->source, out };
		if (msg_send(s, s->esrc_mgr, 0, sa, 2, -1)) {
			job_fail(s, "create_source failed");
			return;
		}
		s->session = obj_new(s, T_SESSION);
		uint32_t se[] = { s->session, s->source, 1 }; /* paint_cursors */
		msg_send(s, s->ext_mgr, 0, se, 3, -1);
	}
}

static void finish_output(struct shot *s)
{
	/* Convert the mapped buffer to RGB and write the PNG. */
	uint32_t bw = s->w, bh = s->h;
	int swap = s->proto == 2 && (s->transform & 1);
	uint32_t ow = swap ? bh : bw, oh = swap ? bw : bh;
	uint8_t *rgb = malloc((size_t)ow * oh * 3);
	if (!rgb) {
		job_fail(s, "out of memory");
		return;
	}
	for (uint32_t y = 0; y < oh; y++) {
		for (uint32_t x = 0; x < ow; x++) {
			uint32_t sx = x, sy = y;
			if (s->proto == 2) {
				switch (s->transform) {
				case 1: sx = bw - 1 - y; sy = x; break;
				case 2: sx = bw - 1 - x; sy = bh - 1 - y; break;
				case 3: sx = y; sy = bh - 1 - x; break;
				case 4: sx = bw - 1 - x; sy = y; break;
				case 5: sx = bw - 1 - y; sy = bh - 1 - x; break;
				case 6: sx = x; sy = bh - 1 - y; break;
				case 7: sx = y; sy = x; break;
				}
			} else if (s->yinvert) {
				sy = bh - 1 - y;
			}
			const uint8_t *row = s->map + (size_t)sy * s->stride;
			uint32_t px = le32(row + sx * 4);
			uint8_t *d = rgb + ((size_t)y * ow + x) * 3;
			if (s->fmt == 0 || s->fmt == 1) { /* ARGB/XRGB: B,G,R */
				d[0] = px >> 16;
				d[1] = px >> 8;
				d[2] = px;
			} else { /* ABGR/XBGR: R,G,B */
				d[0] = px;
				d[1] = px >> 8;
				d[2] = px >> 16;
			}
		}
	}
	char dst[sizeof(s->path) + 48];
	out_path(s, s->out_idx, dst, sizeof(dst));
	int bad = shot_write_png(dst, rgb, ow, oh, ow * 3);
	free(rgb);
	if (bad) {
		char msg[sizeof(s->path) + 96];
		snprintf(msg, sizeof(msg), "write %s: %s", dst,
			 strerror(errno));
		job_fail(s, msg);
		return;
	}
	size_t n = strlen(dst);
	if (s->files_len + n + 2 < sizeof(s->files))
		s->files_len += snprintf(s->files + s->files_len,
					 sizeof(s->files) - s->files_len,
					 "%s%s", s->files_len ? " " : "", dst);
	frame_cleanup(s);
	if (++s->out_idx < s->nouts) {
		start_output(s);
		return;
	}
	char ok[sizeof(s->files) + 8];
	snprintf(ok, sizeof(ok), "ok %s\n", s->files);
	job_reply(s, 1, ok);
}

static void frame_advance(struct shot *s, uint32_t obj, uint16_t op,
			  const uint8_t *m, uint32_t size)
{
	(void)size;
	int type = obj_type(s, obj);
	if (type == T_WLR_FRAME) {
		switch (op) {
		case 0: /* buffer: format, w, h, stride */
			if (size < 24)
				break;
			if (!s->got_buffer++) {
				s->fmt = le32(m + 8);
				s->w = le32(m + 12);
				s->h = le32(m + 16);
				s->stride = le32(m + 20);
			}
			if (s->wlr_ver < 3 && !s->buf)
				goto alloc_copy;
			break;
		case 1: /* flags */
			s->yinvert = le32(m + 8) & 1;
			break;
		case 2: /* ready */
			finish_output(s);
			break;
		case 3: /* failed */
			job_fail(s, "compositor could not copy the frame");
			break;
		case 6: /* buffer_done (v3) */
alloc_copy:
			if (frame_buffer_alloc(s) ||
			    msg_send(s, s->frame, 0, &s->buf, 1, -1))
				job_fail(s, "could not allocate a frame buffer");
			break;
		}
		return;
	}
	if (type == T_SESSION) {
		switch (op) {
		case 0: /* buffer_size */
			if (size < 16)
				break;
			s->w = le32(m + 8);
			s->h = le32(m + 12);
			break;
		case 1: /* shm_format */
			if (size < 12)
				break;
			if (s->nshm_fmts < MAXFMT)
				s->shm_fmts[s->nshm_fmts++] = le32(m + 8);
			break;
		case 4: /* done */ {
			s->ext_done = 1;
			s->fmt = 0xffffffff;
			for (int i = 0; i < s->nshm_fmts; i++)
				if (s->shm_fmts[i] == 1) s->fmt = 1;
			if (s->fmt == 0xffffffff)
				for (int i = 0; i < s->nshm_fmts; i++)
					if (fmt_known(s->shm_fmts[i]))
						s->fmt = s->shm_fmts[i];
			if (!s->w || !s->h || !fmt_known(s->fmt)) {
				job_fail(s, "no usable shm format offered");
				return;
			}
			s->stride = s->w * 4;
			if (frame_buffer_alloc(s)) {
				job_fail(s, "could not allocate a frame buffer");
				return;
			}
			s->frame = obj_new(s, T_EXT_FRAME);
			uint32_t fa[] = { s->frame };
			uint32_t db[] = { 0, 0, s->w, s->h };
			if (msg_send(s, s->session, 0, fa, 1, -1) ||
			    msg_send(s, s->frame, 1, &s->buf, 1, -1) ||
			    msg_send(s, s->frame, 2, db, 4, -1) ||
			    msg_send(s, s->frame, 3, NULL, 0, -1))
				job_fail(s, "capture request failed");
			break;
		}
		case 5: /* stopped */
			job_fail(s, "capture session stopped");
			break;
		}
		return;
	}
	if (type == T_EXT_FRAME) {
		switch (op) {
		case 0: /* transform */
			s->transform = le32(m + 8);
			break;
		case 3: /* ready */
			finish_output(s);
			break;
		case 4: /* failed */
			job_fail(s, "compositor could not copy the frame");
			break;
		}
		return;
	}
}

/* ---------------- public API ---------------- */

int shot_fd(const struct shot *s) { return s ? s->fd : -1; }
int shot_ready(const struct shot *s) { return s && s->ready; }
int shot_busy(const struct shot *s) { return s && s->busy; }
int shot_dead(const struct shot *s) { return !s || s->dead; }
int shot_supported(const struct shot *s)
{
	return s && s->shm && (s->wlr_mgr || (s->esrc_mgr && s->ext_mgr));
}

int shot_timeout_ms(const struct shot *s)
{
	if (!s || !s->busy)
		return -1;
	double left = s->deadline - now_ms();
	return left <= 0 ? 0 : (int)left + 1;
}

struct shot *shot_connect(const char *path)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return NULL;
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(addr.sun_path)) {
		close(fd);
		errno = ENAMETOOLONG;
		return NULL;
	}
	strcpy(addr.sun_path, path);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		int error = errno;
		close(fd);
		errno = error;
		return NULL;
	}
	int fl = fcntl(fd, F_GETFL);
	fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	struct shot *s = calloc(1, sizeof(*s));
	if (!s) {
		close(fd);
		return NULL;
	}
	s->fd = fd;
	s->next_id = 2;
	s->memfd = -1;
	s->registry = obj_new(s, T_REG);
	uint32_t a[] = { s->registry };
	if (msg_send(s, 1, 1, a, 1, -1)) {
		shot_free(s);
		return NULL;
	}
	s->sync_cb = obj_new(s, T_SYNC);
	uint32_t b[] = { s->sync_cb };
	msg_send(s, 1, 0, b, 1, -1);
	return s;
}

static void registry_global(struct shot *s, const uint8_t *m, uint32_t size)
{
	uint32_t name = le32(m + 8), slen = le32(m + 12);
	size_t padded = ((size_t)slen + 3) & ~(size_t)3;
	if (!slen || padded > size - 20 || m[16 + slen - 1])
		return;
	const char *iface = (const char *)m + 16;
	uint32_t ver = le32(m + 16 + padded);
	if (!strcmp(iface, "wl_shm")) {
		s->shm_name = name;
		s->shm_ver = ver;
	} else if (!strcmp(iface, "wl_output")) {
		if (s->nouts < MAXOUT) {
			uint32_t id = obj_new(s, T_OUT);
			if (bind_global(s, name, "wl_output", ver < 4 ? ver : 4, id) == 0) {
				s->outs[s->nouts].id = id;
				s->nouts++;
			} else {
				obj_drop(s, id);
			}
		}
	} else if (!strcmp(iface, "zwlr_screencopy_manager_v1")) {
		s->wlr_name = name;
		s->wlr_ver = ver < 3 ? ver : 3;
	} else if (!strcmp(iface, "ext_output_image_capture_source_manager_v1")) {
		s->esrc_name = name;
	} else if (!strcmp(iface, "ext_image_copy_capture_manager_v1")) {
		s->ext_name = name;
	}
}

static void registry_done(struct shot *s)
{
	if (s->shm_name) {
		s->shm = obj_new(s, T_OTHER);
		if (bind_global(s, s->shm_name, "wl_shm", 1, s->shm))
			s->shm = 0;
	}
	if (s->wlr_name) {
		s->wlr_mgr = obj_new(s, T_OTHER);
		if (bind_global(s, s->wlr_name, "zwlr_screencopy_manager_v1",
				s->wlr_ver, s->wlr_mgr))
			s->wlr_mgr = 0;
	}
	if (s->esrc_name) {
		s->esrc_mgr = obj_new(s, T_OTHER);
		if (bind_global(s, s->esrc_name,
				"ext_output_image_capture_source_manager_v1", 1,
				s->esrc_mgr))
			s->esrc_mgr = 0;
	}
	if (s->ext_name) {
		s->ext_mgr = obj_new(s, T_OTHER);
		if (bind_global(s, s->ext_name,
				"ext_image_copy_capture_manager_v1", 1,
				s->ext_mgr))
			s->ext_mgr = 0;
	}
	obj_drop(s, s->sync_cb);
	s->sync_cb = 0;
	s->ready = 1;
	if (s->busy) {
		if (!shot_supported(s)) {
			job_fail(s, "no screencopy protocol (zwlr_screencopy_unstable_v1 or ext_image_copy_capture_v1)");
			return;
		}
		if (!s->nouts) {
			job_fail(s, "no outputs");
			return;
		}
		start_output(s);
	}
}

static void shot_event(struct shot *s, const uint8_t *m, uint32_t size)
{
	uint32_t obj = le32(m), op = le32(m + 4) & 0xffff;
	int type = obj_type(s, obj);
	if (obj == 1 && op == 0) { /* wl_display.error */
		uint32_t code = le32(m + 12), eid = le32(m + 8);
		snprintf(s->err, sizeof(s->err),
			 "protocol error %u on object %u", code, eid);
		s->dead = 1;
		if (s->busy)
			job_fail(s, s->err);
		return;
	}
	if (obj == 1 && op == 1 && size >= 12) { /* delete_id */
		obj_drop(s, le32(m + 8));
		return;
	}
	if (type == T_REG && op == 0) {
		registry_global(s, m, size);
		return;
	}
	if (type == T_REG && op == 1 && size >= 12) { /* global_remove */
		uint32_t name = le32(m + 8);
		if (name == s->shm_name) s->shm_name = 0;
		if (name == s->wlr_name) s->wlr_name = 0;
		if (name == s->esrc_name) s->esrc_name = 0;
		if (name == s->ext_name) s->ext_name = 0;
		return;
	}
	if (type == T_SYNC && obj == s->sync_cb) {
		registry_done(s);
		return;
	}
	if (type == T_OUT && op == 4 && size >= 12) { /* wl_output.name */
		uint32_t slen = le32(m + 8);
		for (int i = 0; i < s->nouts; i++)
			if (s->outs[i].id == obj && slen &&
			    slen <= sizeof(s->outs[i].name)) {
				memcpy(s->outs[i].name, m + 12, slen - 1);
				s->outs[i].name[slen - 1] = 0;
			}
		return;
	}
	if (s->busy &&
	    (type == T_WLR_FRAME || type == T_EXT_FRAME || type == T_SESSION))
		frame_advance(s, obj, (uint16_t)op, m, size);
}

int shot_pump(struct shot *s, short revents)
{
	if (!s)
		return -1;
	if (s->dead)
		return -1;
	if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
		s->dead = 1;
		if (s->busy)
			job_fail(s, "compositor connection lost");
		return -1;
	}
	if (revents & POLLIN) {
		uint8_t buf[8192];
		for (;;) {
			ssize_t n = recv(s->fd, buf, sizeof(buf), MSG_DONTWAIT);
			if (n == 0) {
				s->dead = 1;
				if (s->busy)
					job_fail(s, "compositor connection lost");
				return -1;
			}
			if (n < 0) {
				if (errno == EAGAIN || errno == EWOULDBLOCK ||
				    errno == EINTR)
					break;
				s->dead = 1;
				if (s->busy)
					job_fail(s, "compositor connection lost");
				return -1;
			}
			if (s->in_len + (size_t)n > sizeof(s->in)) {
				s->dead = 1;
				if (s->busy)
					job_fail(s, "protocol error");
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
				if (s->busy)
					job_fail(s, "protocol error");
				return -1;
			}
			if (off + size > s->in_len)
				break;
			shot_event(s, s->in + off, size);
			off += size;
		}
		if (off)
			memmove(s->in, s->in + off, s->in_len - off);
		s->in_len -= off;
	}
	if (s->busy && now_ms() > s->deadline) {
		job_fail(s, "capture timed out");
		return 0;
	}
	return s->dead ? -1 : 0;
}

int shot_request(struct shot *s, const char *path, shot_done_fn done,
		 void *ctx)
{
	if (!s || s->dead) {
		errno = ENOTCONN;
		return -1;
	}
	if (s->busy) {
		errno = EBUSY;
		return -1;
	}
	if (s->ready && (!shot_supported(s) || !s->nouts)) {
		errno = ENOTSUP;
		return -1;
	}
	snprintf(s->path, sizeof(s->path), "%s", path);
	s->files[0] = 0;
	s->files_len = 0;
	s->out_idx = 0;
	s->done = done;
	s->done_ctx = ctx;
	s->busy = 1;
	s->deadline = now_ms() + JOB_MS;
	if (s->ready)
		start_output(s);
	return 0;
}

void shot_detach(struct shot *s, void *ctx)
{
	if (s && s->done_ctx == ctx)
		s->done_ctx = NULL;
}

void shot_free(struct shot *s)
{
	if (!s)
		return;
	if (s->busy)
		job_reply(s, 0, "err capture aborted\n");
	frame_cleanup(s);
	close(s->fd);
	free(s);
}
