#ifndef POINTER_OVERLAY_H
#define POINTER_OVERLAY_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "wayland_events.h"

typedef int (*overlay_send_fn)(void *context, const void *data, size_t len, int fd);

struct pointer_overlay {
	uint32_t parent, surface, buffer[2];
	uint32_t *pixels[2];
	size_t size;
	int ready, next_buffer, needs_parent_commit, reparenting, pool_destroyed;
	int surface_dead;
	int slot, slot_assigned, pointer_id, active_count;
	int old_x[2], old_y[2], last_x, last_y;
	int origin_x, origin_y;
	int had_old[2], had_last;
	uint32_t color;
	double x, y, tx, ty, vx, vy, angle, target_angle, angle_velocity;
	uint32_t target_parent, root_parent;
	double root_x, root_y;
	int target_set, moving, dirty;
	struct timespec last_tick;
};

int pointer_overlay_init(struct pointer_overlay *, struct wayland_events *,
			 uint32_t parent, overlay_send_fn, void *);
/* Prepare buffers before forwarding any application file descriptors. */
int pointer_overlay_prepare(struct pointer_overlay *, struct wayland_events *,
			    overlay_send_fn, void *);
int pointer_overlay_reparent(struct pointer_overlay *, struct wayland_events *,
			     uint32_t parent, overlay_send_fn, void *);
/* Recreate the wl_surface and its subsurface after the surface ID was
 * surrendered to the application; buffers and their contents survive. */
int pointer_overlay_resurface(struct pointer_overlay *, struct wayland_events *,
			      uint32_t parent, overlay_send_fn, void *);
int pointer_overlay_draw(struct pointer_overlay *, struct wayland_events *,
			 int x, int y, double heading, double stretch,
			 overlay_send_fn, void *);
int pointer_overlay_needs_rebase(const struct pointer_overlay *, int x, int y);
int pointer_overlay_release(struct pointer_overlay *, struct wayland_events *,
			    overlay_send_fn, void *);
int pointer_overlay_hide(struct pointer_overlay *, overlay_send_fn, void *);
void pointer_overlay_free(struct pointer_overlay *);

#endif
