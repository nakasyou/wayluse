#define main wayluse_main
#include "../wayluse.c"
#undef main
#include <assert.h>
#include <sys/mman.h>

static void append_msg(uint8_t *buf, size_t *len, size_t cap,
		       uint32_t obj, uint16_t op, const uint32_t *args, size_t n)
{
	size_t sz = 8 + n * 4;
	assert(*len + sz <= cap);
	uint32_t hdr[2] = { obj, ((uint32_t)sz << 16) | op };
	memcpy(buf + *len, hdr, 8);
	if (n) memcpy(buf + *len + 8, args, n * 4);
	*len += sz;
}

static void bind_iface(uint8_t *buf, size_t *len, size_t cap,
		       uint32_t reg, uint32_t name, const char *iface,
		       uint32_t ver, uint32_t id)
{
	uint32_t words[16] = {0};
	size_t slen = strlen(iface) + 1;
	size_t padded = (slen + 3) & ~(size_t)3;
	words[0] = name;
	words[1] = (uint32_t)slen;
	memcpy(&words[2], iface, slen);
	words[2 + padded / 4] = ver;
	words[3 + padded / 4] = id;
	append_msg(buf, len, cap, reg, 0, words, 4 + padded / 4);
}

static int find_set_geom(const uint8_t *data, size_t len, uint32_t xdg_surf,
			 int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
	int count = 0;
	for (size_t off = 0; off + 8 <= len; ) {
		uint32_t obj, hdr;
		memcpy(&obj, data + off, 4);
		memcpy(&hdr, data + off + 4, 4);
		uint32_t sz = hdr >> 16, op = hdr & 0xffff;
		assert(sz >= 8 && off + sz <= len);
		if (obj == xdg_surf && op == 3 && sz == 24) {
			uint32_t args[4];
			memcpy(args, data + off + 8, 16);
			if (x) *x = (int32_t)args[0];
			if (y) *y = (int32_t)args[1];
			if (w) *w = (int32_t)args[2];
			if (h) *h = (int32_t)args[3];
			count++;
		}
		off += sz;
	}
	return count;
}

