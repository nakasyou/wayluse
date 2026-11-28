#ifndef DMABUF_READ_H
#define DMABUF_READ_H

#include <stdint.h>

/* A zwp_linux_dmabuf_v1 wl_buffer as observed on the wire. fds are
 * dup'd plane fds owned by the caller. */
struct dmbuf_info {
	int fds[4];
	uint32_t off[4], stride[4];
	int nplanes;
	uint64_t modifier;
	uint32_t w, h, fmt;
	uint32_t flags; /* zwp_linux_buffer_params_v1 flags (bit0 = y_invert) */
};

/* Decode the buffer into rgb (w*h*3 bytes) or premultiplied rgba
 * (w*h*4 bytes). Tries LINEAR mmap, then a dlopen'd libgbm readback.
 * Returns 0, or -1 when unreadable. */
int dmbuf_read_rgb(const struct dmbuf_info *b, uint8_t *rgb);
int dmbuf_read_rgba(const struct dmbuf_info *b, uint8_t *rgba);
void dmbuf_read_shutdown(void);

#endif
