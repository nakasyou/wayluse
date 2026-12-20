/* png_write - shot_write_png round-trip test.
 *
 * Writes a flat frame and a patterned frame (the second with a
 * padded stride), then decodes the PNGs again and compares pixels.
 * Decoding uses a dlopen'd libz inflate when available; without
 * libz the writer used stored blocks, which are parsed directly.
 * Also checks that a flat frame comes out far below its stored
 * size whenever libz is present (the DEFLATE path engaged).
 */
#define _GNU_SOURCE

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../shot.h"

static int failures;

#define CHECK(cond, ...) do { \
		if (!(cond)) { \
			failures++; \
			fprintf(stderr, "FAIL %s:%d: ", __func__, __LINE__); \
			fprintf(stderr, __VA_ARGS__); \
			fputc('\n', stderr); \
		} \
	} while (0)

/* ---- minimal PNG reader: concat IDAT, remember IHDR ---- */

struct png {
	uint32_t w, h;
	uint8_t *idat;
	size_t idat_len;
};

static uint32_t be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int png_read(const char *path, struct png *png)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return -1;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *data = malloc((size_t)n);
	if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) {
		fclose(f);
		free(data);
		return -1;
	}
	fclose(f);
	memset(png, 0, sizeof(*png));
	size_t cap = 0, off = 8;
	int bad = n < 8 || memcmp(data, "\x89PNG\r\n\x1a\n", 8);
	while (!bad && off + 12 <= (size_t)n) {
		uint32_t len = be32(data + off);
		const char *type = (const char *)data + off + 4;
		if (off + 12 + len > (size_t)n) {
			bad = 1;
			break;
		}
		if (!memcmp(type, "IHDR", 4) && len >= 13) {
			png->w = be32(data + off + 8);
			png->h = be32(data + off + 12);
		} else if (!memcmp(type, "IDAT", 4)) {
			if (png->idat_len + len > cap) {
				cap = (png->idat_len + len) * 2 + 64;
				png->idat = realloc(png->idat, cap);
				if (!png->idat) {
					free(data);
					return -1;
				}
			}
			memcpy(png->idat + png->idat_len, data + off + 8, len);
			png->idat_len += len;
		} else if (!memcmp(type, "IEND", 4)) {
			break;
		}
		off += 12 + len;
	}
	free(data);
	return bad ? -1 : 0;
}

/* ---- zlib inflate through dlopen (mirrors shot.c) ---- */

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

static int inflate_all(const uint8_t *in, size_t inlen, uint8_t *out,
		       size_t outcap)
{
	void *lib = dlopen("libz.so.1", RTLD_NOW | RTLD_LOCAL);
	if (!lib)
		lib = dlopen("libz.so", RTLD_NOW | RTLD_LOCAL);
	if (!lib)
		return -1;
	union { void *p; const char *(*f)(void); } u_version = { dlsym(lib, "zlibVersion") };
	union { void *p; int (*f)(struct z_stream_png *, const char *, int); } u_init = { dlsym(lib, "inflateInit_") };
	union { void *p; int (*f)(struct z_stream_png *, int); } u_inflate = { dlsym(lib, "inflate") };
	union { void *p; int (*f)(struct z_stream_png *); } u_end = { dlsym(lib, "inflateEnd") };
	const char *(*version)(void) = u_version.f;
	int (*init)(struct z_stream_png *, const char *, int) = u_init.f;
	int (*inflate)(struct z_stream_png *, int) = u_inflate.f;
	int (*end)(struct z_stream_png *) = u_end.f;
	if (!version || !init || !inflate || !end) {
		dlclose(lib);
		return -1;
	}
	struct z_stream_png zs;
	memset(&zs, 0, sizeof(zs));
	if (init(&zs, version(), (int)sizeof(zs))) {
		dlclose(lib);
		return -1;
	}
	zs.next_in = (uint8_t *)in;
	zs.avail_in = (uint32_t)inlen;
	zs.next_out = out;
	zs.avail_out = (uint32_t)outcap;
	int ret = inflate(&zs, 4 /* Z_FINISH */);
	size_t total = zs.total_out;
	end(&zs);
	dlclose(lib);
	return ret == 1 /* Z_STREAM_END */ && total == outcap ? 0 : -1;
}

