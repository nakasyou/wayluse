/* dmabuf_read - CPU readback of zwp_linux_dmabuf_v1 buffers.
 *
 * dmabuf pixels are invisible to the proxy: a dma-buf fd is only
 * readable when the exporter allows CPU access, and then mostly in a
 * GPU tiling format. Three access paths, tried in order:
 *
 *   1. LINEAR modifier + mappable fd  -> plain mmap, no GPU stack
 *   2. libgbm (dlopen'd, optional)    -> gbm_bo_import + gbm_bo_map,
 *      the driver untiles through a staging blit. Covers tiled
 *      modifiers; compressed (CCS) formats still fail and report so.
 *
 * libgbm is resolved at runtime so the binary stays portable: the
 * usual soname first, then /run/opengl-driver (NixOS GL impure dir),
 * then the nix store mesa-libgbm outputs.
 *
 * A tiled buffer can only be imported by the GPU that allocated it,
 * so on multi-GPU machines the gbm path tries every render node
 * until one accepts the buffer, and remembers the node that worked.
 * Picking only the first render node that opens breaks readback
 * whenever the exporting GPU is not that node (e.g. renderD128 is
 * the iGPU while the compositor's clients render on the dGPU).
 */

#define _GNU_SOURCE

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "dmabuf_read.h"

#define DRM_FORMAT_MOD_INVALID 0xffffffffffffffffULL
#define DRM_FORMAT_MOD_LINEAR  0ULL

#define GBM_BO_IMPORT_FD_MODIFIER 0x5504
#define GBM_BO_TRANSFER_READ      (1u << 0)
#define GBM_MAX_PLANES            4

struct gbm_device;
struct gbm_bo;

struct gbm_import_fd_modifier_data {
	uint32_t width;
	uint32_t height;
	uint32_t format;
	uint32_t num_fds;
	int fds[GBM_MAX_PLANES];
	int strides[GBM_MAX_PLANES];
	int offsets[GBM_MAX_PLANES];
	uint64_t modifier;
};

#define GBM_NODES 16 /* renderD128 .. renderD143 */

static struct {
	void *lib;
	struct gbm_device *(*create_device)(int);
	struct gbm_bo *(*bo_import)(struct gbm_device *, uint32_t,
				    void *, uint32_t);
	void *(*bo_map)(struct gbm_bo *, uint32_t, uint32_t,
			uint32_t, uint32_t, uint32_t, uint32_t *, void **);
	void (*bo_unmap)(struct gbm_bo *, void *);
	void (*bo_destroy)(struct gbm_bo *);
	void (*device_destroy)(struct gbm_device *);
	struct {
		int fd; /* -1 until opened */
		struct gbm_device *dev;
		int dead; /* node absent or device creation failed */
	} nodes[GBM_NODES];
	int pref; /* node index that last imported a buffer, -1 = none */
} g = { .pref = -1 };

static void gbm_shutdown(void)
{
	for (int i = 0; i < GBM_NODES; i++) {
		if (g.nodes[i].dev) {
			if (g.device_destroy)
				g.device_destroy(g.nodes[i].dev);
			close(g.nodes[i].fd);
		}
		g.nodes[i].dev = NULL;
		g.nodes[i].fd = -1;
		g.nodes[i].dead = 0;
	}
	g.pref = -1;
	if (g.lib)
		dlclose(g.lib);
	g.lib = NULL;
}

