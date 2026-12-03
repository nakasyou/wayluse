#ifndef SHOT_H
#define SHOT_H

#include <stdint.h>

/* shot - compositor-agnostic screen capture on a private upstream
 * connection owned by the proxy itself.
 *
 * Unlike pointer overlays, capture objects never relate to client
 * objects, so a dedicated connection avoids the reserved-ID machinery
 * entirely. Both screencopy protocol families are used when offered:
 *   zwlr_screencopy_unstable_v1      (wlroots, KWin >= 6)
 *   ext_image_copy_capture_v1        (ext-image-capture-source outputs)
 * Compositors offering neither report "unsupported". */

struct shot;

/* Connect to the upstream display and start the registry round-trip.
 * Returns NULL when the connection itself cannot be established. */
struct shot *shot_connect(const char *upstream_path);
void shot_free(struct shot *);

int shot_fd(const struct shot *);            /* poll fd, -1 when dead */
int shot_ready(const struct shot *);         /* registry round-trip done */
int shot_busy(const struct shot *);          /* a capture is in flight */
int shot_supported(const struct shot *);     /* a capture protocol exists */
int shot_dead(const struct shot *);          /* connection went away */

/* ms until the in-flight capture times out, or -1 when none. */
int shot_timeout_ms(const struct shot *);

/* Drive the private connection. revents are the fd's poll bits.
 * Returns 0, or -1 once the connection is unusable (also shot_dead). */
int shot_pump(struct shot *, short revents);

/* Capture every output to PNG file(s) at <path>. With several outputs
 * "-<name>" is inserted before the extension. done(ok, message) fires
 * exactly once; ctx is an opaque handle, dropped via shot_detach. */
typedef void (*shot_done_fn)(void *ctx, int ok, const char *msg);
int shot_request(struct shot *, const char *path,
		 shot_done_fn done, void *ctx);
void shot_detach(struct shot *, void *ctx);  /* waiter went away */

/* PNG writer (RGB, no alpha) with no link-time dependencies: the
 * IDAT is DEFLATE-compressed through a dlopen'd libz when present,
 * stored blocks otherwise. Shared with dump.c's client-buffer peek.
 * Returns 0 or -1 with errno set. */
int shot_write_png(const char *path, const uint8_t *rgb,
		   uint32_t w, uint32_t h, uint32_t stride);

#endif
