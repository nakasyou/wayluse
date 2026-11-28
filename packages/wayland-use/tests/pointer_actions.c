#define main wayluse_main
#include "../wayluse.c"
#include "control_rpc_fixture.h"
#undef main
#include <assert.h>

static void req(struct dump_state *s, uint32_t id, uint32_t op,
		const void *body, size_t n)
{
	unsigned char b[256] = { 0 };
	uint32_t h = ((uint32_t)(8 + n) << 16) | op;
	assert(n + 8 <= sizeof(b));
	memcpy(b, &id, 4);
	memcpy(b + 4, &h, 4);
	if (n)
		memcpy(b + 8, body, n);
	dump_feed(s, DUMP_REQ, b, n + 8, NULL, 0);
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

static void add_popup(struct dump_state *ds, uint32_t surf, uint32_t xs,
		      uint32_t popup, uint32_t parent_xs)
{
	req(ds, 3, 0, &surf, 4);
	uint32_t xsp[] = { xs, surf };
	req(ds, 5, 2, xsp, sizeof(xsp));
	uint32_t xpop[] = { popup, parent_xs, 99 };
	req(ds, xs, 2, xpop, sizeof(xpop));
	int32_t cfg[] = { 10, 20, 200, 150 };
	ev(ds, popup, 0, cfg, sizeof(cfg));
}

static void destroy_popup(struct dump_state *ds, uint32_t surf, uint32_t xs,
			  uint32_t popup)
{
	req(ds, popup, 0, NULL, 0);
	req(ds, xs, 0, NULL, 0);
	req(ds, surf, 0, NULL, 0);
	ev(ds, 1, 1, &popup, 4);
	ev(ds, 1, 1, &xs, 4);
	ev(ds, 1, 1, &surf, 4);
}

struct wire_ev {
	uint32_t oid;
	uint16_t op;
	uint32_t args[8];
	int nargs;
};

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

static int parse_wire(const uint8_t *buf, size_t len,
		      struct wire_ev *evs, int max_evs)
{
	int n = 0;
	for (size_t off = 0; off + 8 <= len;) {
		uint32_t oid;
		uint16_t op, mlen;
		memcpy(&oid, buf + off, 4);
		memcpy(&op, buf + off + 4, 2);
		memcpy(&mlen, buf + off + 6, 2);
		assert(mlen >= 8 && (mlen & 3) == 0 && off + mlen <= len);
		assert(n < max_evs);
		evs[n].oid = oid;
		evs[n].op = op;
		evs[n].nargs = (int)((mlen - 8) / 4);
		assert(evs[n].nargs <= 8);
		for (int i = 0; i < evs[n].nargs; i++)
			memcpy(&evs[n].args[i], buf + off + 8 + (size_t)i * 4, 4);
		n++;
		off += mlen;
	}
	return n;
}

static int count_op(const struct wire_ev *evs, int n, uint32_t oid, uint16_t op)
{
	int c = 0;
	for (int i = 0; i < n; i++)
		if (evs[i].oid == oid && evs[i].op == op)
			c++;
	return c;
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

int main(void)
{
	/* 0. CLI command dispatch registration */
	assert(is_ctl_command("down"));
	assert(is_ctl_command("up"));
	assert(is_ctl_command("dnd"));
	assert(is_ctl_command("doubleclick"));

	struct conn conn = { .id = 7, .ds = dump_new(7, 1) };
	uint32_t id = 2;
	req(conn.ds, 1, 1, &id, 4);
	bind_iface(conn.ds, 1, "wl_compositor", 4, 3);
	bind_iface(conn.ds, 2, "wl_seat", 8, 4);
	bind_iface(conn.ds, 3, "xdg_wm_base", 2, 5);
	id = 21; req(conn.ds, 4, 0, &id, 4); /* wl_pointer = 21 */
	id = 6; req(conn.ds, 3, 0, &id, 4);  /* wl_surface = 6 */
	uint32_t xs1[] = { 8, 6 }; req(conn.ds, 5, 2, xs1, sizeof(xs1));
	id = 9; req(conn.ds, 8, 1, &id, 4);

	char out[1024];
	uint8_t wire[4096];
	struct wire_ev evs[128];
	size_t wn;
	int nev;

	/* 1. down -> move -> up (native Wayland): keeps surface entered across
	 *    down and move, releases and leaves on up. */
	{
		char c1[] = "down 7:6 50 60";
		assert(ctl_process_ex(&conn, NULL, c1, out, sizeof(out)) == 1);
		assert(!strncmp(out, "ok", 2));
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 0) == 1); /* enter */
		assert(count_op(evs, nev, 21, 2) == 1); /* motion */
		assert(count_op(evs, nev, 21, 3) == 1); /* button */
		assert(count_op(evs, nev, 21, 1) == 0); /* NO leave */
		assert(evs[0].op == 0 && evs[0].args[1] == 6 &&
		       evs[0].args[2] == 50u * 256 && evs[0].args[3] == 60u * 256);
		int saw_down = 0;
		for (int i = 0; i < nev; i++) {
			if (evs[i].op == 3) {
				assert(evs[i].args[2] == 0x110 && evs[i].args[3] == 1);
				saw_down = 1;
			}
		}
		assert(saw_down);
		assert(conn.ptr_surf == 6 && conn.ptr_nbtns == 1);

		/* move while held: motion + frame only, no enter/leave */
		char c2[] = "move 7:6 120 140";
		assert(ctl_process_ex(&conn, NULL, c2, out, sizeof(out)) == 1);
		assert(!strcmp(out, "ok\n"));
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 0) == 0);
		assert(count_op(evs, nev, 21, 1) == 0);
		assert(count_op(evs, nev, 21, 2) == 1);
		assert(count_op(evs, nev, 21, 5) == 1);
		assert(evs[0].op == 2 &&
		       evs[0].args[1] == 120u * 256 && evs[0].args[2] == 140u * 256);

		/* up without coords: releases held button and leaves */
		char c3[] = "up 7:6";
		assert(ctl_process_ex(&conn, NULL, c3, out, sizeof(out)) == 1);
		assert(!strncmp(out, "ok", 2));
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 0) == 0); /* no re-enter */
		assert(count_op(evs, nev, 21, 2) == 0); /* no extra motion */
		assert(count_op(evs, nev, 21, 3) == 1); /* button up */
		assert(count_op(evs, nev, 21, 1) == 1); /* leave */
		assert(evs[0].op == 3 && evs[0].args[2] == 0x110 && evs[0].args[3] == 0);
		assert(conn.ptr_surf == 0 && conn.ptr_nbtns == 0);

		/* move after up: normal enter + motion + leave */
		char c4[] = "move 7:6 10 20";
		assert(ctl_process_ex(&conn, NULL, c4, out, sizeof(out)) == 1);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 0) == 1);
		assert(count_op(evs, nev, 21, 2) == 1);
		assert(count_op(evs, nev, 21, 1) == 1);
	}

	/* 2. Multi-button hold: down left -> down right -> up right -> up x y */
	{
		char c1[] = "down 7:6 30 40 left";
		assert(ctl_process_ex(&conn, NULL, c1, out, sizeof(out)) == 1);
		drain_queue(&conn.to_cl, wire, sizeof(wire));

		char c2[] = "down 7:6 35 45 right";
		assert(ctl_process_ex(&conn, NULL, c2, out, sizeof(out)) == 1);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 0) == 0); /* already entered */
		assert(count_op(evs, nev, 21, 1) == 0);
		assert(count_op(evs, nev, 21, 3) == 1);
		assert(conn.ptr_nbtns == 2);

		char c3[] = "up 7:6 right";
		assert(ctl_process_ex(&conn, NULL, c3, out, sizeof(out)) == 1);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 3) == 1);
		assert(count_op(evs, nev, 21, 1) == 0); /* left still held */
		assert(evs[0].op == 3 && evs[0].args[2] == 0x111 && evs[0].args[3] == 0);
		assert(conn.ptr_nbtns == 1);

		char c4[] = "up 7:6 40 50";
		assert(ctl_process_ex(&conn, NULL, c4, out, sizeof(out)) == 1);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 2) == 1); /* moved to 40,50 */
		assert(count_op(evs, nev, 21, 3) == 1); /* released left */
		assert(count_op(evs, nev, 21, 1) == 1); /* left surface */
		assert(evs[0].op == 2 &&
		       evs[0].args[1] == 40u * 256 && evs[0].args[2] == 50u * 256);
		assert(conn.ptr_nbtns == 0 && conn.ptr_surf == 0);
	}

	/* 3. Standalone up without prior down */
	{
		char c1[] = "up 7:6 80 90 middle";
		assert(ctl_process_ex(&conn, NULL, c1, out, sizeof(out)) == 1);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 0) == 1);
		assert(count_op(evs, nev, 21, 2) == 1);
		assert(count_op(evs, nev, 21, 3) == 1);
		assert(count_op(evs, nev, 21, 1) == 1);
		for (int i = 0; i < nev; i++)
			if (evs[i].op == 3)
				assert(evs[i].args[2] == 0x112 && evs[i].args[3] == 0);
	}

	/* 4. Dangling down followed by click releases held button & leaves first */
	{
		char c1[] = "down 7:6 10 10";
		assert(ctl_process_ex(&conn, NULL, c1, out, sizeof(out)) == 1);
		drain_queue(&conn.to_cl, wire, sizeof(wire));
		assert(conn.ptr_nbtns == 1);

		char c2[] = "click 7:6 20 20";
		assert(ctl_process_ex(&conn, NULL, c2, out, sizeof(out)) == 1);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		/* First button(0) + leave(6) before new enter(6) */
		assert(evs[0].op == 3 && evs[0].args[3] == 0);
		assert(count_op(evs, nev, 21, 1) == 2);
		assert(count_op(evs, nev, 21, 0) == 1);
		assert(conn.ptr_nbtns == 0 && conn.ptr_surf == 0);
	}

	/* 5. doubleclick (sync): enter, motion, 4 button events (1,0,1,0), leave */
	{
		char c1[] = "doubleclick 7:6 75 85 right";
		assert(ctl_process_ex(&conn, NULL, c1, out, sizeof(out)) == 1);
		assert(!strncmp(out, "ok", 2));
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 0) == 1);
		assert(count_op(evs, nev, 21, 2) == 1);
		assert(count_op(evs, nev, 21, 3) == 4);
		assert(count_op(evs, nev, 21, 1) == 1);
		uint32_t states[4], times[4];
		int bi = 0;
		for (int i = 0; i < nev; i++) {
			if (evs[i].op == 3) {
				assert(evs[i].args[2] == 0x111);
				times[bi] = evs[i].args[1];
				states[bi] = evs[i].args[3];
				bi++;
			}
		}
		assert(bi == 4);
		assert(states[0] == 1 && states[1] == 0 &&
		       states[2] == 1 && states[3] == 0);
		assert(times[1] > times[0] && times[2] > times[1] &&
		       times[3] > times[2]);
	}

	/* 6. doubleclick (phased native Wayland): 5 steps + reply */
	{
		int sv[2];
		assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
		struct conn ctl = test_ctl_connection(sv[0]);
		char c1[] = "doubleclick 7:6 90 95";
		assert(ctl_process_ex(&conn, &ctl, c1, out, sizeof(out)) == 2);

		/* Step 1: enter + motion + down1 */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 0) == 1);
		assert(count_op(evs, nev, 21, 2) == 1);
		assert(count_op(evs, nev, 21, 3) == 1);

		/* Step 2: up1 */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 3) == 1 && evs[0].args[3] == 0);

		/* Step 3: down2 */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 3) == 1 && evs[0].args[3] == 1);

		/* Step 4: up2 */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 3) == 1 && evs[0].args[3] == 0);

		/* Step 5: leave + reply */
		flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 1) == 1);
		assert(conn.inj_head == NULL && ctl.rpc_replied);
		char reply[128] = { 0 };
		test_ctl_read_reply(&ctl, sv[1], reply, sizeof(reply));
		assert(!strncmp(reply, "ok", 2));
		close(sv[0]);
		close(sv[1]);
	}

	/* 7. dnd (sync): enter(from), down, interpolated motions to (to), up, leave */
	{
		char c1[] = "dnd 7:6 10 20 130 140";
		assert(ctl_process_ex(&conn, NULL, c1, out, sizeof(out)) == 1);
		assert(!strncmp(out, "ok", 2));
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 0) == 1);
		assert(count_op(evs, nev, 21, 3) == 2);
		assert(count_op(evs, nev, 21, 1) == 1);
		int motions_between = 0, in_drag = 0;
		int32_t last_x = 0, last_y = 0;
		for (int i = 0; i < nev; i++) {
			if (evs[i].op == 3 && evs[i].args[3] == 1)
				in_drag = 1;
			else if (evs[i].op == 3 && evs[i].args[3] == 0)
				in_drag = 0;
			else if (evs[i].op == 2 && in_drag) {
				last_x = (int32_t)evs[i].args[1] / 256;
				last_y = (int32_t)evs[i].args[2] / 256;
				motions_between++;
			}
		}
		assert(motions_between >= 5);
		assert(last_x == 130 && last_y == 140);
	}

	/* 8. dnd (phased native Wayland) with negative target coords & custom button */
	{
		char mkptr[] = "pointer create --id 2";
		assert(ctl_process_ex(&conn, NULL, mkptr, out, sizeof(out)) == 1);
		int sv[2];
		assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
		struct conn ctl = test_ctl_connection(sv[0]);
		char c1[] = "dnd 7:6 50 50 -10 -20 right --pointer 2";
		assert(ctl_process_ex(&conn, &ctl, c1, out, sizeof(out)) == 2);

		uint8_t all[4096];
		size_t total = 0;
		int steps = 0;
		while (conn.inj_head) {
			flush_one_step(&conn);
			size_t n = drain_queue(&conn.to_cl, all + total, sizeof(all) - total);
			total += n;
			steps++;
		}
		assert(steps >= 8 && ctl.rpc_replied);
		nev = parse_wire(all, total, evs, 128);
		assert(count_op(evs, nev, 21, 0) == 1);
		assert(count_op(evs, nev, 21, 3) == 2);
		assert(count_op(evs, nev, 21, 1) == 1);
		int32_t last_x = 0, last_y = 0;
		for (int i = 0; i < nev; i++) {
			if (evs[i].op == 3)
				assert(evs[i].args[2] == 0x111);
			if (evs[i].op == 2) {
				last_x = (int32_t)evs[i].args[1] / 256;
				last_y = (int32_t)evs[i].args[2] / 256;
			}
		}
		assert(last_x == -10 && last_y == -20);
		char reply[128] = { 0 };
		test_ctl_read_reply(&ctl, sv[1], reply, sizeof(reply));
		assert(!strncmp(reply, "ok", 2));
		close(sv[0]);
		close(sv[1]);
	}

	/* 9. XWayland popup dies mid-dnd after button DOWN:
	 *    button UP still delivered, dead popup leave dropped. */
	{
		conn.is_xwayland = true;
		add_popup(conn.ds, 40, 41, 42, 8);
		int sv[2];
		assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
		struct conn ctl = test_ctl_connection(sv[0]);
		char c1[] = "dnd 7:6 30 40 90 100";
		assert(ctl_process_ex(&conn, &ctl, c1, out, sizeof(out)) == 2);

		/* enter, pre-motion, motion, button DOWN */
		for (int i = 0; i < 4; i++)
			flush_one_step(&conn);
		wn = drain_queue(&conn.to_cl, wire, sizeof(wire));
		nev = parse_wire(wire, wn, evs, 128);
		assert(count_op(evs, nev, 21, 3) == 1);

		/* Popup dies mid-drag */
		destroy_popup(conn.ds, 40, 41, 42);

		uint8_t rest[4096];
		size_t rlen = 0;
		while (conn.inj_head) {
			flush_one_step(&conn);
			rlen += drain_queue(&conn.to_cl, rest + rlen, sizeof(rest) - rlen);
		}
		nev = parse_wire(rest, rlen, evs, 128);
		/* button UP delivered, leave(40) dropped */
		assert(count_op(evs, nev, 21, 3) == 1);
		assert(count_op(evs, nev, 21, 1) == 0);
		for (int i = 0; i < nev; i++)
			if (evs[i].op == 3)
				assert(evs[i].args[3] == 0);
		assert(ctl.rpc_replied);
		char reply[128] = { 0 };
		test_ctl_read_reply(&ctl, sv[1], reply, sizeof(reply));
		assert(!strncmp(reply, "ok", 2));
		close(sv[0]);
		close(sv[1]);
		conn.is_xwayland = false;
	}

	/* 10. Error validation */
	{
		char e1[] = "down 7:6 10";
		assert(ctl_process_ex(&conn, NULL, e1, out, sizeof(out)) == 1);
		assert(strstr(out, "err down needs x y"));

		char e2[] = "down 7:6 abc 10";
		assert(ctl_process_ex(&conn, NULL, e2, out, sizeof(out)) == 1);
		assert(!strcmp(out, "err invalid coordinates\n"));

		char e3[] = "down 7:6 10 20 bogus";
		assert(ctl_process_ex(&conn, NULL, e3, out, sizeof(out)) == 1);
		assert(!strcmp(out, "err invalid button\n"));

		char e4[] = "up 7:6 bogus";
		assert(ctl_process_ex(&conn, NULL, e4, out, sizeof(out)) == 1);
		assert(!strcmp(out, "err invalid button\n"));

		char e5[] = "up 7:6 10 20 30 40";
		assert(ctl_process_ex(&conn, NULL, e5, out, sizeof(out)) == 1);
		assert(!strcmp(out, "err invalid up options\n"));

		char e6[] = "dnd 7:6 10 20 30";
		assert(ctl_process_ex(&conn, NULL, e6, out, sizeof(out)) == 1);
		assert(strstr(out, "err dnd needs fromx fromy tox toy"));

		char e7[] = "dnd 7:6 10 20 30 abc";
		assert(ctl_process_ex(&conn, NULL, e7, out, sizeof(out)) == 1);
		assert(!strcmp(out, "err invalid coordinates\n"));

		char e8[] = "doubleclick 7:6 10 20 --pointer 99";
		assert(ctl_process_ex(&conn, NULL, e8, out, sizeof(out)) == 1);
		assert(!strcmp(out, "err invalid pointer ID\n"));
	}

	queue_free(&conn.to_cl);
	queue_free(&conn.to_up);
	dump_free(conn.ds);
	puts("pointer actions (down, up, dnd, doubleclick) passed");
	return 0;
}