static int gbm_open_lib(void)
{
	static const char *names[] = {
		"libgbm.so.1",
		"/run/opengl-driver/lib/libgbm.so.1",
		"/run/opengl-driver-32/lib/libgbm.so.1",
	};
	for (size_t i = 0; i < sizeof(names) / sizeof(*names) && !g.lib; i++)
		g.lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
	if (!g.lib) {
		glob_t gl;
		if (!glob("/nix/store/*mesa-libgbm-*/lib/libgbm.so.1",
			  0, NULL, &gl)) {
			for (size_t i = 0; i < gl.gl_pathc && !g.lib; i++)
				g.lib = dlopen(gl.gl_pathv[i],
					       RTLD_NOW | RTLD_LOCAL);
			globfree(&gl);
		}
	}
	if (!g.lib) {
		fprintf(stderr, "dmabuf_read: no libgbm\n");
		return -1;
	}
#define SYM(n) do { \
		union { void *p; typeof(g.n) f; } u = { dlsym(g.lib, "gbm_" #n) }; \
		if (!u.p) goto fail; \
		g.n = u.f; \
	} while (0)
	SYM(create_device);
	SYM(bo_import);
	SYM(bo_map);
	SYM(bo_unmap);
	SYM(bo_destroy);
	SYM(device_destroy);
#undef SYM
	return 0;
fail:
	dlclose(g.lib);
	g.lib = NULL;
	return -1;
}

/* The gbm device for render node i (renderD128 + i), created lazily
 * and cached. A node that is absent or cannot create a device is
 * remembered as dead so later reads do not probe it again. */
static struct gbm_device *gbm_node(int i)
{
	if (g.nodes[i].dev)
		return g.nodes[i].dev;
	if (g.nodes[i].dead)
		return NULL;
	char p[32];
	snprintf(p, sizeof(p), "/dev/dri/renderD%d", 128 + i);
	int fd = open(p, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		g.nodes[i].dead = 1;
		return NULL;
	}
	struct gbm_device *dev = g.create_device(fd);
	if (!dev) {
		close(fd);
		g.nodes[i].dead = 1;
		return NULL;
	}
	g.nodes[i].fd = fd;
	g.nodes[i].dev = dev;
	return dev;
}

/* Per-format byte layout: fourcc -> bytes/px + channel order + alpha for
 * the formats gbm readback hands us. is_bgr swaps R and B. */
static int px_layout(uint32_t fmt, int *bpp, int *bgr, int *has_alpha)
{
	switch (fmt) {
	case 0x34325241: /* AR24 */ *bpp = 4; *bgr = 0; *has_alpha = 1; return 0;
	case 0x34325258: /* XR24 */ *bpp = 4; *bgr = 0; *has_alpha = 0; return 0;
	case 0x34324241: /* AB24 */ *bpp = 4; *bgr = 1; *has_alpha = 1; return 0;
	case 0x34324258: /* XB24 */ *bpp = 4; *bgr = 1; *has_alpha = 0; return 0;
	case 0x36314752: /* RG16 RGB565 */ *bpp = 2; *bgr = 0; *has_alpha = 0; return 0;
	}
	return -1;
}

static void to_pixels(const uint8_t *src, uint32_t stride, uint8_t *dst,
		      int out_bpp, uint32_t w, uint32_t h, int bpp, int bgr,
		      int has_alpha, int yinv)
{
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *srow = src + (size_t)y * stride;
		uint8_t *drow = dst + (size_t)(yinv ? h - 1 - y : y) * w * out_bpp;
		for (uint32_t x = 0; x < w; x++) {
			const uint8_t *p = srow + (size_t)x * bpp;
			uint8_t r, gg, b, a = 255;
			if (bpp == 2) {
				uint32_t v = p[0] | (p[1] << 8);
				r = (v >> 11) << 3; r |= r >> 5;
				gg = ((v >> 5) & 0x3f) << 2; gg |= gg >> 6;
				b = (v & 0x1f) << 3; b |= b >> 5;
			} else {
				b = p[0];
				gg = p[1];
				r = p[2];
				if (has_alpha)
					a = p[3];
			}
			if (bgr) {
				uint8_t t = r;
				r = b;
				b = t;
			}
			drow[x * out_bpp + 0] = r;
			drow[x * out_bpp + 1] = gg;
			drow[x * out_bpp + 2] = b;
			if (out_bpp == 4)
				drow[x * out_bpp + 3] = a;
		}
	}
}

static int linear_read(const struct dmbuf_info *b, uint8_t *dst, int out_bpp)
{
	if (b->nplanes != 1 ||
	    (b->modifier != DRM_FORMAT_MOD_LINEAR &&
	     b->modifier != DRM_FORMAT_MOD_INVALID))
		return -1;
	int bpp, bgr, has_alpha;
	if (px_layout(b->fmt, &bpp, &bgr, &has_alpha))
		return -1;
	if (b->stride[0] < b->w * bpp)
		return -1;
	size_t len = (size_t)b->off[0] + (size_t)b->stride[0] * b->h;
	uint8_t *m = mmap(NULL, len, PROT_READ, MAP_SHARED, b->fds[0], 0);
	if (m == MAP_FAILED)
		return -1;
	to_pixels(m + b->off[0], b->stride[0], dst, out_bpp, b->w, b->h,
		  bpp, bgr, has_alpha, b->flags & 1);
	munmap(m, len);
	return 0;
}

