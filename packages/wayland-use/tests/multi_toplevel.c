#define main wayluse_main
#include "../wayluse.c"
#undef main
#include <assert.h>
#include <sys/mman.h>

static void req_fds(struct dump_state *s, uint32_t id, uint32_t op,
		    const void *body, size_t n, const int *fds, int nfds)
{
	unsigned char b[256] = { 0 };
	uint32_t h = ((uint32_t)(8 + n) << 16) | op;
	assert(n + 8 <= sizeof(b));
	memcpy(b, &id, 4);
	memcpy(b + 4, &h, 4);
	if (n)
		memcpy(b + 8, body, n);
	dump_feed(s, DUMP_REQ, b, n + 8, fds, nfds);
}

static void req(struct dump_state *s, uint32_t id, uint32_t op,
		const void *body, size_t n)
{
	req_fds(s, id, op, body, n, NULL, 0);
}

static void ev(struct dump_state *s, uint32_t id, uint32_t op,
	       const void *body, size_t n)
{
	unsigned char b[256] = { 0 };
	uint32_t h = ((uint32_t)(8 + n) << 16) | op;
	assert(n + 8 <= sizeof(b));
	memcpy(b, &id, 4);
	memcpy(b + 4, &h, 4);
	if (n)
		memcpy(b + 8, body, n);
	dump_feed(s, DUMP_EV, b, n + 8, NULL, 0);
}

static size_t drain_queue(struct queue *q, uint8_t *buf, size_t cap)
{
	size_t total = 0;
	while (q->head) {
		struct chunk *ck = q->head;
		q->head = ck->next;
		if (!q->head)
			q->tail = NULL;
		q->bytes -= ck->len - ck->off;
		assert(total + (ck->len - ck->off) <= cap);
		memcpy(buf + total, ck->data + ck->off, ck->len - ck->off);
		total += ck->len - ck->off;
		free(ck);
	}
	return total;
}

static int wire_has_ev(const uint8_t *buf, size_t len, uint32_t want_oid,
		       uint16_t want_op, uint32_t want_arg1, int check_arg1)
{
	for (size_t off = 0; off + 8 <= len;) {
		uint32_t oid;
		uint16_t op, mlen;
		memcpy(&oid, buf + off, 4);
		memcpy(&op, buf + off + 4, 2);
		memcpy(&mlen, buf + off + 6, 2);
		assert(mlen >= 8 && (mlen & 3) == 0 && off + mlen <= len);
		if (oid == want_oid && op == want_op) {
			if (!check_arg1)
				return 1;
			assert(mlen >= 16);
			uint32_t a1;
			memcpy(&a1, buf + off + 12, 4);
			if (a1 == want_arg1)
				return 1;
		}
		off += mlen;
	}
	return 0;
}

static void flush_one_step(struct conn *c)
{
	assert(c->inj_head != NULL);
	uint64_t future = mstime64() + 60000;
	c->inj_head->due_ms = 0;
	for (struct inj_step *p = c->inj_head->next; p; p = p->next)
		p->due_ms = future;
	int timeout = -1;
	inj_flush_due(c, &timeout);
}

static void add_popup(struct dump_state *ds, uint32_t surf, uint32_t xs,
		      uint32_t popup, uint32_t parent_xs)
{
	req(ds, 3, 0, &surf, 4); /* wl_compositor.create_surface */
	uint32_t xsp[] = { xs, surf };
	req(ds, 5, 2, xsp, sizeof(xsp)); /* xdg_wm_base.get_xdg_surface */
	uint32_t xpop[] = { popup, parent_xs, 99 };
	req(ds, xs, 2, xpop, sizeof(xpop)); /* xdg_surface.get_popup */
	int32_t cfg[] = { 8, 28, 291, 318 };
	ev(ds, popup, 0, cfg, sizeof(cfg)); /* xdg_popup.configure */
}

