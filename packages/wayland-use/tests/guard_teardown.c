#define main wayluse_main
#include "../wayluse.c"
#undef main
#include <assert.h>

static void deleted(struct wayland_events *e, uint32_t id)
{
	uint32_t event[] = {1, (12u << 16) | 1, id};
	unsigned char *out;
	size_t len;
	assert(!wayland_events_feed(e, event, sizeof(event), &out, &len));
	assert(!len);
	free(out);
}

static void advertised(struct dump_state *ds, uint32_t name, const char *iface, uint32_t version)
{
	unsigned char data[64] = {0};
	size_t len = strlen(iface) + 1, padded = (len + 3) & ~(size_t)3;
	uint32_t header = (uint32_t)(20 + padded) << 16, registry = 2, size = (uint32_t)len;
	memcpy(data, &registry, 4); memcpy(data + 4, &header, 4);
	memcpy(data + 8, &name, 4); memcpy(data + 12, &size, 4);
	memcpy(data + 16, iface, len); memcpy(data + 16 + padded, &version, 4);
	dump_feed(ds, DUMP_EV, data, 20 + padded, NULL, 0);
}

int main(void)
{
	struct conn transaction = {0};
	transaction.events.nids = 10;
	for (int i = 0; i < 10; i++) transaction.events.ids[i] = 100 + i;
	transaction.events.registry = 100;
	transaction.events.compositor_name = 1;
	transaction.events.shm_name = 2;
	transaction.events.subcompositor_name = 3;
	transaction.to_up.bytes = MAX_QUEUE_BYTES - 120;
	assert(overlay_init_transactional(&transaction, &transaction.overlays[0], 50) == 0);
	assert(!transaction.to_up.head && transaction.to_up.bytes == MAX_QUEUE_BYTES - 120);
	assert(!transaction.events.globals_bound && !transaction.overlays[0].ready);
	assert(!transaction.overlays[0].pixels[0]);
	transaction.to_up.bytes = 0;
	assert(overlay_init_transactional(&transaction, &transaction.overlays[0], 50) == 1);
	assert(transaction.to_up.head && transaction.events.globals_bound);
	queue_free(&transaction.to_up);
	transaction.to_up.bytes = MAX_QUEUE_BYTES - 16;
	assert(!overlay_draw_transactional(&transaction, &transaction.overlays[0], 8000, 100, 0, 0));
	assert(!transaction.to_up.head && !transaction.overlays[0].origin_x);
	assert(!transaction.overlays[0].had_old[0] && transaction.events.buffer_released[0]);
	for (int y = 0; y < 180; y++)
		for (int x = 2000; x < 2120; x++)
			assert(!transaction.overlays[0].pixels[0][y * 4096 + x]);
	transaction.to_up.bytes = 0;
	assert(overlay_draw_transactional(&transaction, &transaction.overlays[0], 8000, 100, 0, 0) == 1);
	assert(transaction.to_up.head && transaction.overlays[0].origin_x == 5952);
	queue_free(&transaction.to_up);
	transaction.overlays[0].target_set = 1;
	transaction.to_up.bytes = MAX_QUEUE_BYTES - 20;
	assert(overlay_hide_transactional(&transaction, &transaction.overlays[0]) == -1);
	assert(!transaction.to_up.head && transaction.overlays[0].target_set);
	transaction.to_up.bytes = 0;
	assert(!overlay_hide_transactional(&transaction, &transaction.overlays[0]));
	assert(transaction.to_up.head && !transaction.overlays[0].target_set);
	queue_free(&transaction.to_up);
	transaction.events.id_released[7] = 1;
	transaction.to_up.bytes = MAX_QUEUE_BYTES - 8;
	assert(!overlay_reparent_transactional(&transaction, &transaction.overlays[0], 51));
	assert(!transaction.to_up.head && !transaction.overlays[0].reparenting);
	assert(transaction.events.id_released[7] && transaction.to_up.bytes == MAX_QUEUE_BYTES - 8);
	transaction.to_up.bytes = 0;
	assert(!overlay_reparent_transactional(&transaction, &transaction.overlays[0], 51));
	assert(transaction.to_up.head && transaction.overlays[0].reparenting);
	pointer_overlay_free(&transaction.overlays[0]);
	queue_free(&transaction.to_up);
	struct conn c = {0};
	struct wayland_events *e = &c.events;
	e->nids = PROXY_ID_LIMIT;
	for (size_t i = 0; i < e->nids; i++) e->ids[i] = 6000 + i;
	e->guarded_mode = e->reserve_enabled = 1;
	e->registry = 40; e->borrowed_compositor = 41; e->borrowed_shm = 42;
	e->subcompositor_name = 7;
	assert(pointer_overlay_prepare(&c.overlays[0], e, overlay_enqueue, &c) == 1);
	assert(pointer_overlay_init(&c.overlays[0], e, 50, overlay_enqueue, &c) == 1);
	queue_free(&c.to_up); /* setup was sent */
	c.overlays[0].target_set = 1;
	c.guard_teardown = 1;
	c.to_up.bytes = MAX_QUEUE_BYTES;
	assert(!overlay_guard_teardown(&c));
	assert(c.guard_teardown == 1 && c.overlays[0].ready);
	c.to_up.bytes = 0;
	assert(!overlay_guard_teardown(&c));
	assert(c.guard_teardown == 2 && !c.overlays[0].ready);
	assert(c.overlays[0].target_set && c.to_up.head);
	for (int i = 3; i < 10; i++) deleted(e, e->ids[i]);
	assert(!overlay_guard_teardown(&c)); /* sync has not completed */
	deleted(e, e->ids[0]);
	assert(overlay_guard_teardown(&c));
	assert(!c.guard_teardown && !e->guarded_mode && !e->nids);
	assert(e->reserve_enabled && c.overlays[0].target_set);
	queue_free(&c.to_up);
	wayland_events_free(e);
	struct conn d = {.ds = dump_new(2, 1)};
	d.events.nids = 1; d.events.ids[0] = 6011;
	d.events.guarded_mode = d.events.reserve_enabled = 1;
	uint32_t request[] = {1, 12u << 16, 6011};
	int pipefd[2];
	assert(!pipe(pipefd));
	assert(!guarded_request_feed(&d, request, 5, &pipefd[0], 1));
	assert(!d.to_up.head && d.nrequest_fds == 1);
	assert(!guarded_request_feed(&d, (char *)request + 5, 7, NULL, 0));
	assert(d.guard_teardown == 1 && !d.to_up.head);
	assert(!overlay_guard_teardown(&d));
	queue_free(&d.to_up); /* sync request was sent */
	deleted(&d.events, 6011);
	assert(overlay_guard_teardown(&d));
	assert(!guarded_request_feed(&d, NULL, 0, NULL, 0));
	assert(d.to_up.head && d.to_up.head->nfds == 1);
	assert(d.to_up.head->len == sizeof(request));
	assert(!memcmp(d.to_up.head->data, request, sizeof(request)));
	queue_free(&d.to_up);
	close(pipefd[1]);
	wayland_requests_free(&d.guarded_requests);
	wayland_events_free(&d.events);
	dump_free(d.ds);
	struct conn p = {.ds = dump_new(3, 1)};
	p.events.nids = PROXY_ID_LIMIT; p.events.guarded_mode = 1;
	for (size_t i = 0; i < p.events.nids; i++) p.events.ids[i] = 6011 + i;
	uint32_t get_registry[] = {1, (12u << 16) | 1, 2};
	dump_feed(p.ds, DUMP_REQ, (void *)get_registry, sizeof(get_registry), NULL, 0);
	advertised(p.ds, 4, "wl_subcompositor", 1);
	advertised(p.ds, 8, "wl_shm", 2);
	assert(!guard_prepare(&p) && p.guard_prepared && !p.guard_shm_bound);
	assert(!p.events.borrowed_shm && p.events.guarded_live[2]);
	assert(p.to_up.head && p.to_up.head->nfds == 0);
	assert(p.to_up.tail && p.to_up.tail->len == 8);
	uint32_t release[2]; memcpy(release, p.to_up.tail->data, sizeof(release));
	assert(release[0] == p.events.ids[2] && release[1] == ((8u << 16) | 1));
	uint32_t compositor_bind[10] = {2, 40u << 16, 1, 14};
	memcpy(compositor_bind + 4, "wl_compositor", 14);
	compositor_bind[8] = 1; compositor_bind[9] = 3;
	dump_feed(p.ds, DUMP_REQ, (void *)compositor_bind, sizeof(compositor_bind), NULL, 0);
	assert(!guard_prepare(&p) && p.events.borrowed_compositor == 3);
	uint32_t fixes_bind[9] = {2, 36u << 16, 2, 9};
	memcpy(fixes_bind + 4, "wl_fixes", 9);
	fixes_bind[7] = 1; fixes_bind[8] = 4;
	dump_feed(p.ds, DUMP_REQ, (void *)fixes_bind, sizeof(fixes_bind), NULL, 0);
	uint32_t destroy_registry[] = {4, (12u << 16) | 1, 2};
	dump_feed(p.ds, DUMP_REQ, (void *)destroy_registry, sizeof(destroy_registry), NULL, 0);
	assert(!guard_prepare(&p) && !p.events.registry);
	int init = pointer_overlay_init(&p.overlays[0], &p.events, 50, overlay_enqueue, &p);
	if (init != 1) fprintf(stderr,"overlay after registry destruction returned %d\n", init);
	assert(init == 1);
	uint32_t compositor_release[] = {3, (8u << 16) | 2};
	dump_feed(p.ds, DUMP_REQ, (void *)compositor_release, sizeof(compositor_release), NULL, 0);
	assert(!guard_prepare(&p) && !p.events.borrowed_compositor);
	/* Do not rebind through a registry the client already destroyed. */
	p.events.borrowed_compositor = 3;
	struct chunk *tail_before = p.to_up.tail;
	uint32_t collide_sub[] = {1, 12u << 16, p.events.ids[3]};
	assert(!guarded_request_feed(&p, collide_sub, sizeof(collide_sub), NULL, 0));
	assert(p.guard_teardown && !p.guard_rebind && p.to_up.tail == tail_before);
	for (int i = 0; i < POINTER_LIMIT; i++) pointer_overlay_free(&p.overlays[i]);
	queue_free(&p.to_up);
	wayland_requests_free(&p.guarded_requests);
	wayland_events_free(&p.events);
	dump_free(p.ds);
	struct conn moving = {.ds = dump_new(9, 1), .guard_prepared = 1};
	moving.events.nids = PROXY_ID_LIMIT;
	moving.events.guarded_mode = 1;
	moving.events.borrowed_compositor = 3;
	for (size_t i = 0; i < moving.events.nids; i++) moving.events.ids[i] = 6011 + i;
	dump_feed(moving.ds, DUMP_REQ, (void *)get_registry, sizeof(get_registry), NULL, 0);
	dump_feed(moving.ds, DUMP_REQ, (void *)compositor_bind, sizeof(compositor_bind), NULL, 0);
	uint32_t create_parent[] = {3, 12u << 16, 50};
	dump_feed(moving.ds, DUMP_REQ, (void *)create_parent, sizeof(create_parent), NULL, 0);
	create_parent[2] = 51;
	dump_feed(moving.ds, DUMP_REQ, (void *)create_parent, sizeof(create_parent), NULL, 0);
	moving.overlays[0].ready = 1;
	moving.overlays[0].reparenting = 1;
	moving.overlays[0].surface = moving.events.ids[4];
	moving.overlays[0].parent = 50; moving.overlays[0].target_parent = 51;
	moving.events.guarded_live[0] = moving.events.guarded_live[5] = moving.events.guarded_live[7] = 1;
	uint32_t collide_moving[] = {1, 12u << 16, moving.events.ids[5]};
	int moving_fd[2]; assert(!pipe(moving_fd));
	assert(!guarded_request_feed(&moving, collide_moving, sizeof(collide_moving), &moving_fd[0], 1));
	assert(moving.guard_move == 1 && moving.guard_move_parent == 51);
	assert(!moving.guard_teardown && !moving.to_up.head); /* existing destroy stays the only one */
	assert(!guard_move_progress(&moving) && !moving.to_up.head); /* wait for delete_id */
	deleted(&moving.events, 6016);
	assert(!guard_move_progress(&moving) && !moving.to_up.head); /* sync still in flight */
	deleted(&moving.events, 6011);
	moving.to_up.bytes = MAX_QUEUE_BYTES;
	assert(!guard_move_progress(&moving) && moving.guard_move == 2 && !moving.to_up.head);
	moving.to_up.bytes = 0;
	assert(guard_move_progress(&moving) == 1 && !moving.guard_move);
	assert(moving.overlays[0].parent == 51 && !moving.overlays[0].reparenting);
	assert(moving.events.ids[5] == 6012 && !moving.events.ids[1]);
	uint32_t get_subsurface[5];
	assert(moving.to_up.head && moving.to_up.head->len == sizeof(get_subsurface));
	memcpy(get_subsurface, moving.to_up.head->data, sizeof(get_subsurface));
	assert(get_subsurface[0] == moving.events.ids[3] && get_subsurface[2] == 6012 &&
	       get_subsurface[3] == moving.events.ids[4] && get_subsurface[4] == 51);
	assert(moving.to_up.tail->nfds == 1 && moving.to_up.tail->len == sizeof(collide_moving));
	assert(!memcmp(moving.to_up.tail->data, collide_moving, sizeof(collide_moving)));
	queue_free(&moving.to_up); close(moving_fd[1]);
	wayland_requests_free(&moving.guarded_requests);
	wayland_events_free(&moving.events);
	dump_free(moving.ds);
	struct conn surf = {.ds = dump_new(10, 1), .guard_prepared = 1};
	surf.events.nids = PROXY_ID_LIMIT;
	surf.events.guarded_mode = 1;
	surf.events.borrowed_compositor = 3;
	for (size_t i = 0; i < surf.events.nids; i++) surf.events.ids[i] = 6011 + i;
	dump_feed(surf.ds, DUMP_REQ, (void *)get_registry, sizeof(get_registry), NULL, 0);
	dump_feed(surf.ds, DUMP_REQ, (void *)compositor_bind, sizeof(compositor_bind), NULL, 0);
	create_parent[2] = 50;
	dump_feed(surf.ds, DUMP_REQ, (void *)create_parent, sizeof(create_parent), NULL, 0);
	surf.overlays[0].ready = 1;
	surf.overlays[0].surface = surf.events.ids[4];
	surf.overlays[0].parent = 50;
	surf.events.guarded_live[3] = surf.events.guarded_live[4] = surf.events.guarded_live[5] = 1;
	surf.events.id_released[7] = 1; /* init's temporary region is reusable */
	uint32_t collide_surface[] = {1, 12u << 16, surf.events.ids[4]};
	int surf_fd[2]; assert(!pipe(surf_fd));
	assert(!guarded_request_feed(&surf, collide_surface, sizeof(collide_surface), &surf_fd[0], 1));
	assert(surf.guard_surface == 1 && surf.guard_surface_slot == 0 && surf.guard_surface_parent == 50);
	assert(surf.guard_surface_donor == 1 && surf.events.guarded_live[1]); /* donor reserved */
	assert(!surf.guard_teardown && !surf.guard_move);
	assert(surf.overlays[0].surface_dead && surf.events.guarded_live[0]);
	assert(surf.to_up.head && surf.to_up.head->len == 7 * sizeof(uint32_t));
	uint32_t destroy_batch[7];
	memcpy(destroy_batch, surf.to_up.head->data, sizeof(destroy_batch));
	assert(destroy_batch[0] == surf.events.ids[5] && destroy_batch[1] == (8u << 16));
	assert(destroy_batch[2] == 6015 && destroy_batch[3] == (8u << 16));
	assert(destroy_batch[4] == 1 && destroy_batch[5] == (12u << 16) && destroy_batch[6] == surf.events.ids[0]);
	assert(!guard_surface_progress(&surf)); /* deletes still in flight */
	deleted(&surf.events, 6016);
	assert(!guard_surface_progress(&surf)); /* surrendered surface ID still live */
	deleted(&surf.events, 6015);
	assert(!guard_surface_progress(&surf)); /* sync still in flight */
	deleted(&surf.events, 6011);
	assert(guard_surface_progress(&surf) == 1 && !surf.guard_surface);
	assert(surf.events.ids[4] == 6012 && !surf.events.ids[1] && !surf.events.guarded_live[1]);
	assert(surf.overlays[0].surface == 6012 && surf.overlays[0].parent == 50);
	assert(!surf.overlays[0].reparenting && !surf.overlays[0].surface_dead);
	assert(surf.overlays[0].needs_parent_commit);
	assert(surf.events.guarded_live[4] && surf.events.guarded_live[5] && surf.events.guarded_live[7]);
	struct chunk *recreate = surf.to_up.head->next;
	uint32_t create_surface[3];
	assert(recreate && recreate->len == sizeof(create_surface));
	memcpy(create_surface, recreate->data, sizeof(create_surface));
	assert(create_surface[0] == 3 && create_surface[1] == (12u << 16) && create_surface[2] == 6012);
	uint32_t get_sub[5];
	for (; recreate && recreate->len != sizeof(get_sub); recreate = recreate->next);
	assert(recreate);
	memcpy(get_sub, recreate->data, sizeof(get_sub));
	assert(get_sub[0] == surf.events.ids[3] && get_sub[2] == surf.events.ids[5] &&
	       get_sub[3] == 6012 && get_sub[4] == 50);
	assert(surf.to_up.tail->nfds == 1 && surf.to_up.tail->len == sizeof(collide_surface));
	assert(!memcmp(surf.to_up.tail->data, collide_surface, sizeof(collide_surface)));
	queue_free(&surf.to_up); close(surf_fd[1]);
	wayland_requests_free(&surf.guarded_requests);
	wayland_events_free(&surf.events);
	dump_free(surf.ds);
	struct conn midmove = {.ds = dump_new(11, 1), .guard_prepared = 1};
	midmove.events.nids = PROXY_ID_LIMIT;
	midmove.events.guarded_mode = 1;
	midmove.events.borrowed_compositor = 3;
	for (size_t i = 0; i < midmove.events.nids; i++) midmove.events.ids[i] = 6011 + i;
	dump_feed(midmove.ds, DUMP_REQ, (void *)get_registry, sizeof(get_registry), NULL, 0);
	dump_feed(midmove.ds, DUMP_REQ, (void *)compositor_bind, sizeof(compositor_bind), NULL, 0);
	create_parent[2] = 50;
	dump_feed(midmove.ds, DUMP_REQ, (void *)create_parent, sizeof(create_parent), NULL, 0);
	create_parent[2] = 51;
	dump_feed(midmove.ds, DUMP_REQ, (void *)create_parent, sizeof(create_parent), NULL, 0);
	midmove.overlays[0].ready = 1;
	midmove.overlays[0].reparenting = 1; /* destroy+sync on ids[5]/ids[7] in flight */
	midmove.overlays[0].surface = midmove.events.ids[4];
	midmove.overlays[0].parent = 50; midmove.overlays[0].target_parent = 51;
	midmove.events.guarded_live[3] = midmove.events.guarded_live[4] = 1;
	midmove.events.guarded_live[5] = midmove.events.guarded_live[7] = 1;
	uint32_t collide_mid[] = {1, 12u << 16, midmove.events.ids[4]};
	assert(!guarded_request_feed(&midmove, collide_mid, sizeof(collide_mid), NULL, 0));
	assert(midmove.guard_surface == 1 && midmove.guard_surface_parent == 51);
	assert(midmove.to_up.head && midmove.to_up.head->len == 5 * sizeof(uint32_t));
	uint32_t only_surface[5];
	memcpy(only_surface, midmove.to_up.head->data, sizeof(only_surface));
	assert(only_surface[0] == 6015 && only_surface[1] == (8u << 16)); /* no second subsurface destroy */
	assert(!guard_surface_progress(&midmove));
	deleted(&midmove.events, 6016);
	deleted(&midmove.events, 6018);
	assert(!guard_surface_progress(&midmove)); /* surrendered ID still live */
	deleted(&midmove.events, 6015);
	assert(!guard_surface_progress(&midmove)); /* our sync still in flight */
	deleted(&midmove.events, 6011);
	assert(guard_surface_progress(&midmove) == 1 && !midmove.guard_surface);
	assert(midmove.overlays[0].parent == 51 && !midmove.overlays[0].reparenting);
	assert(midmove.overlays[0].surface == 6012);
	uint32_t mid_sub[5];
	for (struct chunk *ck = midmove.to_up.head; ck; ck = ck->next)
		if (ck->len == sizeof(mid_sub)) memcpy(mid_sub, ck->data, sizeof(mid_sub));
	assert(mid_sub[3] == 6012 && mid_sub[4] == 51);
	assert(midmove.to_up.tail->len == sizeof(collide_mid));
	assert(!memcmp(midmove.to_up.tail->data, collide_mid, sizeof(collide_mid)));
	queue_free(&midmove.to_up);
	wayland_requests_free(&midmove.guarded_requests);
	wayland_events_free(&midmove.events);
	dump_free(midmove.ds);
	struct conn early = {.ds = dump_new(4, 1)};
	early.events.nids = PROXY_ID_LIMIT; early.events.guarded_mode = 1;
	for (size_t i = 0; i < early.events.nids; i++) early.events.ids[i] = 6011 + i;
	int early_pipe[2]; assert(!pipe(early_pipe));
	uint32_t startup[] = {1, (12u << 16) | 1, 2, 1, 12u << 16, 3};
	assert(!early_request_feed(&early, startup, 5, &early_pipe[0], 1));
	assert(!early.to_up.head && early.nrequest_fds == 1);
	assert(!early_request_feed(&early, (char *)startup + 5, sizeof(startup) - 5, NULL, 0));
	assert(early.to_up.head && early.to_up.head->nfds == 0 && early.nrequest_fds == 1);
	advertised(early.ds, 4, "wl_subcompositor", 1);
	advertised(early.ds, 8, "wl_shm", 2);
	assert(!guard_prepare(&early) && early.guard_prepared);
	uint32_t next[] = {1, 12u << 16, 4};
	assert(!guarded_request_feed(&early, next, sizeof(next), NULL, 0));
	assert(early.to_up.tail->nfds == 1 && !early.nrequest_fds);
	for (int i = 0; i < POINTER_LIMIT; i++) pointer_overlay_free(&early.overlays[i]);
	queue_free(&early.to_up); close(early_pipe[1]);
	wayland_requests_free(&early.guarded_requests);
	wayland_events_free(&early.events);
	dump_free(early.ds);
	struct conn pending = {.ds = dump_new(5, 1)};
	pending.events.nids = PROXY_ID_LIMIT;
	pending.events.guarded_mode = pending.events.reserve_enabled = 1;
	for (size_t i = 0; i < pending.events.nids; i++) pending.events.ids[i] = 6011 + i;
	int held[2]; assert(!pipe(held));
	uint32_t initial[] = {1, (12u << 16) | 1, 2, 99, 8u << 16};
	assert(!early_request_feed(&pending, initial, sizeof(initial), &held[0], 1));
	assert(pending.early_barrier && !pending.guard_teardown && pending.nrequest_fds == 1);
	assert(pending.guarded_requests.len == 8 && pending.events.guarded_live[0]);
	advertised(pending.ds, 4, "wl_subcompositor", 1);
	advertised(pending.ds, 8, "wl_shm", 2);
	assert(!guard_prepare(&pending) && pending.guard_prepared);
	early_barrier_finish(&pending);
	assert(pending.early_barrier); /* callback ID still belongs to proxy */
	deleted(&pending.events, 6011);
	early_barrier_finish(&pending);
	assert(!pending.early_barrier && !pending.guard_teardown);
	assert(!guarded_request_feed(&pending, NULL, 0, NULL, 0));
	assert(pending.to_up.tail->nfds == 1 && !pending.nrequest_fds);
	for (int i = 0; i < POINTER_LIMIT; i++) pointer_overlay_free(&pending.overlays[i]);
	queue_free(&pending.to_up); close(held[1]);
	wayland_requests_free(&pending.guarded_requests);
	wayland_events_free(&pending.events); dump_free(pending.ds);
	struct conn v1 = {.ds = dump_new(7, 1)};
	v1.events.nids = PROXY_ID_LIMIT;
	v1.events.guarded_mode = v1.events.reserve_enabled = 1;
	for (size_t i = 0; i < v1.events.nids; i++) v1.events.ids[i] = 6011 + i;
	int app_fd[2]; assert(!pipe(app_fd));
	uint32_t v1_requests[15] = {1, (12u << 16) | 1, 2,
		2, 32u << 16, 8, 7};
	memcpy(v1_requests + 7, "wl_shm", 7);
	v1_requests[9] = 1; v1_requests[10] = 4;
	v1_requests[11] = 4; v1_requests[12] = 16u << 16;
	v1_requests[13] = 5; v1_requests[14] = 4096;
	assert(!early_request_feed(&v1, v1_requests, sizeof(v1_requests), &app_fd[0], 1));
	struct dump_globals info; dump_globals_info(v1.ds, &info);
	assert(info.shm == 4 && v1.early_barrier && v1.guarded_requests.len == 16);
	advertised(v1.ds, 4, "wl_subcompositor", 1);
	advertised(v1.ds, 8, "wl_shm", 1);
	assert(!guard_prepare(&v1) && v1.guard_prepared && v1.events.borrowed_shm == 4);
	deleted(&v1.events, 6011); early_barrier_finish(&v1);
	assert(!v1.guard_teardown && !v1.early_barrier);
	assert(!guarded_request_feed(&v1, NULL, 0, NULL, 0));
	assert(v1.to_up.tail->nfds == 1 && !v1.nrequest_fds);
	for (int i = 0; i < POINTER_LIMIT; i++) pointer_overlay_free(&v1.overlays[i]);
	queue_free(&v1.to_up); close(app_fd[1]);
	wayland_requests_free(&v1.guarded_requests);
	wayland_events_free(&v1.events); dump_free(v1.ds);
	struct conn gpu = {.ds = dump_new(8, 1)};
	gpu.events.nids = PROXY_ID_LIMIT;
	gpu.events.guarded_mode = gpu.events.reserve_enabled = 1;
	for (size_t i = 0; i < gpu.events.nids; i++) gpu.events.ids[i] = 6011 + i;
	dump_feed(gpu.ds, DUMP_REQ, (void *)get_registry, sizeof(get_registry), NULL, 0);
	advertised(gpu.ds, 4, "wl_subcompositor", 1);
	advertised(gpu.ds, 8, "wl_shm", 1);
	assert(!guard_prepare(&gpu) && !gpu.guard_prepared);
	deleted(&gpu.events, 3); /* an application callback ID, withheld */
	assert(gpu.events.permanent_id == 3);
	assert(!guard_prepare(&gpu) && gpu.guard_prepared);
	assert(gpu.events.borrowed_shm == 3 && !gpu.guard_shm_bound);
	gpu.guard_teardown = 1;
	assert(!overlay_guard_teardown(&gpu) && gpu.guard_teardown == 2);
	for (size_t i = 0; i < gpu.events.nids; i++)
		if (gpu.events.guarded_live[i]) deleted(&gpu.events, gpu.events.ids[i]);
	assert(overlay_guard_teardown(&gpu));
	assert(gpu.events.permanent_id == 3 && !gpu.events.guarded_mode);
	uint32_t format_event[] = {3, 12u << 16, 0};
	unsigned char *filtered; size_t filtered_len;
	assert(!wayland_events_feed(&gpu.events, format_event, sizeof(format_event), &filtered, &filtered_len));
	assert(!filtered_len); free(filtered);
	queue_free(&gpu.to_up); wayland_events_free(&gpu.events); dump_free(gpu.ds);
	struct conn fallback = {.ds = dump_new(6, 1)};
	fallback.events.nids = PROXY_ID_LIMIT;
	fallback.events.guarded_mode = fallback.events.reserve_enabled = 1;
	for (size_t i = 0; i < fallback.events.nids; i++) fallback.events.ids[i] = 6011 + i;
	assert(!early_request_feed(&fallback, initial, sizeof(initial), NULL, 0));
	assert(fallback.early_barrier && !fallback.guard_teardown);
	deleted(&fallback.events, 6011);
	early_barrier_finish(&fallback);
	assert(!fallback.early_barrier && fallback.guard_teardown);
	queue_free(&fallback.to_up); wayland_requests_free(&fallback.guarded_requests);
	wayland_events_free(&fallback.events); dump_free(fallback.ds);
	puts("guard teardown waits for private ID release");
}
