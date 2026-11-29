#define _GNU_SOURCE
#include "pointer_overlay.h"
#include "pointer_sprite.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <unistd.h>

#define WIDTH 4096
#define HEIGHT 4096
#define MARGIN 32

static int request(overlay_send_fn send, void *ctx, uint32_t id, uint16_t op,
		   const uint32_t *args, size_t n, int fd)
{
	uint32_t data[32];
	if (n > 30) return -1;
	data[0] = id;
	data[1] = ((uint32_t)(8 + n * 4) << 16) | op;
	if (n) memcpy(data + 2, args, n * 4);
	return send(ctx, data, 8 + n * 4, fd);
}

static int bind_global(overlay_send_fn send, void *ctx, uint32_t registry,
		       uint32_t global, const char *name, uint32_t id)
{
	unsigned char data[128] = {0};
	size_t n = strlen(name) + 1, padded = (n + 3) & ~(size_t)3;
	uint32_t header = (uint32_t)(8 + 4 + 4 + padded + 4 + 4) << 16;
	uint32_t len = (uint32_t)n, version = 1;
	memcpy(data, &registry, 4);
	memcpy(data + 4, &header, 4);
	memcpy(data + 8, &global, 4);
	memcpy(data + 12, &len, 4);
	memcpy(data + 16, name, n);
	memcpy(data + 16 + padded, &version, 4);
	memcpy(data + 20 + padded, &id, 4);
	return send(ctx, data, 24 + padded, -1);
}

int pointer_overlay_prepare(struct pointer_overlay *o, struct wayland_events *e,
			    overlay_send_fn send, void *ctx)
{
	if (o->pixels[0]) return 1;
	if (o->slot < 0 || o->slot >= POINTER_LIMIT) { errno = EINVAL; return -1; }
	int base = 4 + o->slot * 6;
	if (!e->guarded_mode || !e->borrowed_shm || e->nids < (size_t)(base + 6)) return 0;
	size_t size = (size_t)WIDTH * HEIGHT * sizeof(uint32_t);
	int fd = memfd_create("wayluse-pointer", MFD_CLOEXEC);
	if (fd < 0) return -1;
	if (ftruncate(fd, (off_t)(size * 2)) < 0) { close(fd); return -1; }
	void *map = mmap(NULL, size * 2, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) { close(fd); return -1; }
	uint32_t *id = e->ids;
	uint32_t batch[] = {
		e->borrowed_shm, 16u << 16, id[base + 2], (uint32_t)(size * 2),
		id[base + 2], 32u << 16, id[base + 4], 0, WIDTH, HEIGHT, WIDTH * 4, 0,
		id[base + 2], 32u << 16, id[base + 5], (uint32_t)size, WIDTH, HEIGHT, WIDTH * 4, 0,
		id[base + 2], (8u << 16) | 1
	};
	int result = send(ctx, batch, sizeof(batch), fd);
	close(fd);
	if (result) { munmap(map, size * 2); errno = EIO; return -1; }
	o->size = size;
	o->pool_destroyed = 1;
	for (int i = 0; i < 2; i++) {
		o->buffer[i] = e->buffer_ids[o->slot * 2 + i] = id[base + 4 + i];
		o->pixels[i] = (uint32_t *)((unsigned char *)map + i * size);
		e->buffer_released[o->slot * 2 + i] = 1;
		e->guarded_live[base + 4 + i] = 1;
		e->id_released[base + 4 + i] = 0;
	}
	e->guarded_live[base + 2] = 1;
	e->id_released[base + 2] = 0;
	return 1;
}