static int gbm_read_on(struct gbm_device *dev, const struct dmbuf_info *b,
		       uint8_t *dst, int out_bpp, int bpp, int bgr,
		       int has_alpha)
{
	struct gbm_import_fd_modifier_data d;
	memset(&d, 0, sizeof(d));
	d.width = b->w;
	d.height = b->h;
	d.format = b->fmt;
	d.num_fds = b->nplanes;
	for (int i = 0; i < b->nplanes; i++) {
		d.fds[i] = b->fds[i];
		d.strides[i] = b->stride[i];
		d.offsets[i] = b->off[i];
	}
	d.modifier = b->modifier == DRM_FORMAT_MOD_INVALID
			     ? DRM_FORMAT_MOD_LINEAR
			     : b->modifier;
	struct gbm_bo *bo = g.bo_import(dev, GBM_BO_IMPORT_FD_MODIFIER,
					&d, 0);
	if (!bo)
		return -1;
	uint32_t stride = 0;
	void *mdata = NULL;
	uint8_t *m = g.bo_map(bo, 0, 0, b->w, b->h,
			      GBM_BO_TRANSFER_READ, &stride, &mdata);
	if (m) {
		to_pixels(m, stride, dst, out_bpp, b->w, b->h, bpp, bgr,
			  has_alpha, b->flags & 1);
		g.bo_unmap(bo, mdata);
	}
	g.bo_destroy(bo);
	return m ? 0 : -1;
}

static int gbm_read(const struct dmbuf_info *b, uint8_t *dst, int out_bpp)
{
	if (b->nplanes < 1 || b->nplanes > GBM_MAX_PLANES)
		return -1;
	int bpp, bgr, has_alpha;
	if (px_layout(b->fmt, &bpp, &bgr, &has_alpha))
		return -1;
	if (!g.lib && gbm_open_lib())
		return -1;
	/* The exporting GPU is the only one that can import a tiled
	 * buffer, and it is not necessarily the first render node.
	 * Try the node that worked last time first, then the rest in
	 * scan order. */
	int tried = 0;
	if (g.pref >= 0) {
		struct gbm_device *dev = gbm_node(g.pref);
		if (dev) {
			tried++;
			if (!gbm_read_on(dev, b, dst, out_bpp, bpp, bgr,
					 has_alpha))
				return 0;
		}
	}
	for (int i = 0; i < GBM_NODES; i++) {
		if (i == g.pref)
			continue;
		struct gbm_device *dev = gbm_node(i);
		if (!dev)
			continue;
		tried++;
		if (!gbm_read_on(dev, b, dst, out_bpp, bpp, bgr, has_alpha)) {
			g.pref = i;
			return 0;
		}
	}
	if (tried)
		fprintf(stderr, "dmabuf_read: gbm import/map failed on %d"
			" render node(s) for fmt=%08x mod=%016llx\n",
			tried, b->fmt, (unsigned long long)b->modifier);
	return -1;
}

static int dmbuf_read_impl(const struct dmbuf_info *b, uint8_t *dst, int out_bpp)
{
	if (!b || !dst || !b->w || !b->h)
		return -1;
	if (!linear_read(b, dst, out_bpp))
		return 0;
	if (!gbm_read(b, dst, out_bpp))
		return 0;
	fprintf(stderr, "dmabuf_read: %ux%u fmt=%08x mod=%016llx planes=%d"
			" unreadable\n", b->w, b->h, b->fmt,
			(unsigned long long)b->modifier, b->nplanes);
	return -1;
}

int dmbuf_read_rgb(const struct dmbuf_info *b, uint8_t *rgb)
{
	return dmbuf_read_impl(b, rgb, 3);
}

int dmbuf_read_rgba(const struct dmbuf_info *b, uint8_t *rgba)
{
	return dmbuf_read_impl(b, rgba, 4);
}

void dmbuf_read_shutdown(void)
{
	gbm_shutdown();
}