int main(void)
{
	struct dump_state *ds = dump_new(1, 1);
	uint8_t req[2048];
	size_t rlen = 0;
	uint32_t reg = 2, comp = 3, shm = 4, wm = 5, vp_mgr = 6;
	uint32_t surf1 = 10, xsurf1 = 11, tl1 = 12;
	uint32_t surf2 = 20, xsurf2 = 21, tl2 = 22;

	/* Registry + bind globals */
	append_msg(req, &rlen, sizeof(req), 1, 1, &reg, 1);
	bind_iface(req, &rlen, sizeof(req), reg, 1, "wl_compositor", 4, comp);
	bind_iface(req, &rlen, sizeof(req), reg, 2, "wl_shm", 1, shm);
	bind_iface(req, &rlen, sizeof(req), reg, 3, "xdg_wm_base", 1, wm);
	bind_iface(req, &rlen, sizeof(req), reg, 4, "wp_viewporter", 1, vp_mgr);

	/* Surface 1 (no client set_window_geometry, like xwayland-satellite) */
	append_msg(req, &rlen, sizeof(req), comp, 0, &surf1, 1);
	uint32_t get_xs1[] = { xsurf1, surf1 };
	append_msg(req, &rlen, sizeof(req), wm, 2, get_xs1, 2);
	append_msg(req, &rlen, sizeof(req), xsurf1, 1, &tl1, 1);

	/* Surface 2 (client calls set_window_geometry itself) */
	append_msg(req, &rlen, sizeof(req), comp, 0, &surf2, 1);
	uint32_t get_xs2[] = { xsurf2, surf2 };
	append_msg(req, &rlen, sizeof(req), wm, 2, get_xs2, 2);
	append_msg(req, &rlen, sizeof(req), xsurf2, 1, &tl2, 1);
	uint32_t cg2[] = { 12, 14, 600, 400 };
	append_msg(req, &rlen, sizeof(req), xsurf2, 3, cg2, 4);

	uint8_t *out = NULL;
	size_t outlen = 0;
	assert(dump_process_req(ds, req, rlen, NULL, 0, 1, &out, &outlen) == 0);
	assert(outlen == rlen);
	free(out);

	/* Attach 1000x1140 shm buffer to surf1, commit, then destroy buffer */
	int fd1 = memfd_create("geom-test-1", MFD_CLOEXEC);
	assert(fd1 >= 0 && ftruncate(fd1, 4096) == 0);
	rlen = 0;
	uint32_t pool1[] = { 30, 4096 };
	uint32_t buf1[] = { 31, 0, 1000, 1140, 4000, 0 };
	uint32_t att1[] = { 31, 0, 0 };
	append_msg(req, &rlen, sizeof(req), shm, 0, pool1, 2);
	append_msg(req, &rlen, sizeof(req), 30, 0, buf1, 6);
	append_msg(req, &rlen, sizeof(req), 30, 1, NULL, 0); /* pool destroy */
	append_msg(req, &rlen, sizeof(req), surf1, 1, att1, 3);
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0); /* commit */
	append_msg(req, &rlen, sizeof(req), 31, 0, NULL, 0); /* buffer destroy */
	assert(dump_process_req(ds, req, rlen, &fd1, 1, 0, &out, &outlen) == 0);
	/* Not managed yet: nothing injected */
	assert(find_set_geom(out, outlen, xsurf1, NULL, NULL, NULL, NULL) == 0);
	free(out);
	close(fd1);

	/* Surface 2 (client set geometry) must never be overridden */
	uint32_t gmsg[6];
	int gw = 0, gh = 0;
	assert(!dump_surface_prepare_window_geometry(ds, surf2, gmsg, &gw, &gh));

	/* Surface 1 (no client geometry) prepares 1000x1140 even after wl_buffer.destroy */
	assert(dump_surface_prepare_window_geometry(ds, surf1, gmsg, &gw, &gh) == 1);
	assert(gmsg[0] == xsurf1 && gmsg[1] == ((24u << 16) | 3u));
	assert(gmsg[2] == 0 && gmsg[3] == 0 && gw == 1000 && gh == 1140);
	dump_surface_commit_window_geometry(ds, surf1, gw, gh);
	/* Already up to date -> no duplicate */
	assert(!dump_surface_prepare_window_geometry(ds, surf1, gmsg, &gw, &gh));

	/* Resize surf1 to 1400x900 in a single batch WITH FD (like xwayland-satellite) */
	int fd2 = memfd_create("geom-test-2", MFD_CLOEXEC);
	assert(fd2 >= 0 && ftruncate(fd2, 4096) == 0);
	rlen = 0;
	uint32_t pool2[] = { 32, 4096 };
	uint32_t buf2[] = { 33, 0, 1400, 900, 5600, 0 };
	uint32_t att2[] = { 33, 0, 0 };
	append_msg(req, &rlen, sizeof(req), shm, 0, pool2, 2);
	append_msg(req, &rlen, sizeof(req), 32, 0, buf2, 6);
	append_msg(req, &rlen, sizeof(req), surf1, 1, att2, 3);
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(ds, req, rlen, &fd2, 1, 0, &out, &outlen) == 0);
	assert(outlen == rlen + 24);
	int32_t gx = -1, gy = -1, gwi = 0, ghi = 0;
	assert(find_set_geom(out, outlen, xsurf1, &gx, &gy, &gwi, &ghi) == 1);
	assert(gx == 0 && gy == 0 && gwi == 1400 && ghi == 900);
	/* Verify set_window_geometry immediately precedes wl_surface.commit */
	uint32_t tail_obj, tail_hdr;
	memcpy(&tail_obj, out + outlen - 8, 4);
	memcpy(&tail_hdr, out + outlen - 4, 4);
	assert(tail_obj == surf1 && tail_hdr == ((8u << 16) | 6u));
	uint32_t prev_obj, prev_hdr;
	memcpy(&prev_obj, out + outlen - 32, 4);
	memcpy(&prev_hdr, out + outlen - 28, 4);
	assert(prev_obj == xsurf1 && prev_hdr == ((24u << 16) | 3u));
	free(out);
	close(fd2);

	/* Commit with unchanged size -> no redundant set_window_geometry */
	rlen = 0;
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(ds, req, rlen, NULL, 0, 1, &out, &outlen) == 0);
	assert(outlen == rlen);
	free(out);

	/* Scale=2 -> logical size 700x450 */
	rlen = 0;
	uint32_t scale2 = 2;
	append_msg(req, &rlen, sizeof(req), surf1, 8, &scale2, 1);
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(ds, req, rlen, NULL, 0, 1, &out, &outlen) == 0);
	assert(find_set_geom(out, outlen, xsurf1, &gx, &gy, &gwi, &ghi) == 1);
	assert(gwi == 700 && ghi == 450);
	free(out);

	/* Transform=90deg (1) -> swapped logical size 450x700 */
	rlen = 0;
	uint32_t tf90 = 1;
	append_msg(req, &rlen, sizeof(req), surf1, 7, &tf90, 1);
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(ds, req, rlen, NULL, 0, 1, &out, &outlen) == 0);
	assert(find_set_geom(out, outlen, xsurf1, &gx, &gy, &gwi, &ghi) == 1);
	assert(gwi == 450 && ghi == 700);
	free(out);

	/* wp_viewport.set_destination(800, 600) overrides buffer size */
	rlen = 0;
	uint32_t get_vp[] = { 40, surf1 };
	uint32_t dst[] = { 800, 600 };
	append_msg(req, &rlen, sizeof(req), vp_mgr, 1, get_vp, 2);
	append_msg(req, &rlen, sizeof(req), 40, 2, dst, 2);
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(ds, req, rlen, NULL, 0, 1, &out, &outlen) == 0);
	assert(find_set_geom(out, outlen, xsurf1, &gx, &gy, &gwi, &ghi) == 1);
	assert(gwi == 800 && ghi == 600);
	free(out);

	/* Unmap (attach NULL + commit) must NOT emit 0x0 set_window_geometry */
	rlen = 0;
	uint32_t att_null[] = { 0, 0, 0 };
	append_msg(req, &rlen, sizeof(req), surf1, 1, att_null, 3);
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(ds, req, rlen, NULL, 0, 1, &out, &outlen) == 0);
	assert(find_set_geom(out, outlen, xsurf1, NULL, NULL, NULL, NULL) == 0);
	free(out);

	/* Client later sets its own window geometry -> proxy yields control */
	rlen = 0;
	uint32_t cg1[] = { 5, 6, 333, 222 };
	append_msg(req, &rlen, sizeof(req), surf1, 1, att2, 3);
	append_msg(req, &rlen, sizeof(req), xsurf1, 3, cg1, 4);
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(ds, req, rlen, NULL, 0, 1, &out, &outlen) == 0);
	assert(outlen == rlen);
	assert(find_set_geom(out, outlen, xsurf1, &gx, &gy, &gwi, &ghi) == 1);
	assert(gx == 5 && gy == 6 && gwi == 333 && ghi == 222);
	free(out);

	/* Subsequent destination change must NOT trigger proxy injection */
	rlen = 0;
	uint32_t dst2[] = { 900, 700 };
	append_msg(req, &rlen, sizeof(req), 40, 2, dst2, 2);
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(ds, req, rlen, NULL, 0, 1, &out, &outlen) == 0);
	assert(outlen == rlen);
	assert(find_set_geom(out, outlen, xsurf1, NULL, NULL, NULL, NULL) == 0);
	free(out);

	/* End-to-end overlay_update check: batches set_window_geometry + parent commit */
	struct conn c = { .ds = dump_new(2, 1) };
	rlen = 0;
	append_msg(req, &rlen, sizeof(req), 1, 1, &reg, 1);
	bind_iface(req, &rlen, sizeof(req), reg, 1, "wl_compositor", 4, comp);
	bind_iface(req, &rlen, sizeof(req), reg, 2, "wl_shm", 1, shm);
	bind_iface(req, &rlen, sizeof(req), reg, 3, "xdg_wm_base", 1, wm);
	append_msg(req, &rlen, sizeof(req), comp, 0, &surf1, 1);
	append_msg(req, &rlen, sizeof(req), wm, 2, get_xs1, 2);
	append_msg(req, &rlen, sizeof(req), xsurf1, 1, &tl1, 1);
	int fd3 = memfd_create("geom-test-3", MFD_CLOEXEC);
	assert(fd3 >= 0 && ftruncate(fd3, 4096) == 0);
	append_msg(req, &rlen, sizeof(req), shm, 0, pool1, 2);
	append_msg(req, &rlen, sizeof(req), 30, 0, buf1, 6);
	append_msg(req, &rlen, sizeof(req), surf1, 1, att1, 3);
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(c.ds, req, rlen, &fd3, 1, 0, &out, &outlen) == 0);
	free(out);
	close(fd3);

	/* Pre-draw guard: when parent has pending state and no window geometry
	 * has been committed yet, overlay_update must not commit the 4096x4096
	 * buffer before set_window_geometry is applied. */
	uint32_t ack[] = { 99 };
	rlen = 0;
	append_msg(req, &rlen, sizeof(req), xsurf1, 4, ack, 1); /* ack_configure w/o commit */
	assert(dump_process_req(c.ds, req, rlen, NULL, 0, 1, &out, &outlen) == 0);
	free(out);
	assert(!dump_surface_commit_is_safe(c.ds, surf1));
	assert(dump_surface_needs_window_geometry(c.ds, surf1));

	struct pointer_overlay *o = &c.overlays[0];
	o->ready = 1;
	o->parent = surf1;
	o->target_parent = surf1;
	o->root_parent = surf1;
	o->target_set = 1;
	o->dirty = 1;
	o->needs_parent_commit = 1;
	dump_surface_manage_window_geometry(c.ds, surf1);
	overlay_update(&c, o);
	assert(o->dirty && !c.to_up.head); /* deferred until parent commits */

	/* Client commits -> proxy injects set_window_geometry before commit */
	rlen = 0;
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(c.ds, req, rlen, NULL, 0, 1, &out, &outlen) == 0);
	assert(find_set_geom(out, outlen, xsurf1, &gx, &gy, &gwi, &ghi) == 1);
	assert(gx == 0 && gy == 0 && gwi == 1000 && ghi == 1140);
	free(out);
	assert(!dump_surface_needs_window_geometry(c.ds, surf1));
	assert(dump_surface_commit_is_safe(c.ds, surf1));

	/* Clean parent commit path without prior client commit: batches
	 * set_window_geometry + parent commit in one enqueue. */
	struct conn c2 = { .ds = dump_new(3, 1) };
	rlen = 0;
	append_msg(req, &rlen, sizeof(req), 1, 1, &reg, 1);
	bind_iface(req, &rlen, sizeof(req), reg, 1, "wl_compositor", 4, comp);
	bind_iface(req, &rlen, sizeof(req), reg, 2, "wl_shm", 1, shm);
	bind_iface(req, &rlen, sizeof(req), reg, 3, "xdg_wm_base", 1, wm);
	append_msg(req, &rlen, sizeof(req), comp, 0, &surf1, 1);
	append_msg(req, &rlen, sizeof(req), wm, 2, get_xs1, 2);
	append_msg(req, &rlen, sizeof(req), xsurf1, 1, &tl1, 1);
	int fd4 = memfd_create("geom-test-4", MFD_CLOEXEC);
	assert(fd4 >= 0 && ftruncate(fd4, 4096) == 0);
	append_msg(req, &rlen, sizeof(req), shm, 0, pool1, 2);
	append_msg(req, &rlen, sizeof(req), 30, 0, buf1, 6);
	append_msg(req, &rlen, sizeof(req), surf1, 1, att1, 3);
	append_msg(req, &rlen, sizeof(req), surf1, 6, NULL, 0);
	assert(dump_process_req(c2.ds, req, rlen, &fd4, 1, 0, &out, &outlen) == 0);
	free(out);
	close(fd4);

	struct pointer_overlay *o2 = &c2.overlays[0];
	o2->ready = 1;
	o2->parent = surf1;
	o2->target_parent = surf1;
	o2->root_parent = surf1;
	o2->target_set = 1;
	o2->needs_parent_commit = 1;
	overlay_update(&c2, o2);
	assert(!o2->needs_parent_commit);
	assert(c2.to_up.head && c2.to_up.head->len == 32);
	assert(find_set_geom(c2.to_up.head->data, c2.to_up.head->len, xsurf1,
			     &gx, &gy, &gwi, &ghi) == 1);
	assert(gx == 0 && gy == 0 && gwi == 1000 && ghi == 1140);
	queue_free(&c2.to_up);
	dump_free(c2.ds);
	queue_free(&c.to_up);
	dump_free(c.ds);
	dump_free(ds);
	puts("proxy-managed xdg_surface.set_window_geometry passed");
	return 0;
}
