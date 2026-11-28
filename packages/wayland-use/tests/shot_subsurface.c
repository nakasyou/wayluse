#define _GNU_SOURCE

#include "../dump.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static void send_req(struct dump_state *ds, uint32_t oid, uint16_t op,
		     const uint32_t *args, size_t n, int fd)
{
	uint32_t m[16] = { oid, (uint32_t)((8 + n * 4) << 16) | op };
	assert(n <= 14);
	if (n)
		memcpy(m + 2, args, n * 4);
	dump_feed(ds, DUMP_REQ, (const uint8_t *)m, 8 + n * 4,
		  fd >= 0 ? &fd : NULL, fd >= 0 ? 1 : 0);
}

static void bind_global(struct dump_state *ds, uint32_t reg, uint32_t name,
			const char *iface, uint32_t ver, uint32_t new_id)
{
	uint32_t args[14];
	size_t slen = strlen(iface) + 1;
	size_t words = (slen + 3) / 4;
	assert(words + 4 <= 14);
	memset(args, 0, sizeof(args));
	args[0] = name;
	args[1] = (uint32_t)slen;
	memcpy(&args[2], iface, slen);
	args[2 + words] = ver;
	args[3 + words] = new_id;
	send_req(ds, reg, 0, args, 4 + words, -1);
}

static int make_shm_fd(uint32_t w, uint32_t h, uint32_t pixel)
{
	size_t sz = (size_t)w * h * 4;
	int fd = memfd_create("shot-subsurface-test", MFD_CLOEXEC);
	assert(fd >= 0);
	assert(ftruncate(fd, (off_t)sz) == 0);
	uint32_t *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	assert(p != MAP_FAILED);
	for (size_t i = 0; i < (size_t)w * h; i++)
		p[i] = pixel;
	munmap(p, sz);
	return fd;
}

static void create_shm_buf(struct dump_state *ds, uint32_t shm_id,
			   uint32_t pool_id, uint32_t buf_id,
			   uint32_t w, uint32_t h, uint32_t fmt, uint32_t pixel)
{
	int fd = make_shm_fd(w, h, pixel);
	uint32_t pool_args[2] = { pool_id, w * h * 4 };
	send_req(ds, shm_id, 0, pool_args, 2, fd); /* wl_shm.create_pool */
	close(fd);
	uint32_t buf_args[6] = { buf_id, 0, w, h, w * 4, fmt };
	send_req(ds, pool_id, 0, buf_args, 6, -1); /* wl_shm_pool.create_buffer */
}

static void attach_commit(struct dump_state *ds, uint32_t surf, uint32_t buf)
{
	uint32_t att[3] = { buf, 0, 0 };
	send_req(ds, surf, 1, att, 3, -1); /* wl_surface.attach */
	send_req(ds, surf, 6, NULL, 0, -1); /* wl_surface.commit */
}

static uint8_t *read_ppm(const char *path, int *w, int *h)
{
	FILE *f = fopen(path, "rb");
	assert(f != NULL);
	int maxv = 0;
	assert(fscanf(f, "P6\n%d %d\n%d\n", w, h, &maxv) == 3);
	assert(maxv == 255);
	size_t n = (size_t)(*w) * (*h) * 3;
	uint8_t *rgb = malloc(n);
	assert(rgb != NULL);
	assert(fread(rgb, 1, n, f) == n);
	fclose(f);
	return rgb;
}

static void assert_rgb(const uint8_t *rgb, int w, int x, int y,
		       uint8_t r, uint8_t g, uint8_t b)
{
	const uint8_t *p = rgb + ((size_t)y * w + x) * 3;
	if (p[0] != r || p[1] != g || p[2] != b) {
		fprintf(stderr, "pixel (%d,%d) = (%u,%u,%u), expected (%u,%u,%u)\n",
			x, y, p[0], p[1], p[2], r, g, b);
		abort();
	}
}