static void destroy_popup(struct dump_state *ds, uint32_t surf, uint32_t xs,
			  uint32_t popup)
{
	req(ds, popup, 0, NULL, 0); /* xdg_popup.destroy */
	req(ds, xs, 0, NULL, 0);    /* xdg_surface.destroy */
	req(ds, surf, 0, NULL, 0);  /* wl_surface.destroy */
	ev(ds, 1, 1, &popup, 4);    /* wl_display.delete_id */
	ev(ds, 1, 1, &xs, 4);
	ev(ds, 1, 1, &surf, 4);
}

static void req_str(struct dump_state *s, uint32_t id, uint32_t op,
		    const char *str)
{
	unsigned char b[128] = { 0 };
	uint32_t len = (uint32_t)strlen(str) + 1;
	size_t pad = (len + 3) & ~3u;
	memcpy(b, &len, 4);
	memcpy(b + 4, str, len);
	req(s, id, op, b, 4 + pad);
}

static void bind_iface(struct dump_state *s, uint32_t name, const char *iface,
		       uint32_t ver, uint32_t id)
{
	unsigned char b[96] = { 0 };
	uint32_t len = (uint32_t)strlen(iface) + 1;
	size_t pad = (len + 3) & ~3u;
	memcpy(b, &name, 4);
	memcpy(b + 4, &len, 4);
	memcpy(b + 8, iface, len);
	memcpy(b + 8 + pad, &ver, 4);
	memcpy(b + 12 + pad, &id, 4);
	req(s, 2, 0, b, 16 + pad);
}

static void commit_solid_shm(struct dump_state *s, uint32_t shm_id,
			     uint32_t pool_id, uint32_t buf_id,
			     uint32_t surf_id, uint32_t argb)
{
	int fd = memfd_create("test-shm", MFD_CLOEXEC);
	assert(fd >= 0);
	size_t sz = 4 * 4 * 4;
	assert(ftruncate(fd, (off_t)sz) == 0);
	uint32_t *px = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	assert(px != MAP_FAILED);
	for (int i = 0; i < 16; i++)
		px[i] = argb;
	munmap(px, sz);

	uint32_t pool_args[2] = { pool_id, (uint32_t)sz };
	req_fds(s, shm_id, 0, pool_args, sizeof(pool_args), &fd, 1);
	close(fd);

	/* wl_shm_pool.create_buffer: id, offset, w, h, stride, format(0=ARGB8888) */
	uint32_t buf_args[6] = { buf_id, 0, 4, 4, 16, 0 };
	req(s, pool_id, 0, buf_args, sizeof(buf_args));

	/* wl_surface.attach(buf, 0, 0) + commit */
	uint32_t att_args[3] = { buf_id, 0, 0 };
	req(s, surf_id, 1, att_args, sizeof(att_args));
	req(s, surf_id, 6, NULL, 0);
}