int pointer_overlay_init(struct pointer_overlay *o, struct wayland_events *e,
			 uint32_t parent, overlay_send_fn send, void *ctx)
{
	if (o->ready) return o->parent == parent ? 1 : -1;
	if (o->slot < 0 || o->slot >= POINTER_LIMIT) { errno = EINVAL; return -1; }
	int base = 4 + o->slot * 6;
	if (e->guarded_mode && !e->borrowed_compositor) return 0;
	if (e->guarded_mode && e->registry == e->ids[0]) { errno = EINVAL; return -1; }
	/* Guarded connections must send their pool FDs before any client FDs. */
	if (e->guarded_mode && !o->pixels[0]) return 0;
	if (!parent || e->nids < (size_t)(base + 6) ||
	    (!e->globals_bound && (!e->registry || !e->subcompositor_name)) ||
	    (!e->borrowed_compositor && !e->compositor_name) ||
	    (!o->pixels[0] && !e->borrowed_shm && !e->shm_name)) return 0;
	size_t size = (size_t)WIDTH * HEIGHT * sizeof(uint32_t);
	int prepared = o->pixels[0] != NULL;
	int fd = -1;
	void *map = o->pixels[0];
	if (!prepared) {
		fd = memfd_create("wayluse-pointer", MFD_CLOEXEC);
		if (fd < 0) return -1;
		if (ftruncate(fd, (off_t)(size * 2)) < 0) { close(fd); return -1; }
		map = mmap(NULL, size * 2, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (map == MAP_FAILED) { close(fd); return -1; }
	}
	uint32_t *id = e->ids;
	uint32_t compositor = e->borrowed_compositor ? e->borrowed_compositor : id[1];
	uint32_t shm = e->borrowed_shm ? e->borrowed_shm : id[2];
	uint32_t registry = e->registry;
	uint32_t pool[] = {id[base + 2], (uint32_t)(size * 2)};
	int ok = 1;
	if (!e->globals_bound) {
		if (!e->borrowed_compositor)
			ok = bind_global(send, ctx, registry, e->compositor_name, "wl_compositor", compositor) == 0;
		if (ok && !e->borrowed_shm && !prepared)
			ok = bind_global(send, ctx, registry, e->shm_name, "wl_shm", shm) == 0;
		if (ok)
			ok = bind_global(send, ctx, registry, e->subcompositor_name, "wl_subcompositor", id[3]) == 0;
		if (ok) {
			e->globals_bound = 1;
			if (e->guarded_mode) { e->guarded_live[3] = 1; e->id_released[3] = 0; }
		}
	}
	ok = ok && request(send, ctx, compositor, 0, &id[base], 1, -1) == 0 &&
		request(send, ctx, compositor, 1, &id[base + 3], 1, -1) == 0 &&
		request(send, ctx, id[base], 5, &id[base + 3], 1, -1) == 0 &&
		request(send, ctx, id[base + 3], 0, NULL, 0, -1) == 0;
	uint32_t subsurface[] = {id[base + 1], id[base], parent};
	uint32_t position[] = {(uint32_t)-MARGIN, (uint32_t)-MARGIN};
	ok = ok && request(send, ctx, id[3], 1, subsurface, 3, -1) == 0 &&
		request(send, ctx, id[base + 1], 1, position, 2, -1) == 0 &&
		request(send, ctx, id[base + 1], 5, NULL, 0, -1) == 0;
	if (ok && !prepared) ok = request(send, ctx, shm, 0, pool, 2, fd) == 0;
	for (int i = 0; ok && !prepared && i < 2; i++) {
		uint32_t args[] = {id[base + 4 + i], (uint32_t)(i * size), WIDTH, HEIGHT, WIDTH * 4, 0};
		ok = request(send, ctx, id[base + 2], 0, args, 6, -1) == 0;
	}
	if (fd >= 0) close(fd);
	if (!ok) { if (!prepared) munmap(map, size * 2); errno = EIO; return -1; }
	o->parent = parent; o->surface = id[base]; o->size = size;
	if (e->guarded_mode)
		for (int i = 0; i < 6; i++) {
			if (i == 2 && o->pool_destroyed) continue;
			e->guarded_live[base + i] = 1; e->id_released[base + i] = 0;
		}
	for (int i = 0; i < 2; i++) {
		o->buffer[i] = e->buffer_ids[o->slot * 2 + i] = id[base + 4 + i];
		o->pixels[i] = (uint32_t *)((unsigned char *)map + i * size);
		if (!prepared) e->buffer_released[o->slot * 2 + i] = 1;
	}
	if (!o->color) {
		uint32_t color;
		if (getrandom(&color, sizeof(color), 0) != sizeof(color)) color = 0x6699ff;
		o->color = 0xff000000 | (color & 0xffffff);
	}
	o->ready = 1;
	o->needs_parent_commit = 1;
	return 1;
}

int pointer_overlay_reparent(struct pointer_overlay *o, struct wayland_events *e,
			     uint32_t parent, overlay_send_fn send, void *ctx)
{
	if (!o->ready || !parent) return -1;
	int sub = 5 + o->slot * 6, sync = 7 + o->slot * 6;
	if (o->parent == parent && !o->reparenting) return 1;
	if (!o->reparenting) {
		/* Region ID 7 is free after initialization; use it for a sync
		 * so the compositor flushes the subsurface's delete_id. */
		if (!e->id_released[sync]) return 0;
		e->id_released[sub] = e->id_released[sync] = 0;
		if (request(send, ctx, e->ids[sub], 0, NULL, 0, -1) ||
		    request(send, ctx, 1, 0, &e->ids[sync], 1, -1)) return -1;
		if (e->guarded_mode) e->guarded_live[sync] = 1;
		o->reparenting = 1;
		return 0;
	}
	if (!e->id_released[sub]) return 0;
	uint32_t args[] = {e->ids[sub], o->surface, parent};
	uint32_t position[] = {(uint32_t)-MARGIN, (uint32_t)-MARGIN};
	if (request(send, ctx, e->ids[3], 1, args, 3, -1) ||
	    request(send, ctx, e->ids[sub], 1, position, 2, -1) ||
	    request(send, ctx, e->ids[sub], 5, NULL, 0, -1)) return -1;
	e->id_released[sub] = 0;
	if (e->guarded_mode) e->guarded_live[sub] = 1;
	o->parent = parent;
	o->reparenting = 0;
	o->origin_x = o->origin_y = 0;
	o->needs_parent_commit = o->dirty = 1;
	return 1;
}

int pointer_overlay_resurface(struct pointer_overlay *o, struct wayland_events *e,
			      uint32_t parent, overlay_send_fn send, void *ctx)
{
	if (!o->ready || !parent) return -1;
	int base = 4 + o->slot * 6;
	if (!e->id_released[base] || !e->id_released[base + 1] ||
	    !e->id_released[base + 3] || !e->ids[base] || !e->ids[3] ||
	    !e->guarded_live[3] || !e->borrowed_compositor) return 0;
	uint32_t *id = e->ids;
	uint32_t subsurface[] = {id[base + 1], id[base], parent};
	uint32_t position[] = {(uint32_t)-MARGIN, (uint32_t)-MARGIN};
	if (request(send, ctx, e->borrowed_compositor, 0, &id[base], 1, -1) ||
	    request(send, ctx, e->borrowed_compositor, 1, &id[base + 3], 1, -1) ||
	    request(send, ctx, id[base], 5, &id[base + 3], 1, -1) ||
	    request(send, ctx, id[base + 3], 0, NULL, 0, -1) ||
	    request(send, ctx, id[3], 1, subsurface, 3, -1) ||
	    request(send, ctx, id[base + 1], 1, position, 2, -1) ||
	    request(send, ctx, id[base + 1], 5, NULL, 0, -1)) return -1;
	e->id_released[base] = e->id_released[base + 1] = e->id_released[base + 3] = 0;
	e->guarded_live[base] = e->guarded_live[base + 1] = e->guarded_live[base + 3] = 1;
	o->surface = id[base];
	o->parent = parent;
	o->reparenting = 0;
	o->surface_dead = 0;
	o->origin_x = o->origin_y = 0;
	o->needs_parent_commit = 1;
	if (o->target_set) o->dirty = 1;
	return 1;
}

static void clear_sprite(uint32_t *pixels, int x, int y)
{
	int left = x - 33, right = x + 34, top = y - 33, bottom = y + 34;
	if (left < 0) left = 0;
	if (top < 0) top = 0;
	if (right > WIDTH) right = WIDTH;
	if (bottom > HEIGHT) bottom = HEIGHT;
	if (left >= right || top >= bottom) return;
	for (int row = top; row < bottom; row++)
		memset(pixels + (size_t)row * WIDTH + left, 0, (right - left) * sizeof(uint32_t));
}

int pointer_overlay_needs_rebase(const struct pointer_overlay *o, int x, int y)
{
	return x < o->origin_x || y < o->origin_y ||
		(int64_t)x - o->origin_x >= WIDTH - MARGIN ||
		(int64_t)y - o->origin_y >= HEIGHT - MARGIN;
}

int pointer_overlay_draw(struct pointer_overlay *o, struct wayland_events *e,
			 int x, int y, double heading, double stretch,
			 overlay_send_fn send, void *ctx)
{
	if (!o->ready || x < 0 || y < 0) return -1;
	int i = o->next_buffer;
	if (!e->buffer_released[o->slot * 2 + i]) i ^= 1;
	if (!e->buffer_released[o->slot * 2 + i]) return 0;
	if (pointer_overlay_needs_rebase(o, x, y)) {
		int ox = x >= WIDTH / 2 ? x - WIDTH / 2 : 0;
		int oy = y >= HEIGHT / 2 ? y - HEIGHT / 2 : 0;
		uint32_t position[] = {(uint32_t)(ox - MARGIN), (uint32_t)(oy - MARGIN)};
		if (request(send, ctx, e->ids[5 + o->slot * 6], 1, position, 2, -1)) return -1;
		o->origin_x = ox; o->origin_y = oy;
		o->needs_parent_commit = 1;
	}
	x -= o->origin_x;
	y -= o->origin_y;
	int tip_x, tip_y;
	pointer_tip_offset(heading, stretch, &tip_x, &tip_y);
	x += MARGIN - tip_x;
	y += MARGIN - tip_y;
	if (o->had_old[i]) clear_sprite(o->pixels[i], o->old_x[i], o->old_y[i]);
	pointer_draw(o->pixels[i], WIDTH, HEIGHT, x, y, o->color, heading,
		     stretch, o->pointer_id, o->active_count > 0 ? o->active_count : 1);
	uint32_t attach[] = {o->buffer[i], 0, 0};
	int left = x - 34, top = y - 34, right = x + 34, bottom = y + 34;
	if (o->had_last) {
		if (o->last_x - 34 < left) left = o->last_x - 34;
		if (o->last_y - 34 < top) top = o->last_y - 34;
		if (o->last_x + 34 > right) right = o->last_x + 34;
		if (o->last_y + 34 > bottom) bottom = o->last_y + 34;
	}
	uint32_t damage[] = {(uint32_t)left, (uint32_t)top, (uint32_t)(right-left), (uint32_t)(bottom-top)};
	if (request(send, ctx, o->surface, 1, attach, 3, -1) ||
	    request(send, ctx, o->surface, 2, damage, 4, -1) ||
	    request(send, ctx, o->surface, 6, NULL, 0, -1)) return -1;
	e->buffer_released[o->slot * 2 + i] = 0;
	o->next_buffer = i ^ 1;
	o->old_x[i] = o->last_x = x; o->old_y[i] = o->last_y = y;
	o->had_old[i] = o->had_last = 1;
	return 1;
}

int pointer_overlay_release(struct pointer_overlay *o, struct wayland_events *e,
			    overlay_send_fn send, void *ctx)
{
	if (!o->ready && !o->pixels[0]) return 0;
	int base = 4 + o->slot * 6;
	/* Queue the complete teardown as one operation: a full queue must not
	 * leave half the objects destroyed while the overlay remains usable. */
	uint32_t batch[10];
	size_t n = 0;
	if (o->ready && !o->reparenting && !o->surface_dead) {
		batch[n++] = e->ids[base + 1]; batch[n++] = 8u << 16;
	}
	if (o->ready && !o->surface_dead) {
		batch[n++] = e->ids[base]; batch[n++] = 8u << 16;
	}
	batch[n++] = e->ids[base + 4]; batch[n++] = 8u << 16;
	batch[n++] = e->ids[base + 5]; batch[n++] = 8u << 16;
	if (!o->pool_destroyed) {
		batch[n++] = e->ids[base + 2]; batch[n++] = (8u << 16) | 1;
	}
	if (send(ctx, batch, n * sizeof(*batch), -1)) return -1;
	if (o->pixels[0]) munmap(o->pixels[0], o->size * 2);
	o->pixels[0] = o->pixels[1] = NULL;
	o->size = 0;
	o->ready = o->reparenting = o->surface_dead = o->had_last = 0;
	o->pool_destroyed = 0;
	o->had_old[0] = o->had_old[1] = 0;
	o->needs_parent_commit = 0;
	o->origin_x = o->origin_y = 0;
	o->next_buffer = 0;
	o->dirty = o->target_set != 0;
	return 0;
}

int pointer_overlay_hide(struct pointer_overlay *o, overlay_send_fn send, void *ctx)
{
	if (o->ready && !o->surface_dead) {
		uint32_t detach[] = {0, 0, 0};
		if (request(send, ctx, o->surface, 1, detach, 3, -1) ||
		    request(send, ctx, o->surface, 6, NULL, 0, -1)) return -1;
	}
	o->target_set = o->moving = o->dirty = 0;
	if (o->ready) o->needs_parent_commit = 1;
	return 0;
}

void pointer_overlay_free(struct pointer_overlay *o)
{
	if (o->pixels[0]) munmap(o->pixels[0], o->size * 2);
	memset(o, 0, sizeof(*o));
}