int main(void)
{
	const char *path = "/tmp/wayluse-shot-subsurface-test.ppm";
	struct dump_state *ds = dump_new(1, 1);

	/* Core globals: registry=2, compositor=3, shm=4, subcompositor=5, viewporter=6 */
	uint32_t reg_id = 2;
	send_req(ds, 1, 1, &reg_id, 1, -1); /* wl_display.get_registry */
	bind_global(ds, 2, 1, "wl_compositor", 4, 3);
	bind_global(ds, 2, 2, "wl_shm", 1, 4);
	bind_global(ds, 2, 3, "wl_subcompositor", 1, 5);
	bind_global(ds, 2, 4, "wp_viewporter", 1, 6);

	/* Create surfaces: parent=10, childA=11, childB=12, grandchild=13 */
	for (uint32_t sid = 10; sid <= 13; sid++)
		send_req(ds, 3, 0, &sid, 1, -1); /* wl_compositor.create_surface */

	/* 1. Firefox pattern: transparent ARGB8888 parent (20x20) + opaque
	 * child subsurface (10x10 red) placed at (4, 6) after parent commit. */
	create_shm_buf(ds, 4, 20, 21, 20, 20, 0, 0x00000000u); /* transparent */
	create_shm_buf(ds, 4, 22, 23, 10, 10, 0, 0xffff0000u); /* opaque red */
	attach_commit(ds, 10, 21);
	attach_commit(ds, 11, 23);

	uint32_t subA[3] = { 30, 11, 10 };
	send_req(ds, 5, 1, subA, 3, -1); /* get_subsurface(30, 11, 10) */
	uint32_t posA[2] = { 4, 6 };
	send_req(ds, 30, 1, posA, 2, -1); /* set_position(4, 6) - pending */

	/* Before parent commit, childA is still at (0, 0). */
	int w = 0, h = 0;
	assert(dump_shot_surface(ds, 10, path, &w, &h) == 0);
	assert(w == 20 && h == 20);
	uint8_t *rgb = read_ppm(path, &w, &h);
	assert_rgb(rgb, w, 0, 0, 255, 0, 0);
	assert_rgb(rgb, w, 10, 10, 0, 0, 0);
	free(rgb);

	/* Parent commit applies set_position(4, 6). */
	send_req(ds, 10, 6, NULL, 0, -1);
	assert(dump_shot_surface(ds, 10, path, &w, &h) == 0);
	rgb = read_ppm(path, &w, &h);
	assert_rgb(rgb, w, 3, 6, 0, 0, 0);
	assert_rgb(rgb, w, 4, 6, 255, 0, 0);
	assert_rgb(rgb, w, 13, 15, 255, 0, 0);
	assert_rgb(rgb, w, 14, 15, 0, 0, 0);
	free(rgb);

	/* 2. Stacking order & premultiplied alpha blending:
	 * Give parent semi-transparent blue (a=128, premult b=128),
	 * place childA BELOW parent, and add childB (green) ABOVE parent at (6, 8)
	 * scaled from 2x2 to 8x8 via wp_viewport. */
	create_shm_buf(ds, 4, 24, 25, 20, 20, 0, 0x80000080u); /* premult 50% blue */
	attach_commit(ds, 10, 25);

	uint32_t sib_parent = 10;
	send_req(ds, 30, 3, &sib_parent, 1, -1); /* subA.place_below(parent) */

	create_shm_buf(ds, 4, 26, 27, 2, 2, 1, 0x0000ff00u); /* XRGB8888 green */
	uint32_t vp[2] = { 40, 12 };
	send_req(ds, 6, 1, vp, 2, -1); /* get_viewport(40, 12) */
	uint32_t dst_sz[2] = { 8, 8 };
	send_req(ds, 40, 2, dst_sz, 2, -1); /* set_destination(8, 8) */
	attach_commit(ds, 12, 27);

	uint32_t subB[3] = { 31, 12, 10 };
	send_req(ds, 5, 1, subB, 3, -1); /* get_subsurface(31, 12, 10) */
	uint32_t posB[2] = { 6, 8 };
	send_req(ds, 31, 1, posB, 2, -1);
	send_req(ds, 10, 6, NULL, 0, -1);

	/* 3. Nested grandchild subsurface (white 2x2) inside childB at (1, 1) -> (7, 9). */
	create_shm_buf(ds, 4, 28, 29, 2, 2, 1, 0x00ffffffu);
	attach_commit(ds, 13, 29);
	uint32_t subC[3] = { 32, 13, 12 };
	send_req(ds, 5, 1, subC, 3, -1);
	uint32_t posC[2] = { 1, 1 };
	send_req(ds, 32, 1, posC, 2, -1);
	send_req(ds, 12, 6, NULL, 0, -1);

	assert(dump_shot_surface(ds, 10, path, &w, &h) == 0);
	rgb = read_ppm(path, &w, &h);
	/* (0, 0): only parent (0, 0, 128) */
	assert_rgb(rgb, w, 0, 0, 0, 0, 128);
	/* (4, 6): parent (0,0,128,a=128) OVER childA (255,0,0,a=255) ->
	 * r = 0 + (255 * 127 + 127) / 255 = 127, g = 0, b = 128 */
	assert_rgb(rgb, w, 4, 6, 127, 0, 128);
	/* (6, 8): childB (opaque green) on top of parent */
	assert_rgb(rgb, w, 6, 8, 0, 255, 0);
	/* (7, 9): grandchild (white) on top of childB */
	assert_rgb(rgb, w, 7, 9, 255, 255, 255);
	free(rgb);

	/* 4. Reorder childA above childB using place_above(12), verify red wins at (6, 8). */
	uint32_t sib_b = 12;
	send_req(ds, 30, 2, &sib_b, 1, -1); /* subA.place_above(childB) */
	assert(dump_shot_surface(ds, 10, path, &w, &h) == 0);
	rgb = read_ppm(path, &w, &h);
	assert_rgb(rgb, w, 6, 8, 255, 0, 0);
	free(rgb);

	/* 5. Destroy subA: red disappears, green reappears at (6, 8). */
	send_req(ds, 30, 0, NULL, 0, -1); /* wl_subsurface.destroy */
	assert(dump_shot_surface(ds, 10, path, &w, &h) == 0);
	rgb = read_ppm(path, &w, &h);
	assert_rgb(rgb, w, 4, 6, 0, 0, 128);
	assert_rgb(rgb, w, 6, 8, 0, 255, 0);
	free(rgb);

	/* 6. Bufferless parent (detach buffer=0) falls back to subsurface bounds (6+8=14, 8+8=16). */
	attach_commit(ds, 10, 0);
	assert(dump_shot_surface(ds, 10, path, &w, &h) == 0);
	assert(w == 14 && h == 16);
	rgb = read_ppm(path, &w, &h);
	assert_rgb(rgb, w, 0, 0, 0, 0, 0);
	assert_rgb(rgb, w, 6, 8, 0, 255, 0);
	assert_rgb(rgb, w, 7, 9, 255, 255, 255);
	free(rgb);

	unlink(path);
	dump_free(ds);
	puts("subsurface shot compositing, stacking and alpha blending passed");
	return 0;
}