int main(void)
{
	struct conn conn = { .id = 7, .ds = dump_new(7, 1) };
	uint32_t id = 2;
	req(conn.ds, 1, 1, &id, 4); /* wl_display.get_registry -> 2 */
	bind_iface(conn.ds, 1, "wl_compositor", 4, 3);
	bind_iface(conn.ds, 2, "wl_seat", 8, 4);
	bind_iface(conn.ds, 3, "xdg_wm_base", 2, 5);
	bind_iface(conn.ds, 4, "wl_shm", 1, 20);

	/* Seat devices: pointer=21, keyboard=22 */
	id = 21; req(conn.ds, 4, 0, &id, 4);
	id = 22; req(conn.ds, 4, 1, &id, 4);

	/* Toplevel 1: surface=6, xdg_surface=8, xdg_toplevel=9 */
	id = 6; req(conn.ds, 3, 0, &id, 4);
	uint32_t xs1[] = { 8, 6 }; req(conn.ds, 5, 2, xs1, sizeof(xs1));
	id = 9; req(conn.ds, 8, 1, &id, 4);
	req_str(conn.ds, 9, 2, "Alpha");
	req_str(conn.ds, 9, 3, "AppA");

	/* Toplevel 2: surface=11, xdg_surface=12, xdg_toplevel=13 */
	id = 11; req(conn.ds, 3, 0, &id, 4);
	uint32_t xs2[] = { 12, 11 }; req(conn.ds, 5, 2, xs2, sizeof(xs2));
	id = 13; req(conn.ds, 12, 1, &id, 4);
	req_str(conn.ds, 13, 2, "Beta");
	req_str(conn.ds, 13, 3, "AppB");

	/* Popup belonging to Toplevel 1 (parent xdg_surface=8):
	 * surface=15, xdg_surface=16, xdg_popup=17 */
	id = 15; req(conn.ds, 3, 0, &id, 4);
	uint32_t xsp[] = { 16, 15 }; req(conn.ds, 5, 2, xsp, sizeof(xsp));
	uint32_t xpop[] = { 17, 8, 99 }; req(conn.ds, 16, 2, xpop, sizeof(xpop));

	/* Commit distinct solid colors to surf 6 (red) and surf 11 (blue) */
	commit_solid_shm(conn.ds, 20, 30, 31, 6, 0xffff0000u);
	commit_solid_shm(conn.ds, 20, 32, 33, 11, 0xff0000ffu);

	/* 1. dump_target_list returns both toplevels with scoped popups */
	struct dump_target list[8];
	int n = dump_target_list(conn.ds, list, 8);
	assert(n == 2);
	int saw_alpha = 0, saw_beta = 0;
	for (int i = 0; i < n; i++) {
		if (list[i].surface == 6) {
			assert(!strcmp(list[i].title, "Alpha"));
			assert(!strcmp(list[i].app_id, "AppA"));
			assert(list[i].npopups == 1 && list[i].popups[0].surface == 15);
			assert(list[i].shotbuf == 31);
			saw_alpha = 1;
		} else if (list[i].surface == 11) {
			assert(!strcmp(list[i].title, "Beta"));
			assert(!strcmp(list[i].app_id, "AppB"));
			assert(list[i].npopups == 0);
			assert(list[i].shotbuf == 33);
			saw_beta = 1;
		}
	}
	assert(saw_alpha && saw_beta);

	/* 2. dump_target_by_surface */
	struct dump_target t = { 0 };
	assert(dump_target_by_surface(conn.ds, 6, &t) == 1 && t.surface == 6);
	assert(dump_target_by_surface(conn.ds, 11, &t) == 1 && t.surface == 11);
	assert(dump_target_by_surface(conn.ds, 999, &t) == 0);

	/* 3. find_conn selectors: conn:surface, substring, bare conn */
	assert(find_conn(&conn, "7:6", &t) == &conn && t.surface == 6);
	assert(find_conn(&conn, "7:11", &t) == &conn && t.surface == 11);
	assert(find_conn(&conn, "Alpha", &t) == &conn && t.surface == 6);
	assert(find_conn(&conn, "AppB", &t) == &conn && t.surface == 11);
	assert(find_conn(&conn, "7", &t) == &conn && t.surface == 11);
	assert(find_conn(&conn, "7:999", &t) == NULL);

	/* 4. ctl list shows both surfaces */
	char cmd_list[] = "list", out[2048];
	assert(ctl_process_ex(&conn, NULL, cmd_list, out, sizeof(out)) == 1);
	assert(strstr(out, "conn=7 surface=6") && strstr(out, "title=\"Alpha\""));
	assert(strstr(out, "conn=7 surface=11") && strstr(out, "title=\"Beta\""));

	/* 5. ctl display reports wayland and x11 state */
	snprintf(wayland_name_str, sizeof(wayland_name_str), "test-wl");
	xws_display = -1;
	char cmd_d1[] = "display";
	assert(ctl_process_ex(&conn, NULL, cmd_d1, out, sizeof(out)) == 1);
	assert(!strcmp(out, "wayland=test-wl x11=none\n"));
	xws_display = 65;
	char cmd_d2[] = "display";
	assert(ctl_process_ex(&conn, NULL, cmd_d2, out, sizeof(out)) == 1);
	assert(!strcmp(out, "wayland=test-wl x11=:65\n"));
	xws_display = -1;

	/* 6. dump_shot_surface captures the requested toplevel's pixels */
	const char *p1 = "/tmp/wayluse-mt-alpha.ppm";
	const char *p2 = "/tmp/wayluse-mt-beta.ppm";
	int sw = 0, sh = 0;
	assert(dump_shot_surface(conn.ds, 6, p1, &sw, &sh) == 0 && sw == 4 && sh == 4);
	assert(dump_shot_surface(conn.ds, 11, p2, &sw, &sh) == 0 && sw == 4 && sh == 4);
	FILE *f1 = fopen(p1, "rb"), *f2 = fopen(p2, "rb");
	assert(f1 && f2);
	unsigned char b1[128] = { 0 }, b2[128] = { 0 };
	size_t n1 = fread(b1, 1, sizeof(b1), f1);
	size_t n2 = fread(b2, 1, sizeof(b2), f2);
	fclose(f1); fclose(f2);
	unlink(p1); unlink(p2);
	assert(n1 > 11 + 3 && n2 > 11 + 3);
	/* "P6\n4 4\n255\n" is 11 bytes; first pixel RGB follows */
	assert(b1[11] == 255 && b1[12] == 0 && b1[13] == 0);
	assert(b2[11] == 0 && b2[12] == 0 && b2[13] == 255);

	/* 7. Phased XWayland injection schedules steps and returns 2 (deferred) */
	conn.is_xwayland = true;
	struct conn fake_ctl = { .cfd = -1, .ufd = -1, .is_ctl = true };
	char cmd_type[] = "type 7:6 hi";
	assert(ctl_process_ex(&conn, &fake_ctl, cmd_type, out, sizeof(out)) == 2);
	assert(conn.inj_head != NULL && conn.inj_tail != NULL);
	assert(conn.inj_head != conn.inj_tail); /* multiple phased steps */
	assert(conn.inj_tail->reply_ctl == &fake_ctl);
	detach_ctl_waiter(&conn, &fake_ctl);
	assert(conn.inj_tail->reply_ctl == NULL);
	conn_free_inj(&conn);
	assert(conn.inj_head == NULL);

	/* 8. Phased XWayland click on popup that closes on BUTTON(UP):
	 * two separated motion steps precede BUTTON(DOWN) (flushing
	 * xwayland-satellite PendingEnter and GTK3's N_MOTION_EVENTS),
	 * and delayed wl_pointer.leave(dead_popup) + orphan frame are
	 * dropped while ctl still receives ok. */
	{
		int32_t cfg[] = { 8, 28, 291, 318 };
		ev(conn.ds, 17, 0, cfg, sizeof(cfg)); /* configure popup 15 */
		int sv[2];
		assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
		struct conn ctl = { .cfd = sv[0], .ufd = -1, .is_ctl = true };
		char cmd[] = "click 7:6 200 40";
		assert(ctl_process_ex(&conn, &ctl, cmd, out, sizeof(out)) == 2);
		uint8_t wire[1024];
		size_t wn;

		/* Step 1: leave(6), enter(15) */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wire_has_ev(wire, wn, 21, 1, 6, 1));
		assert(wire_has_ev(wire, wn, 21, 0, 15, 1));

		/* Step 2: pre-motion only (no button press yet) */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wire_has_ev(wire, wn, 21, 2, 0, 0));
		assert(!wire_has_ev(wire, wn, 21, 3, 0, 0));

		/* Step 3: target motion only (no button press yet) */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wire_has_ev(wire, wn, 21, 2, 0, 0));
		assert(!wire_has_ev(wire, wn, 21, 3, 0, 0));

		/* Step 4: button DOWN */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wire_has_ev(wire, wn, 21, 3, 0, 0));

		/* Step 5: button UP -> client unmaps and destroys popup 15 */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wire_has_ev(wire, wn, 21, 3, 0, 0));
		destroy_popup(conn.ds, 15, 16, 17);

		/* Step 6: leave(15) + frame must be dropped completely */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wn == 0);
		assert(conn.inj_head == NULL && ctl.dead);
		char reply[64] = { 0 };
		assert(recv(sv[1], reply, sizeof(reply) - 1, 0) > 0);
		assert(!strncmp(reply, "ok", 2));
		close(sv[0]);
		close(sv[1]);
	}

	/* 9. Popup dies on BUTTON(DOWN): BUTTON(UP) is still delivered so
	 * mouse button does not stick, while delayed leave(dead) is dropped. */
	{
		add_popup(conn.ds, 40, 41, 42, 8);
		int sv[2];
		assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
		struct conn ctl = { .cfd = sv[0], .ufd = -1, .is_ctl = true };
		char cmd[] = "click 7:6 200 40";
		assert(ctl_process_ex(&conn, &ctl, cmd, out, sizeof(out)) == 2);
		uint8_t wire[1024];
		size_t wn;

		flush_one_step(&conn); /* enter(40) */
		flush_one_step(&conn); /* pre-motion */
		flush_one_step(&conn); /* target motion */
		flush_one_step(&conn); /* button DOWN */
		drain_queue(&conn.to_cl, wire, sizeof(wire));

		destroy_popup(conn.ds, 40, 41, 42);

		/* Step 5: button UP still delivered */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wire_has_ev(wire, wn, 21, 3, 0, 0));
		assert(wire_has_ev(wire, wn, 21, 5, 0, 0));

		/* Step 6: leave(40) dropped */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wn == 0);
		assert(conn.inj_head == NULL && ctl.dead);
		char reply[64] = { 0 };
		assert(recv(sv[1], reply, sizeof(reply) - 1, 0) > 0);
		assert(!strncmp(reply, "ok", 2));
		close(sv[0]);
		close(sv[1]);
	}

	/* 10. Destroyed popup ID reused for a new wl_surface before leave:
	 * generation mismatch must still drop the stale leave. */
	{
		add_popup(conn.ds, 50, 51, 52, 8);
		int sv[2];
		assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
		struct conn ctl = { .cfd = sv[0], .ufd = -1, .is_ctl = true };
		char cmd[] = "click 7:6 200 40";
		assert(ctl_process_ex(&conn, &ctl, cmd, out, sizeof(out)) == 2);
		uint8_t wire[1024];
		size_t wn;

		flush_one_step(&conn); /* enter */
		flush_one_step(&conn); /* pre-motion */
		flush_one_step(&conn); /* target motion */
		flush_one_step(&conn); /* button DOWN */
		flush_one_step(&conn); /* button UP */
		drain_queue(&conn.to_cl, wire, sizeof(wire));

		destroy_popup(conn.ds, 50, 51, 52);
		uint32_t reused = 50;
		req(conn.ds, 3, 0, &reused, 4); /* new wl_surface reusing id 50 */

		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wn == 0);
		assert(conn.inj_head == NULL && ctl.dead);
		req(conn.ds, reused, 0, NULL, 0);
		ev(conn.ds, 1, 1, &reused, 4);
		close(sv[0]);
		close(sv[1]);
	}

	/* 11. Popup dies after enter but before BUTTON(DOWN): sequence aborts
	 * so neither stray DOWN nor unmatched UP is sent, ctl still gets ok. */
	{
		add_popup(conn.ds, 60, 61, 62, 8);
		int sv[2];
		assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
		struct conn ctl = { .cfd = sv[0], .ufd = -1, .is_ctl = true };
		char cmd[] = "click 7:6 200 40";
		assert(ctl_process_ex(&conn, &ctl, cmd, out, sizeof(out)) == 2);
		uint8_t wire[1024];
		size_t wn;

		flush_one_step(&conn); /* enter(60) */
		drain_queue(&conn.to_cl, wire, sizeof(wire));
		destroy_popup(conn.ds, 60, 61, 62);

		/* Remaining steps must emit nothing */
		for (int i = 0; i < 5; i++)
			flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wn == 0);
		assert(conn.inj_head == NULL && ctl.dead);
		char reply[64] = { 0 };
		assert(recv(sv[1], reply, sizeof(reply) - 1, 0) > 0);
		assert(!strncmp(reply, "ok", 2));
		close(sv[0]);
		close(sv[1]);
	}

	/* 12. Phased keyboard command where popup dies before wl_keyboard.leave */
	{
		add_popup(conn.ds, 70, 71, 72, 8);
		int sv[2];
		assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
		struct conn ctl = { .cfd = sv[0], .ufd = -1, .is_ctl = true };
		char cmd[] = "key 7:6 esc";
		assert(ctl_process_ex(&conn, &ctl, cmd, out, sizeof(out)) == 2);
		uint8_t wire[1024];
		size_t wn;

		flush_one_step(&conn); /* keyboard enter(70) */
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wire_has_ev(wire, wn, 22, 1, 70, 1));

		flush_one_step(&conn); /* key down + up */
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wire_has_ev(wire, wn, 22, 3, 0, 0));

		destroy_popup(conn.ds, 70, 71, 72);

		flush_one_step(&conn); /* keyboard leave(70) dropped */
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(wn == 0);
		assert(conn.inj_head == NULL && ctl.dead);
		char reply[64] = { 0 };
		assert(recv(sv[1], reply, sizeof(reply) - 1, 0) > 0);
		assert(!strcmp(reply, "ok\n"));
		close(sv[0]);
		close(sv[1]);
	}

	/* 13. xdg_popup.grab after an earlier real press: dropped when triggered
	 * by forged input (so strict compositors don't reject a stale grab and
	 * kill the popup with popup_done), kept when triggered by real press. */
	{
		/* Real user button press records real_serial = 9999 */
		uint32_t real_btn[] = { 9999, 1000, 0x110, 1 };
		ev(conn.ds, 21, 3, real_btn, sizeof(real_btn));

		/* Subsequent forged click injects synthetic press serial 77 */
		uint32_t forged_btn[] = { 77, 1020, 0x110, 1 };
		dump_set_injecting(conn.ds, 1);
		ev(conn.ds, 21, 3, forged_btn, sizeof(forged_btn));
		dump_set_injecting(conn.ds, 0);

		add_popup(conn.ds, 80, 81, 82, 8);
		uint32_t grab_forged[4] = { 82, (16u << 16) | 1u, 20, 77 };
		size_t outn = dump_splice_req(conn.ds, (uint8_t *)grab_forged,
					      sizeof(grab_forged));
		assert(outn == 0); /* dropped, not patched to stale 9999 */
		destroy_popup(conn.ds, 80, 81, 82);

		/* New real user press restores normal popup grabbing */
		uint32_t real_btn2[] = { 10001, 2000, 0x110, 1 };
		ev(conn.ds, 21, 3, real_btn2, sizeof(real_btn2));
		add_popup(conn.ds, 83, 84, 85, 8);
		uint32_t grab_real[4] = { 85, (16u << 16) | 1u, 20, 10001 };
		outn = dump_splice_req(conn.ds, (uint8_t *)grab_real,
				       sizeof(grab_real));
		assert(outn == sizeof(grab_real));
		assert(grab_real[3] == 10001);
		destroy_popup(conn.ds, 83, 84, 85);
	}

	dump_free(conn.ds);
	puts("multi-toplevel list, selector, per-surface shot, display and phased xwayland passed");
	return 0;
}
