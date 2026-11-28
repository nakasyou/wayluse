#define main wayluse_main
#include "../wayluse.c"
#undef main
#include <assert.h>
#include <sys/mman.h>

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

static void bind_iface(struct dump_state *s, uint32_t reg_id, uint32_t name,
		       const char *iface, uint32_t ver, uint32_t new_id)
{
	unsigned char b[128] = { 0 };
	uint32_t len = (uint32_t)strlen(iface) + 1;
	size_t pad = (len + 3) & ~3u;
	memcpy(b, &name, 4);
	memcpy(b + 4, &len, 4);
	memcpy(b + 8, iface, len);
	memcpy(b + 8 + pad, &ver, 4);
	memcpy(b + 12 + pad, &new_id, 4);
	req(s, reg_id, 0, b, 16 + pad);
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

struct wire_ev {
	uint32_t oid;
	uint16_t op;
	uint16_t len;
	uint32_t args[6];
};

static int parse_wire(const uint8_t *buf, size_t len, struct wire_ev *out,
		      int cap)
{
	int n = 0;
	for (size_t off = 0; off + 8 <= len;) {
		uint32_t oid;
		uint16_t op, mlen;
		memcpy(&oid, buf + off, 4);
		memcpy(&op, buf + off + 4, 2);
		memcpy(&mlen, buf + off + 6, 2);
		assert(mlen >= 8 && (mlen & 3) == 0 && off + mlen <= len);
		if (n < cap) {
			memset(&out[n], 0, sizeof(out[n]));
			out[n].oid = oid;
			out[n].op = op;
			out[n].len = mlen;
			int nargs = (mlen - 8) / 4;
			if (nargs > 6)
				nargs = 6;
			for (int i = 0; i < nargs; i++)
				memcpy(&out[n].args[i], buf + off + 8 + i * 4,
				       4);
		}
		n++;
		off += mlen;
	}
	return n;
}

static int count_op(const struct wire_ev *evs, int n, uint32_t oid, uint16_t op)
{
	int c = 0;
	for (int i = 0; i < n; i++) {
		if (evs[i].oid == oid && evs[i].op == op)
			c++;
	}
	return c;
}

static void test_multi_seat_broadcast(void)
{
	struct conn conn = { .id = 10, .ds = dump_new(10, 1) };
	/* Two registries on the same Wayland connection (Firefox GTK3 + Gecko). */
	uint32_t id = 2;
	req(conn.ds, 1, 1, &id, 4); /* wl_display.get_registry -> 2 */
	id = 34;
	req(conn.ds, 1, 1, &id, 4); /* wl_display.get_registry -> 34 */

	bind_iface(conn.ds, 2, 1, "wl_compositor", 4, 3);
	bind_iface(conn.ds, 2, 2, "xdg_wm_base", 5, 5);
	bind_iface(conn.ds, 2, 3, "wl_seat", 5, 23);
	bind_iface(conn.ds, 34, 3, "wl_seat", 8, 49);

	/* Toplevel surface 66 */
	id = 66;
	req(conn.ds, 3, 0, &id, 4);
	uint32_t xdg_s[] = { 56, 66 };
	req(conn.ds, 5, 2, xdg_s, sizeof(xdg_s));
	id = 57;
	req(conn.ds, 56, 1, &id, 4);

	/* Seat 23 (v5) -> pointer 21, keyboard 32 */
	id = 21;
	req(conn.ds, 23, 0, &id, 4);
	id = 32;
	req(conn.ds, 23, 1, &id, 4);
	/* Seat 49 (v8) -> pointer 53, keyboard 55 */
	id = 53;
	req(conn.ds, 49, 0, &id, 4);
	id = 55;
	req(conn.ds, 49, 1, &id, 4);

	struct dump_target t;
	dump_target_info(conn.ds, &t);
	assert(t.npointers == 2);
	assert(t.pointers[0] == 21 && t.pointer_versions[0] == 5);
	assert(t.pointers[1] == 53 && t.pointer_versions[1] == 8);
	assert(t.nkeyboards == 2);
	assert(t.keyboards[0] == 32 && t.keyboards[1] == 55);

	/* Click broadcasts to BOTH pointers with proper frame boundaries and
	 * non-future monotonic timestamps. */
	char cmd_click[] = "click 10 120 180";
	char reply[256];
	uint32_t before_ms = mstime();
	ctl_process(&conn, cmd_click, reply, sizeof(reply));
	uint32_t after_ms = mstime();
	assert(!strncmp(reply, "ok", 2));

	uint8_t buf[4096];
	size_t nbytes = drain_queue(&conn.to_cl, buf, sizeof(buf));
	struct wire_ev evs[128];
	int nev = parse_wire(buf, nbytes, evs, 128);
	for (int p = 0; p < 2; p++) {
		uint32_t pid = p == 0 ? 21 : 53;
		assert(count_op(evs, nev, pid, 0) == 1); /* enter */
		assert(count_op(evs, nev, pid, 2) == 1); /* motion */
		assert(count_op(evs, nev, pid, 3) == 2); /* button down + up */
		assert(count_op(evs, nev, pid, 1) == 1); /* leave */
		assert(count_op(evs, nev, pid, 5) == 4); /* enter+motion, down, up, leave */
	}
	/* Verify button press/release timestamps are ordered and not in the future. */
	uint32_t t_down = 0, t_up = 0;
	for (int i = 0; i < nev; i++) {
		if (evs[i].oid == 21 && evs[i].op == 3) {
			if (evs[i].args[3] == 1)
				t_down = evs[i].args[1];
			else
				t_up = evs[i].args[1];
		}
	}
	assert(t_down <= t_up);
	assert(t_up <= after_ms + 1);
	(void)before_ms;

	/* Scroll sends axis_discrete on v5 pointer 21 and axis_value120 on v8 pointer 53. */
	char cmd_scroll[] = "scroll 10 120 180 0 120";
	ctl_process(&conn, cmd_scroll, reply, sizeof(reply));
	assert(!strncmp(reply, "ok", 2));
	nbytes = drain_queue(&conn.to_cl, buf, sizeof(buf));
	nev = parse_wire(buf, nbytes, evs, 128);
	assert(count_op(evs, nev, 21, 8) == 1); /* axis_discrete */
	assert(count_op(evs, nev, 21, 9) == 0); /* not axis_value120 on v5 */
	assert(count_op(evs, nev, 21, 4) == 1); /* axis */
	assert(count_op(evs, nev, 21, 5) == 3); /* enter, axis, leave */
	assert(count_op(evs, nev, 53, 8) == 0); /* not axis_discrete on v8 */
	assert(count_op(evs, nev, 53, 9) == 1); /* axis_value120 */
	assert(count_op(evs, nev, 53, 4) == 1); /* axis */
	assert(count_op(evs, nev, 53, 5) == 3); /* enter, axis, leave */

	/* Key broadcasts to BOTH keyboards. */
	char cmd_key[] = "key 10 enter";
	ctl_process(&conn, cmd_key, reply, sizeof(reply));
	assert(!strcmp(reply, "ok\n"));
	nbytes = drain_queue(&conn.to_cl, buf, sizeof(buf));
	nev = parse_wire(buf, nbytes, evs, 128);
	for (int k = 0; k < 2; k++) {
		uint32_t kid = k == 0 ? 32 : 55;
		assert(count_op(evs, nev, kid, 1) == 1); /* enter */
		assert(count_op(evs, nev, kid, 3) == 2); /* key down + up */
		assert(count_op(evs, nev, kid, 2) == 1); /* leave */
	}

	/* Feed a minimal XKB keymap on wl_keyboard@32 and verify releasing
	 * secondary pointer 53 + keyboard 55 preserves primary 21 + 32 and
	 * keeps the cached keymap alive. */
	const char km_text[] =
		"xkb_keymap {\n"
		"xkb_keycodes {\n"
		"  <AC01> = 38;\n"
		"};\n"
		"xkb_symbols {\n"
		"  key <AC01> { [ a, A ] };\n"
		"};\n"
		"};\n";
	int kfd = memfd_create("km", MFD_CLOEXEC);
	assert(kfd >= 0);
	assert(write(kfd, km_text, sizeof(km_text)) == (ssize_t)sizeof(km_text));
	unsigned char kmsg[16] = { 0 };
	uint32_t koid = 32, khdr = (16u << 16) | 0u;
	uint32_t kfmt = 1, ksz = (uint32_t)sizeof(km_text);
	memcpy(kmsg, &koid, 4);
	memcpy(kmsg + 4, &khdr, 4);
	memcpy(kmsg + 8, &kfmt, 4);
	memcpy(kmsg + 12, &ksz, 4);
	dump_feed(conn.ds, DUMP_EV, kmsg, sizeof(kmsg), &kfd, 1);
	close(kfd);
	dump_target_info(conn.ds, &t);
	assert(t.nkeymap > 0);

	req(conn.ds, 53, 1, NULL, 0); /* wl_pointer.release */
	req(conn.ds, 55, 0, NULL, 0); /* wl_keyboard.release */
	dump_target_info(conn.ds, &t);
	assert(t.nkeymap > 0);
	assert(t.npointers == 1 && t.pointers[0] == 21);
	assert(t.nkeyboards == 1 && t.keyboards[0] == 32);

	char cmd_click2[] = "click 10 50 60";
	ctl_process(&conn, cmd_click2, reply, sizeof(reply));
	assert(!strncmp(reply, "ok", 2));
	nbytes = drain_queue(&conn.to_cl, buf, sizeof(buf));
	nev = parse_wire(buf, nbytes, evs, 128);
	assert(count_op(evs, nev, 21, 3) == 2);
	assert(count_op(evs, nev, 53, 3) == 0);

	/* Releasing the last keyboard clears the keymap. */
	req(conn.ds, 32, 0, NULL, 0);
	dump_target_info(conn.ds, &t);
	assert(t.nkeymap == 0);

	queue_free(&conn.to_cl);
	queue_free(&conn.to_up);
	dump_free(conn.ds);
}

static void test_xdg_activation_no_clobber(void)
{
	struct conn conn = { .id = 20, .ds = dump_new(20, 1) };
	uint32_t id = 2;
	req(conn.ds, 1, 1, &id, 4); /* wl_display.get_registry -> 2 */

	bind_iface(conn.ds, 2, 1, "wl_compositor", 4, 3);
	bind_iface(conn.ds, 2, 2, "xdg_wm_base", 5, 5);
	bind_iface(conn.ds, 2, 3, "xdg_activation_v1", 1, 23);
	bind_iface(conn.ds, 2, 4, "wl_seat", 9, 24);

	/* Toplevel surface 29 */
	id = 29;
	req(conn.ds, 3, 0, &id, 4);
	uint32_t xdg_s[] = { 30, 29 };
	req(conn.ds, 5, 2, xdg_s, sizeof(xdg_s));
	id = 31;
	req(conn.ds, 30, 1, &id, 4);

	/* wl_pointer gets object ID 33 — same integer as strlen(32-char token) + 1! */
	id = 33;
	req(conn.ds, 24, 0, &id, 4);
	uint32_t ptr_gen_before = dump_object_gen(conn.ds, 33, "wl_pointer");
	assert(ptr_gen_before != 0);

	/* xdg_activation_v1@23.get_activation_token(new_id=44) is opcode 1. */
	id = 44;
	req(conn.ds, 23, 1, &id, 4);
	assert(dump_object_gen(conn.ds, 44, "xdg_activation_token_v1") != 0);

	/* Nullable string arg (length 0) on xdg_activation_token_v1.set_app_id (op 1). */
	uint32_t null_str = 0;
	req(conn.ds, 44, 1, &null_str, 4);

	/* xdg_activation_v1@23.activate(token, wl_surface@29) is opcode 2.
	 * With a 32-char token, the string length word is 33! Previously swapped
	 * opcodes parsed this as get_activation_token(new_id=33) and overwrote
	 * wl_pointer@33 in ds->objs. */
	const char *tok = "NmmmsAwxiHoGw5IQ3UEXq9Ptg3ZveNlU";
	uint32_t tlen = (uint32_t)strlen(tok) + 1;
	assert(tlen == 33);
	size_t tpad = (tlen + 3) & ~3u;
	unsigned char abody[64] = { 0 };
	memcpy(abody, &tlen, 4);
	memcpy(abody + 4, tok, tlen);
	uint32_t surf_id = 29;
	memcpy(abody + 4 + tpad, &surf_id, 4);
	req(conn.ds, 23, 2, abody, 8 + tpad);

	/* wl_pointer@33 must remain intact with the exact same generation. */
	assert(dump_object_gen(conn.ds, 33, "wl_pointer") == ptr_gen_before);

	/* Injecting a click must pass inj_filter and deliver events to wl_pointer@33. */
	char cmd[] = "click 20 100 200";
	char reply[256];
	ctl_process(&conn, cmd, reply, sizeof(reply));
	assert(!strncmp(reply, "ok", 2));

	uint8_t buf[4096];
	size_t nbytes = drain_queue(&conn.to_cl, buf, sizeof(buf));
	assert(nbytes > 0);
	struct wire_ev evs[64];
	int nev = parse_wire(buf, nbytes, evs, 64);
	assert(count_op(evs, nev, 33, 0) == 1); /* enter */
	assert(count_op(evs, nev, 33, 2) == 1); /* motion */
	assert(count_op(evs, nev, 33, 3) == 2); /* button down + up */
	assert(count_op(evs, nev, 33, 1) == 1); /* leave */
	assert(count_op(evs, nev, 33, 5) == 4); /* frames */

	queue_free(&conn.to_cl);
	queue_free(&conn.to_up);
	dump_free(conn.ds);
}

int main(void)
{
	test_multi_seat_broadcast();
	test_xdg_activation_no_clobber();
	puts("multi-seat broadcast and xdg_activation_v1 opcode safety passed");
	return 0;
}