/* Stored-block zlib streams only: header, blocks, adler (unchecked). */
static int unstore_all(const uint8_t *in, size_t inlen, uint8_t *out,
		       size_t outcap)
{
	if (inlen < 2 + 5 + 4)
		return -1;
	size_t off = 2, done = 0;
	for (;;) {
		if (off + 5 > inlen)
			return -1;
		int final = in[off] & 1;
		if ((in[off] >> 1 & 3) != 0)
			return -1; /* not a stored block */
		uint32_t len = in[off + 1] | ((uint32_t)in[off + 2] << 8);
		uint32_t nlen = in[off + 3] | ((uint32_t)in[off + 4] << 8);
		if ((len & 0xffff) != (~nlen & 0xffff))
			return -1;
		off += 5;
		if (off + len > inlen || done + len > outcap)
			return -1;
		memcpy(out + done, in + off, len);
		done += len;
		off += len;
		if (final)
			break;
	}
	return done == outcap ? 0 : -1;
}

static void verify(const char *path, const uint8_t *rgb, uint32_t w,
		   uint32_t h, uint32_t stride, long *size_out)
{
	struct png png;
	CHECK(png_read(path, &png) == 0, "cannot parse %s", path);
	if (failures)
		return;
	CHECK(png.w == w && png.h == h, "%s: dims %ux%u, want %ux%u",
	      path, png.w, png.h, w, h);
	size_t raw = (size_t)h * (1 + (size_t)w * 3);
	uint8_t *scan = malloc(raw);
	CHECK(scan != NULL, "oom");
	if (!scan)
		return;
	if (inflate_all(png.idat, png.idat_len, scan, raw) &&
	    unstore_all(png.idat, png.idat_len, scan, raw))
		CHECK(0, "%s: IDAT does not decode", path);
	for (uint32_t y = 0; y < h; y++) {
		CHECK(scan[y * (1 + (size_t)w * 3)] == 0,
		      "%s: filter byte on row %u", path, y);
		if (memcmp(scan + y * (1 + (size_t)w * 3) + 1,
			   rgb + (size_t)y * stride, (size_t)w * 3)) {
			CHECK(0, "%s: row %u pixels differ", path, y);
			break;
		}
	}
	free(scan);
	free(png.idat);
	FILE *f = fopen(path, "rb");
	if (f) {
		fseek(f, 0, SEEK_END);
		*size_out = ftell(f);
		fclose(f);
	}
}

int main(void)
{
	/* flat frame */
	uint32_t w = 64, h = 64;
	uint8_t *flat = malloc((size_t)w * h * 3);
	memset(flat, 0x5a, (size_t)w * h * 3);
	const char *p1 = "/tmp/wayluse-png-test-flat.png";
	CHECK(shot_write_png(p1, flat, w, h, w * 3) == 0, "write flat");
	long flat_size = -1;
	verify(p1, flat, w, h, w * 3, &flat_size);
	free(flat);

	/* patterned frame with a padded stride */
	w = 130;
	h = 67;
	uint32_t stride = w * 3 + 16;
	uint8_t *pat = malloc((size_t)stride * h);
	for (uint32_t y = 0; y < h; y++)
		for (uint32_t x = 0; x < stride; x++)
			pat[(size_t)y * stride + x] = (uint8_t)(x * 7 + y * 13);
	const char *p2 = "/tmp/wayluse-png-test-pat.png";
	CHECK(shot_write_png(p2, pat, w, h, stride) == 0, "write patterned");
	long pat_size = -1;
	verify(p2, pat, w, h, stride, &pat_size);
	free(pat);

	/* When libz is present the flat frame must be far below its
	 * stored size (raw + per-block overhead); without libz the
	 * stored size is the expected outcome and is not a failure. */
	void *lib = dlopen("libz.so.1", RTLD_NOW | RTLD_LOCAL);
	if (lib) {
		long stored = (long)(64 * (1 + 64 * 3)) + 8 + 25 + 12 + 20;
		CHECK(flat_size > 0 && flat_size < stored / 4,
		      "flat frame is %ld bytes, stored would be ~%ld: "
		      "DEFLATE path did not engage", flat_size, stored);
		dlclose(lib);
	}

	if (failures) {
		fprintf(stderr, "png_write: %d failure(s)\n", failures);
		return 1;
	}
	printf("png write/round-trip passed (flat=%ld bytes, patterned=%ld)\n",
	       flat_size, pat_size);
	return 0;
}
