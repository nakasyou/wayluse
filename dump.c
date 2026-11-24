/* Wayland protocol dumper for wayluse.
 *
 * Reassembles wire messages per direction, tracks the object-id ->
 * interface map (including dynamic wl_registry.bind new_ids) and prints
 * decoded requests/events to stdout, WAYLAND_DEBUG style. File
 * descriptor arguments are resolved against a per-direction fd FIFO.
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "dump.h"

/* ---------------- protocol tables ---------------- */

struct method {
	const char *name;
	const char *sig;       /* arg letters: i u f s o n N a h */
	const char *new_iface; /* interface created by an 'n' arg */
};

struct interface_def {
	const char *name;
	const struct method *req;
	const struct method *ev;
};

#define M(n, s, i) { n, s, i }
#define X          { NULL, NULL, NULL }

static const struct method wl_display_req[] = {
	M("sync", "n", "wl_callback"),
	M("get_registry", "n", "wl_registry"),
	X,
};
static const struct method wl_display_ev[] = {
	M("error", "ous", NULL),
	M("delete_id", "u", NULL),
	X,
};
static const struct method wl_registry_req[] = {
	M("bind", "usuN", NULL),
	X,
};
static const struct method wl_registry_ev[] = {
	M("global", "usu", NULL),
	M("global_remove", "u", NULL),
	X,
};
static const struct method wl_callback_ev[] = {
	M("done", "u", NULL),
	X,
};
static const struct method wl_compositor_req[] = {
	M("create_surface", "n", "wl_surface"),
	M("create_region", "n", "wl_region"),
	X,
};
static const struct method wl_shm_req[] = {
	M("create_pool", "nhi", "wl_shm_pool"),
	M("release", "", NULL),
	X,
};
static const struct method wl_shm_ev[] = {
	M("format", "u", NULL),
	X,
};
static const struct method wl_shm_pool_req[] = {
	M("create_buffer", "niiiiu", "wl_buffer"),
	M("destroy", "", NULL),
	M("resize", "i", NULL),
	X,
};
static const struct method wl_buffer_req[] = {
	M("destroy", "", NULL),
	X,
};
static const struct method wl_buffer_ev[] = {
	M("release", "", NULL),
	X,
};
static const struct method wl_data_offer_req[] = {
	M("accept", "us", NULL),
	M("receive", "sh", NULL),
	M("destroy", "", NULL),
	M("finish", "", NULL),
	M("set_actions", "uu", NULL),
	X,
};
static const struct method wl_data_offer_ev[] = {
	M("offer", "s", NULL),
	M("source_actions", "u", NULL),
	M("action", "u", NULL),
	X,
};
static const struct method wl_data_source_req[] = {
	M("offer", "s", NULL),
	M("destroy", "", NULL),
	M("set_actions", "u", NULL),
	X,
};
static const struct method wl_data_source_ev[] = {
	M("target", "s", NULL),
	M("send", "sh", NULL),
	M("cancelled", "", NULL),
	M("dnd_drop_performed", "", NULL),
	M("dnd_finished", "", NULL),
	M("action", "u", NULL),
	X,
};
static const struct method wl_data_device_req[] = {
	M("start_drag", "ooou", NULL),
	M("set_selection", "ou", NULL),
	M("release", "", NULL),
	X,
};
static const struct method wl_data_device_ev[] = {
	M("data_offer", "n", "wl_data_offer"),
	M("enter", "uoffo", NULL),
	M("leave", "", NULL),
	M("motion", "uff", NULL),
	M("drop", "", NULL),
	M("selection", "o", NULL),
	X,
};
static const struct method wl_data_device_manager_req[] = {
	M("create_data_source", "n", "wl_data_source"),
	M("get_data_device", "no", "wl_data_device"),
	X,
};
static const struct method wl_shell_req[] = {
	M("get_shell_surface", "no", "wl_shell_surface"),
	X,
};
static const struct method wl_shell_surface_req[] = {
	M("pong", "u", NULL),
	M("move", "ou", NULL),
	M("resize", "ouu", NULL),
	M("set_toplevel", "", NULL),
	M("set_transient", "oiiu", NULL),
	M("set_fullscreen", "uuo", NULL),
	M("set_popup", "ouoiiu", NULL),
	M("set_maximized", "o", NULL),
	M("set_title", "s", NULL),
	M("set_class", "s", NULL),
	X,
};
static const struct method wl_shell_surface_ev[] = {
	M("ping", "u", NULL),
	M("configure", "uii", NULL),
	M("popup_done", "", NULL),
	X,
};
static const struct method wl_surface_req[] = {
	M("destroy", "", NULL),
	M("attach", "oii", NULL),
	M("damage", "iiii", NULL),
	M("frame", "n", "wl_callback"),
	M("set_opaque_region", "o", NULL),
	M("set_input_region", "o", NULL),
	M("commit", "", NULL),
	M("set_buffer_transform", "i", NULL),
	M("set_buffer_scale", "i", NULL),
	M("damage_buffer", "iiii", NULL),
	M("offset", "ii", NULL),
	X,
};
static const struct method wl_surface_ev[] = {
	M("enter", "o", NULL),
	M("leave", "o", NULL),
	M("preferred_buffer_scale", "i", NULL),
	M("preferred_buffer_transform", "u", NULL),
	X,
};
static const struct method wl_seat_req[] = {
	M("get_pointer", "n", "wl_pointer"),
	M("get_keyboard", "n", "wl_keyboard"),
	M("get_touch", "n", "wl_touch"),
	M("release", "", NULL),
	X,
};
static const struct method wl_seat_ev[] = {
	M("capabilities", "u", NULL),
	M("name", "s", NULL),
	X,
};
static const struct method wl_pointer_req[] = {
	M("set_cursor", "uoii", NULL),
	M("release", "", NULL),
	X,
};
static const struct method wl_pointer_ev[] = {
	M("enter", "uoff", NULL),
	M("leave", "uo", NULL),
	M("motion", "uff", NULL),
	M("button", "uuuu", NULL),
	M("axis", "uuf", NULL),
	M("frame", "", NULL),
	M("axis_source", "u", NULL),
	M("axis_stop", "uu", NULL),
	M("axis_discrete", "ui", NULL),
	M("axis_value120", "ui", NULL),
	M("axis_relative_direction", "uu", NULL),
	X,
};
static const struct method wl_keyboard_req[] = {
	M("release", "", NULL),
	X,
};
static const struct method wl_keyboard_ev[] = {
	M("keymap", "uhu", NULL),
	M("enter", "uoa", NULL),
	M("leave", "uo", NULL),
	M("key", "uuuu", NULL),
	M("modifiers", "uuuuu", NULL),
	M("repeat_info", "ii", NULL),
	X,
};
static const struct method wl_touch_req[] = {
	M("release", "", NULL),
	X,
};
static const struct method wl_touch_ev[] = {
	M("down", "uuoiff", NULL),
	M("up", "uui", NULL),
	M("motion", "uiff", NULL),
	M("frame", "", NULL),
	M("cancel", "", NULL),
	M("shape", "iif", NULL),
	M("orientation", "iif", NULL),
	X,
};
static const struct method wl_output_req[] = {
	M("release", "", NULL),
	X,
};
static const struct method wl_output_ev[] = {
	M("geometry", "iiiii" "ss" "i", NULL), /* x y pw ph subpx make model tf */
	M("mode", "uiii", NULL),
	M("done", "", NULL),
	M("scale", "i", NULL),
	M("name", "s", NULL),
	M("description", "s", NULL),
	X,
};
static const struct method wl_region_req[] = {
	M("destroy", "", NULL),
	M("add", "iiii", NULL),
	M("subtract", "iiii", NULL),
	X,
};
static const struct method wl_subcompositor_req[] = {
	M("destroy", "", NULL),
	M("get_subsurface", "noo", "wl_subsurface"),
	X,
};
static const struct method wl_subsurface_req[] = {
	M("destroy", "", NULL),
	M("set_position", "ii", NULL),
	M("place_above", "o", NULL),
	M("place_below", "o", NULL),
	M("set_sync", "", NULL),
	M("set_desync", "", NULL),
	X,
};
static const struct method wl_fixes_req[] = {
	M("destroy", "", NULL),
	M("destroy_registry", "o", NULL),
	X,
};

/* xdg-shell */
static const struct method xdg_wm_base_req[] = {
	M("destroy", "", NULL),
	M("create_positioner", "n", "xdg_positioner"),
	M("get_xdg_surface", "no", "xdg_surface"),
	M("pong", "u", NULL),
	X,
};
static const struct method xdg_wm_base_ev[] = {
	M("ping", "u", NULL),
	X,
};
static const struct method xdg_positioner_req[] = {
	M("destroy", "", NULL),
	M("set_size", "ii", NULL),
	M("set_anchor_rect", "iiii", NULL),
	M("set_anchor", "u", NULL),
	M("set_gravity", "u", NULL),
	M("set_constraint_adjustment", "u", NULL),
	M("set_offset", "ii", NULL),
	M("set_reactive", "", NULL),
	M("set_parent_size", "ii", NULL),
	M("set_parent_configure", "u", NULL),
	X,
};
static const struct method xdg_surface_req[] = {
	M("destroy", "", NULL),
	M("get_toplevel", "n", "xdg_toplevel"),
	M("get_popup", "noo", "xdg_popup"),
	M("set_window_geometry", "iiii", NULL),
	M("ack_configure", "u", NULL),
	X,
};
static const struct method xdg_surface_ev[] = {
	M("configure", "u", NULL),
	X,
};
static const struct method xdg_toplevel_req[] = {
	M("destroy", "", NULL),
	M("set_parent", "o", NULL),
	M("set_title", "s", NULL),
	M("set_app_id", "s", NULL),
	M("show_window_menu", "ouii", NULL),
	M("move", "ou", NULL),
	M("resize", "ouu", NULL),
	M("set_max_size", "ii", NULL),
	M("set_min_size", "ii", NULL),
	M("set_maximized", "", NULL),
	M("unset_maximized", "", NULL),
	M("set_fullscreen", "o", NULL),
	M("unset_fullscreen", "", NULL),
	M("set_minimized", "", NULL),
	X,
};
static const struct method xdg_toplevel_ev[] = {
	M("configure", "iia", NULL),
	M("close", "", NULL),
	M("configure_bounds", "ii", NULL),
	M("wm_capabilities", "a", NULL),
	X,
};
static const struct method xdg_popup_req[] = {
	M("destroy", "", NULL),
	M("grab", "ou", NULL),
	M("reposition", "ou", NULL),
	X,
};
static const struct method xdg_popup_ev[] = {
	M("configure", "iiii", NULL),
	M("popup_done", "", NULL),
	M("repositioned", "u", NULL),
	X,
};

/* linux-dmabuf */
static const struct method zwp_linux_dmabuf_req[] = {
	M("destroy", "", NULL),
	M("create_params", "n", "zwp_linux_buffer_params_v1"),
	M("get_default_feedback", "n", "zwp_linux_dmabuf_feedback_v1"),
	X,
};
static const struct method zwp_linux_dmabuf_ev[] = {
	M("format", "u", NULL),
	M("modifier", "uuu", NULL),
	X,
};
static const struct method zwp_linux_buffer_params_req[] = {
	M("destroy", "", NULL),
	M("add", "huuuuu", NULL),
	M("create", "uuiu", NULL),
	M("create_immed", "nuuiu", "wl_buffer"),
	X,
};
static const struct method zwp_linux_buffer_params_ev[] = {
	M("created", "o", NULL),
	M("failed", "", NULL),
	X,
};
static const struct method zwp_linux_dmabuf_feedback_req[] = {
	M("destroy", "", NULL),
	X,
};
static const struct method zwp_linux_dmabuf_feedback_ev[] = {
	M("done", "", NULL),
	M("format_table", "hu", NULL),
	M("main_device", "a", NULL),
	M("tranche_done", "", NULL),
	M("tranche_target_device", "a", NULL),
	M("tranche_formats", "a", NULL),
	M("tranche_flags", "u", NULL),
	X,
};

/* misc extensions */
static const struct method wp_viewporter_req[] = {
	M("destroy", "", NULL),
	M("get_viewport", "no", "wp_viewport"),
	X,
};
static const struct method wp_viewport_req[] = {
	M("destroy", "", NULL),
	M("set_source", "ffff", NULL),
	M("set_destination", "ii", NULL),
	X,
};
static const struct method wp_fractional_scale_manager_req[] = {
	M("destroy", "", NULL),
	M("get_fractional_scale", "no", "wp_fractional_scale_v1"),
	X,
};
static const struct method wp_fractional_scale_req[] = {
	M("destroy", "", NULL),
	X,
};
static const struct method wp_fractional_scale_ev[] = {
	M("preferred_scale", "u", NULL),
	X,
};
static const struct method wp_cursor_shape_manager_req[] = {
	M("destroy", "", NULL),
	M("get_pointer", "no", "wp_cursor_shape_device_v1"),
	M("get_tablet_tool_v2", "no", NULL),
	X,
};
static const struct method wp_cursor_shape_device_req[] = {
	M("destroy", "", NULL),
	M("set_shape", "uu", NULL),
	X,
};
static const struct method xdg_activation_req[] = {
	M("destroy", "", NULL),
	M("activate", "so", NULL),
	M("get_activation_token", "n", "xdg_activation_token_v1"),
	X,
};
static const struct method xdg_activation_token_req[] = {
	M("set_serial", "uo", NULL),
	M("set_app_id", "s", NULL),
	M("set_surface", "o", NULL),
	M("commit", "", NULL),
	M("destroy", "", NULL),
	X,
};
static const struct method xdg_activation_token_ev[] = {
	M("done", "s", NULL),
	X,
};
static const struct method zwlr_layer_shell_req[] = {
	M("get_layer_surface", "noous", "zwlr_layer_surface_v1"),
	X,
};
static const struct method zwlr_layer_surface_req[] = {
	M("set_size", "uu", NULL),
	M("set_anchor", "u", NULL),
	M("set_exclusive_zone", "i", NULL),
	M("set_margin", "iiii", NULL),
	M("set_keyboard_interactivity", "u", NULL),
	M("get_popup", "o", NULL),
	M("ack_configure", "u", NULL),
	M("destroy", "", NULL),
	M("set_layer", "u", NULL),
	M("set_exclusive_edge", "u", NULL),
	X,
};
static const struct method zwlr_layer_surface_ev[] = {
	M("configure", "uuu", NULL),
	M("closed", "", NULL),
	X,
};

#define IFACE(n, r, e) { n, r, e }

static const struct interface_def ifaces[] = {
	IFACE("wl_display", wl_display_req, wl_display_ev),
	IFACE("wl_registry", wl_registry_req, wl_registry_ev),
	IFACE("wl_callback", NULL, wl_callback_ev),
	IFACE("wl_compositor", wl_compositor_req, NULL),
	IFACE("wl_shm", wl_shm_req, wl_shm_ev),
	IFACE("wl_shm_pool", wl_shm_pool_req, NULL),
	IFACE("wl_buffer", wl_buffer_req, wl_buffer_ev),
	IFACE("wl_data_offer", wl_data_offer_req, wl_data_offer_ev),
	IFACE("wl_data_source", wl_data_source_req, wl_data_source_ev),
	IFACE("wl_data_device", wl_data_device_req, wl_data_device_ev),
	IFACE("wl_data_device_manager", wl_data_device_manager_req, NULL),
	IFACE("wl_shell", wl_shell_req, NULL),
	IFACE("wl_shell_surface", wl_shell_surface_req, wl_shell_surface_ev),
	IFACE("wl_surface", wl_surface_req, wl_surface_ev),
	IFACE("wl_seat", wl_seat_req, wl_seat_ev),
	IFACE("wl_pointer", wl_pointer_req, wl_pointer_ev),
	IFACE("wl_keyboard", wl_keyboard_req, wl_keyboard_ev),
	IFACE("wl_touch", wl_touch_req, wl_touch_ev),
	IFACE("wl_output", wl_output_req, wl_output_ev),
	IFACE("wl_region", wl_region_req, NULL),
	IFACE("wl_subcompositor", wl_subcompositor_req, NULL),
	IFACE("wl_subsurface", wl_subsurface_req, NULL),
	IFACE("wl_fixes", wl_fixes_req, NULL),
	IFACE("xdg_wm_base", xdg_wm_base_req, xdg_wm_base_ev),
	IFACE("xdg_positioner", xdg_positioner_req, NULL),
	IFACE("xdg_surface", xdg_surface_req, xdg_surface_ev),
	IFACE("xdg_toplevel", xdg_toplevel_req, xdg_toplevel_ev),
	IFACE("xdg_popup", xdg_popup_req, xdg_popup_ev),
	IFACE("zwp_linux_dmabuf_v1", zwp_linux_dmabuf_req, zwp_linux_dmabuf_ev),
	IFACE("zwp_linux_buffer_params_v1", zwp_linux_buffer_params_req,
	      zwp_linux_buffer_params_ev),
	IFACE("zwp_linux_dmabuf_feedback_v1",
	      zwp_linux_dmabuf_feedback_req, zwp_linux_dmabuf_feedback_ev),
	IFACE("wp_viewporter", wp_viewporter_req, NULL),
	IFACE("wp_viewport", wp_viewport_req, NULL),
	IFACE("wp_fractional_scale_manager_v1",
	      wp_fractional_scale_manager_req, NULL),
	IFACE("wp_fractional_scale_v1", wp_fractional_scale_req,
	      wp_fractional_scale_ev),
	IFACE("wp_cursor_shape_manager_v1", wp_cursor_shape_manager_req, NULL),
	IFACE("wp_cursor_shape_device_v1", wp_cursor_shape_device_req, NULL),
	IFACE("xdg_activation_v1", xdg_activation_req, NULL),
	IFACE("xdg_activation_token_v1", xdg_activation_token_req,
	      xdg_activation_token_ev),
	IFACE("zwlr_layer_shell_v1", zwlr_layer_shell_req, NULL),
	IFACE("zwlr_layer_surface_v1", zwlr_layer_surface_req,
	      zwlr_layer_surface_ev),
};

static const struct interface_def *find_def(const char *name)
{
	for (size_t i = 0; i < sizeof(ifaces) / sizeof(ifaces[0]); i++)
		if (!strcmp(ifaces[i].name, name))
			return &ifaces[i];
	return NULL;
}

static int nmethods(const struct method *m)
{
	int n = 0;
	if (m)
		while (m[n].name)
			n++;
	return n;
}

/* ---------------- state ---------------- */

struct objent {
	uint32_t id;
	char *name;
	const struct interface_def *def;
	uint32_t aux;    /* xdg_surface/xdg_toplevel: backing wl_surface */
	uint32_t aux2;   /* wl_surface: committed wl_buffer id */
	char *app_id;    /* xdg_toplevel */
	char *title;     /* xdg_toplevel */
};

struct pbuf {
	uint8_t *data;
	size_t len, cap;
	int *fds;
	int nfds, nused, fdcap;
	bool broken;
};

/* A live xdg_popup seen in the traffic: object id, its wl_surface,
 * the parent wl_surface, and compositor-assigned geometry in
 * parent-surface coordinates (from xdg_popup.configure). */
struct popup_rec {
	uint32_t popup, surface, parent;
	int32_t x, y, w, h;
};

/* shm pool/buffer bookkeeping for `shot`. Pool fds are dup'd: the
 * client may close its own and the mapping must stay valid. */
struct shm_pool {
	uint32_t id;
	int fd;
	uint32_t size;
};

struct shm_buf {
	uint32_t id, pool;          /* buffer / owning pool object ids */
	uint32_t off, w, h, stride; /* placement within the pool */
	uint32_t fmt;               /* wl_shm_format */
};

/* One key+level of the client's keymap, inverted for `type`. */
struct km_ent {
	uint32_t cp;
	uint8_t evdev;
	int8_t shift;
};

struct km_code { char name[12]; int ev; };
#define KM_MAXCODES 280

struct dump_state {
	int conn_id;
	struct objent *objs;
	int nobj, capobj;
	struct pbuf pb[2];
	uint32_t last_pointer, last_keyboard;
	uint32_t seat_version;
	uint32_t last_enter_serial; /* last real wl_pointer.enter serial */
	uint32_t last_press_serial; /* last real button/key down serial */
	int injecting;             /* forged events in flight */
	int mark_drop;             /* print marker for dropped req */
	struct popup_rec popups[8];
	int npopups;
	struct shm_pool pools[8];
	int npools;
	struct shm_buf bufs[32];
	int nbufs;
	struct { uint32_t surf, buf; } pend[16]; /* attach w/o commit */
	int npend;
	struct km_ent *km;
	int nkm, capkm;
	int last_fd; /* fd consumed by the current message's 'h' arg */
	int quiet;
};

static void *xrealloc(void *p, size_t n);

static double t0;

static double now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	double t = ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
	if (!t0)
		t0 = t;
	return t - t0;
}

static struct objent *obj_find(struct dump_state *ds, uint32_t id)
{
	for (int i = 0; i < ds->nobj; i++)
		if (ds->objs[i].id == id)
			return &ds->objs[i];
	return NULL;
}

static void obj_add(struct dump_state *ds, uint32_t id, const char *name)
{
	struct objent *e = obj_find(ds, id);
	if (e) {
		free(e->name);
	} else {
		if (ds->nobj == ds->capobj) {
			ds->capobj = ds->capobj ? ds->capobj * 2 : 64;
			ds->objs = realloc(ds->objs,
					   ds->capobj * sizeof(*ds->objs));
			if (!ds->objs) {
				perror("realloc");
				exit(1);
			}
		}
		e = &ds->objs[ds->nobj++];
		e->id = id;
	}
	e->name = strdup(name);
	e->def = find_def(name);
	e->aux = 0;
	e->aux2 = 0;
	e->app_id = NULL;
	e->title = NULL;
}

static void obj_del(struct dump_state *ds, uint32_t id)
{
	for (int i = 0; i < ds->nobj; i++) {
		if (ds->objs[i].id == id) {
			free(ds->objs[i].name);
			free(ds->objs[i].app_id);
			free(ds->objs[i].title);
			ds->objs[i] = ds->objs[--ds->nobj];
			return;
		}
	}
}

struct dump_state *dump_new(int conn_id, int quiet)
{
	struct dump_state *ds = calloc(1, sizeof(*ds));
	if (!ds) {
		perror("calloc");
		exit(1);
	}
	ds->conn_id = conn_id;
	ds->quiet = quiet;
	obj_add(ds, 1, "wl_display");
	return ds;
}

void dump_free(struct dump_state *ds)
{
	if (!ds)
		return;
	for (int i = 0; i < ds->nobj; i++)
		free(ds->objs[i].name);
	free(ds->objs);
	for (int i = 0; i < ds->npools; i++)
		close(ds->pools[i].fd);
	free(ds->km);
	for (int d = 0; d < 2; d++) {
		free(ds->pb[d].data);
		free(ds->pb[d].fds);
	}
	free(ds);
}

/* ---------------- decode ---------------- */

static uint32_t le32(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}

static void print_obj(struct dump_state *ds, uint32_t id)
{
	if (id == 0) {
		printf("nil");
		return;
	}
	struct objent *e = obj_find(ds, id);
	if (e)
		printf("%s@%u", e->name, id);
	else
		printf("#%u", id);
}

/* Print only when not quiet; decoding side effects (obj_add, fd
 * consumption) must still run in quiet mode. */
#define dprintf(...) do { if (!ds->quiet) printf(__VA_ARGS__); } while (0)

/* Decode and print args of one message body per its signature. */
static void dump_args(struct dump_state *ds, struct pbuf *pb,
		      const struct method *m, uint32_t oid, int dir,
		      const uint8_t *b, uint32_t blen)
{
	const uint8_t *p = b, *end = b + blen;
	const char *last_str = "";
	int first = 1;

	for (const char *s = m->sig; *s; s++) {
		if (isdigit((unsigned char)*s))
			continue;
		if (!first)
			dprintf(", ");
		first = 0;
		char c = *s;
		if ((c == 'i' || c == 'u' || c == 'f' || c == 'o' ||
		     c == 'n' || c == 'N') && end - p < 4)
			goto trunc;
		switch (c) {
		case 'i':
			dprintf("%d", (int32_t)le32(p));
			p += 4;
			break;
		case 'u':
			dprintf("%u", le32(p));
			p += 4;
			break;
		case 'f':
			dprintf("%g", (int32_t)le32(p) / 256.0);
			p += 4;
			break;
		case 's': {
			if (end - p < 4)
				goto trunc;
			uint32_t l = le32(p);
			p += 4;
			if (l == 0 || (uint32_t)(end - p) < l)
				goto trunc;
			dprintf("\"%.*s\"", (int)(l - 1), (const char *)p);
			last_str = (const char *)p;
			p += (l + 3) & ~3u;
			break;
		}
		case 'o':
			if (!ds->quiet)
				print_obj(ds, le32(p));
			p += 4;
			break;
		case 'a': {
			if (end - p < 4)
				goto trunc;
			uint32_t l = le32(p);
			p += 4;
			dprintf("array[%uB]", l);
			if ((uint32_t)(end - p) < l)
				goto trunc;
			p += (l + 3) & ~3u;
			break;
		}
		case 'h':
			/* fds travel out-of-band; no body word is consumed */
			if (pb->nused < pb->nfds) {
				ds->last_fd = pb->fds[pb->nused++];
				dprintf("fd %d", ds->last_fd);
			} else {
				dprintf("fd??");
			}
			break;
		case 'n': {
			uint32_t id = le32(p);
			p += 4;
			const char *ni = m->new_iface ? m->new_iface : "?";
			dprintf("new id %s@%u", ni, id);
			obj_add(ds, id, ni);
			break;
		}
		case 'N': {
			uint32_t id = le32(p);
			p += 4;
			dprintf("new id %s@%u", last_str, id);
			obj_add(ds, id, last_str);
			break;
		}
		default:
			dprintf("0x%08x", le32(p));
			p += 4;
			break;
		}
	}
	(void)oid;
	(void)dir;
	return;

trunc:
	dprintf("<malformed>");
}

/* ---------------- client keymap inversion ----------------
 *
 * wl_keyboard.keymap ships the client's xkb keymap as text on an
 * fd. Parse just enough of it - `<NAME> = N` keycode assignments
 * (evdev = N - 8) and `key <NAME> { [ s1, s2, ... ] }` symbol lists
 * - to invert codepoint -> (evdev code, shift level) for `type`.
 * Levels past 1 would need AltGr and are skipped. */

static const struct { const char *n; uint32_t cp; } ksyms[] = {
	{ "space", ' ' }, { "exclam", '!' }, { "quotedbl", '"' },
	{ "numbersign", '#' }, { "dollar", '$' }, { "percent", '%' },
	{ "ampersand", '&' }, { "apostrophe", '\'' },
	{ "quoteright", '\'' }, { "parenleft", '(' },
	{ "parenright", ')' }, { "asterisk", '*' }, { "plus", '+' },
	{ "comma", ',' }, { "minus", '-' }, { "hyphen", '-' },
	{ "period", '.' }, { "slash", '/' }, { "colon", ':' },
	{ "semicolon", ';' }, { "less", '<' }, { "equal", '=' },
	{ "greater", '>' }, { "question", '?' }, { "at", '@' },
	{ "bracketleft", '[' }, { "backslash", '\\' },
	{ "bracketright", ']' }, { "asciicircum", '^' },
	{ "underscore", '_' }, { "grave", '`' }, { "quoteleft", '`' },
	{ "braceleft", '{' }, { "braceright", '}' }, { "bar", '|' },
	{ "asciitilde", '~' }, { "Tab", '\t' }, { "Return", '\n' },
	{ "Escape", 27 }, { "BackSpace", '\b' }, { "Delete", 127 },
};

static uint32_t sym_cp(const char *n, size_t len)
{
	if (len == 1 && n[0] > ' ' && n[0] < 127)
		return (uint8_t)n[0]; /* letters/digits: literal name */
	if (len > 2 && n[0] == '0' && (n[1] == 'x' || n[1] == 'X')) {
		/* serialized keysym value: Latin-1 keysyms equal their
		 * codepoint, Unicode keysyms are 0x01000000|cp, and a
		 * few control keysyms map back to ASCII control. */
		char tmp[16];
		if (len >= sizeof(tmp))
			return 0;
		memcpy(tmp, n, len);
		tmp[len] = 0;
		uint32_t v = (uint32_t)strtoul(tmp, NULL, 0);
		if (v >= 0x20 && v <= 0xff)
			return v;
		if (v >= 0x01000000)
			return v & 0xffffff;
		switch (v) {
		case 0xff08: return '\b';  /* BackSpace */
		case 0xff09: return '\t';  /* Tab */
		case 0xff0d: return '\n';  /* Return */
		case 0xff1b: return 27;    /* Escape */
		case 0xffff: return 127;   /* Delete */
		}
		return 0;
	}
	for (size_t i = 0; i < sizeof(ksyms) / sizeof(ksyms[0]); i++)
		if (strlen(ksyms[i].n) == len &&
		    !memcmp(ksyms[i].n, n, len))
			return ksyms[i].cp;
	return 0;
}

static void km_line(struct dump_state *ds, char *ln, int sec,
		    struct km_code *codes, int *ncp)
{
	char *lt = strchr(ln, '<'), *gt;
	if (!lt || !(gt = strchr(lt + 1, '>')) || gt - lt > 12)
		return;
	size_t nlen = (size_t)(gt - lt - 1);

	if (sec == 1) { /* `<NAME> = N;` */
		char *eq = strchr(gt, '=');
		int n = eq ? atoi(eq + 1) : 0;
		if (n >= 8 && n < 264 && *ncp < KM_MAXCODES) {
			snprintf(codes[*ncp].name,
				 sizeof(codes[*ncp].name),
				 "%.*s", (int)nlen, lt + 1);
			codes[*ncp].ev = n - 8;
			(*ncp)++;
		}
		return;
	}

	char *kw = strstr(ln, "key"); /* `key <NAME> { [ ... ] };` */
	if (!kw || kw > lt)
		return;
	int ev = -1;
	for (int i = 0; i < *ncp; i++)
		if (strlen(codes[i].name) == nlen &&
		    !memcmp(codes[i].name, lt + 1, nlen)) {
			ev = codes[i].ev;
			break;
		}
	if (ev < 0)
		return;

	/* first '[' not indexing an identifier (skip `[Group1]`) */
	char *p = gt, *lb = NULL;
	while ((p = strchr(p, '[')))
		if (p == ln ||
		    (!isalnum((unsigned char)p[-1]) && p[-1] != ']')) {
			lb = p;
			break;
		} else {
			p++;
		}
	char *rb = lb ? strchr(lb, ']') : NULL;
	if (!rb)
		return;

	p = lb + 1;
	for (int lvl = 0; lvl < 2 && p < rb; lvl++) {
		while (p < rb &&
		       (isspace((unsigned char)*p) || *p == ','))
			p++;
		char *t = p;
		while (t < rb && !isspace((unsigned char)*t) &&
		       *t != ',')
			t++;
		if (t == p)
			break;
		uint32_t cp = sym_cp(p, (size_t)(t - p));
		if (cp) {
			if (ds->nkm == ds->capkm) {
				ds->capkm = ds->capkm * 2 + 96;
				ds->km = xrealloc(ds->km, ds->capkm *
						  sizeof(*ds->km));
			}
			ds->km[ds->nkm].cp = cp;
			ds->km[ds->nkm].evdev = (uint8_t)ev;
			ds->km[ds->nkm].shift = (int8_t)lvl;
			ds->nkm++;
		}
		p = t;
	}
}

static void km_parse(struct dump_state *ds, char *txt)
{
	struct km_code codes[KM_MAXCODES];
	int nc = 0, sec = 0; /* 1 = xkb_keycodes, 2 = xkb_symbols */

	free(ds->km);
	ds->km = NULL;
	ds->nkm = ds->capkm = 0;

	char *ln = txt;
	while (ln && *ln) {
		char *nl = strchr(ln, '\n');
		if (nl)
			*nl++ = 0;
		if (strstr(ln, "xkb_keycodes"))
			sec = 1;
		else if (strstr(ln, "xkb_symbols"))
			sec = 2;
		else if (strstr(ln, "xkb_"))
			sec = 0;
		else if (sec)
			km_line(ds, ln, sec, codes, &nc);
		ln = nl;
	}
}

/* The keymap fd is owned by the message chunk: read via pread so
 * the shared file offset is left alone, and never close it. */
static void km_load(struct dump_state *ds, int fd, uint32_t sz)
{
	char *txt = malloc((size_t)sz + 1);
	if (!txt)
		return;
	size_t got = 0;
	while (got < sz) {
		ssize_t r = pread(fd, txt + got, sz - got, (off_t)got);
		if (r <= 0)
			break;
		got += (size_t)r;
	}
	if (got) {
		txt[got] = 0;
		/* some compositors ship NUL-separated lines */
		for (size_t i = 0; i < got; i++)
			if (!txt[i])
				txt[i] = '\n';
		km_parse(ds, txt);
	}
	free(txt);
}

/* Remove popup records matching an xdg_popup object id or its
 * wl_surface (either side may be destroyed first). */
static void popup_del(struct dump_state *ds, uint32_t popup,
		      uint32_t surface)
{
	for (int i = 0; i < ds->npopups; i++)
		if (ds->popups[i].popup == popup ||
		    ds->popups[i].surface == surface) {
			ds->popups[i] = ds->popups[--ds->npopups];
			i--;
		}
}

static void dump_message(struct dump_state *ds, int dir, uint32_t oid,
			 uint16_t op, const uint8_t *b, uint32_t blen)
{
	struct pbuf *pb = &ds->pb[dir];
	struct objent *e = obj_find(ds, oid);

	if (!ds->quiet)
		printf("[%10.3f] [c%d] %s", now_ms(), ds->conn_id,
		       dir == DUMP_EV ? " -> " : "    ");

	if (!e) {
		if (!ds->quiet) {
			printf("#%u %s#%u len=%u\n", oid,
			       dir == DUMP_EV ? "ev" : "req", op, blen);
			fflush(stdout);
		}
		return;
	}

	const struct method *tab = dir == DUMP_EV ? e->def ? e->def->ev : NULL
						  : e->def ? e->def->req : NULL;
	int n = nmethods(tab);
	const struct method *m = op < n ? &tab[op] : NULL;

	if (!m) {
		if (!ds->quiet) {
			printf("%s@%u.%s#%u len=%u [", e->name, oid,
			       dir == DUMP_EV ? "ev" : "req", op, blen);
			for (uint32_t i = 0; i + 4 <= blen; i += 4)
				printf("%s%08x", i ? " " : "", le32(b + i));
			if (blen % 4)
				printf("%s+%uB", blen ? " " : "", blen % 4);
			printf("]\n");
			fflush(stdout);
		}
		return;
	}

	ds->last_fd = -1;
	if (!ds->quiet)
		printf("%s@%u.%s(", e->name, oid, m->name);
	dump_args(ds, pb, m, oid, dir, b, blen);
	if (!ds->quiet) {
		printf("%s\n", ds->mark_drop ? ") [dropped]" : ")");
		ds->mark_drop = 0;
		fflush(stdout);
	}

	/* Track injection targets: input device objects and the
	 * xdg_surface -> wl_surface -> xdg_toplevel chain. */
	if (dir == DUMP_REQ && blen >= 4) {
		if (!strcmp(m->name, "bind") &&
		    !strcmp(e->name, "wl_registry") && blen >= 16) {
			/* bind(name u, iface s, version u, new_id N):
			 * remember wl_seat's bound version for event
			 * availability (frame/axis_discrete need v5). */
			uint32_t il = le32(b + 4);
			size_t voff = 8 + ((il + 3) & ~3u);
			if (il && il < 128 && voff + 4 <= blen &&
			    !strncmp((const char *)b + 8, "wl_seat", il - 1))
				ds->seat_version = le32(b + voff);
		} else if (!strcmp(m->name, "get_pointer") &&
			   !strcmp(e->name, "wl_seat"))
			ds->last_pointer = le32(b);
		else if (!strcmp(m->name, "get_keyboard") &&
			 !strcmp(e->name, "wl_seat"))
			ds->last_keyboard = le32(b);
		else if (!strcmp(m->name, "get_xdg_surface") &&
			 !strcmp(e->name, "xdg_wm_base") && blen >= 8) {
			struct objent *xs = obj_find(ds, le32(b));
			if (xs)
				xs->aux = le32(b + 4);
		} else if (!strcmp(m->name, "get_toplevel") &&
			   !strcmp(e->name, "xdg_surface")) {
			struct objent *tl = obj_find(ds, le32(b));
			struct objent *xs = obj_find(ds, oid);
			if (tl && xs)
				tl->aux = xs->aux;
		} else if (!strcmp(e->name, "xdg_toplevel") &&
			   (!strcmp(m->name, "set_app_id") ||
			    !strcmp(m->name, "set_title")) && blen >= 8) {
			uint32_t sl = le32(b);
			if (sl > 0 && sl < 1024 && sl <= blen - 4) {
				char **dst = !strcmp(m->name, "set_app_id")
					? &e->app_id : &e->title;
				free(*dst);
				*dst = strndup((const char *)b + 4, sl - 1);
			}
		} else if (!strcmp(m->name, "get_popup") &&
			   !strcmp(e->name, "xdg_surface") && blen >= 12) {
			/* xdg_surface.get_popup(new id popup,
			 *   parent xdg_surface, positioner):
			 * e->aux is this surface's wl_surface. */
			struct objent *par = obj_find(ds, le32(b + 4));
			if (ds->npopups < 8) {
				struct popup_rec *r =
					&ds->popups[ds->npopups++];
				r->popup = le32(b);
				r->surface = e->aux;
				r->parent = par ? par->aux : 0;
				r->x = r->y = r->w = r->h = 0;
			}
		} else if (!strcmp(m->name, "create_pool") &&
			   !strcmp(e->name, "wl_shm") && blen >= 8 &&
			   ds->last_fd >= 0 && ds->npools < 8) {
			int d = dup(ds->last_fd);
			if (d >= 0) {
				struct shm_pool *pl =
					&ds->pools[ds->npools++];
				pl->id = le32(b);
				pl->fd = d;
				pl->size = le32(b + 4);
			}
		} else if (!strcmp(m->name, "create_buffer") &&
			   !strcmp(e->name, "wl_shm_pool") && blen >= 24 &&
			   ds->nbufs < 32) {
			struct shm_buf *bf = &ds->bufs[ds->nbufs++];
			bf->id = le32(b);
			bf->pool = oid;
			bf->off = le32(b + 4);
			bf->w = le32(b + 8);
			bf->h = le32(b + 12);
			bf->stride = le32(b + 16);
			bf->fmt = le32(b + 20);
		} else if (!strcmp(m->name, "resize") &&
			   !strcmp(e->name, "wl_shm_pool")) {
			for (int i = 0; i < ds->npools; i++)
				if (ds->pools[i].id == oid)
					ds->pools[i].size = le32(b);
		} else if (!strcmp(m->name, "attach") &&
			   !strcmp(e->name, "wl_surface")) {
			int i;
			for (i = 0; i < ds->npend; i++)
				if (ds->pend[i].surf == oid)
					break;
			if (i == ds->npend && ds->npend < 16)
				ds->pend[ds->npend++].surf = oid;
			if (i < ds->npend)
				ds->pend[i].buf = le32(b);
		}
	}

	/* wl_surface.commit has no args: the pending attach buffer
	 * becomes the committed one on the surface's objent. */
	if (dir == DUMP_REQ && !strcmp(m->name, "commit") &&
	    !strcmp(e->name, "wl_surface"))
		for (int i = 0; i < ds->npend; i++)
			if (ds->pend[i].surf == oid) {
				e->aux2 = ds->pend[i].buf;
				ds->pend[i] = ds->pend[--ds->npend];
				break;
			}

	/* Real compositor-issued input serials. Grabs/moves/drags are
	 * validated against the serial of the last press (button down /
	 * key down / touch down); set_cursor wants the pointer enter
	 * serial. Forged events feed through here too, so skip while
	 * injecting - they are not valid serials. */
	if (dir == DUMP_EV && !ds->injecting && m && blen >= 4) {
		if (!strcmp(e->name, "wl_pointer") &&
		    !strcmp(m->name, "enter"))
			ds->last_enter_serial = le32(b);
		else if (blen >= 16 &&
			 ((!strcmp(e->name, "wl_pointer") &&
			   !strcmp(m->name, "button")) ||
			  (!strcmp(e->name, "wl_keyboard") &&
			   !strcmp(m->name, "key"))) &&
			 le32(b + 12) == 1) /* state == pressed */
			ds->last_press_serial = le32(b);
		else if (!strcmp(e->name, "wl_touch") &&
			 !strcmp(m->name, "down"))
			ds->last_press_serial = le32(b);
	}

	/* wl_keyboard.keymap(format u, fd h, size u): format 1 is the
	 * xkb keymap text - invert it so `type` follows the client's
	 * layout instead of assuming US. */
	if (dir == DUMP_EV && !strcmp(e->name, "wl_keyboard") &&
	    !strcmp(m->name, "keymap") && blen >= 8 && le32(b) == 1 &&
	    le32(b + 4) > 0 && le32(b + 4) <= (4u << 20) &&
	    ds->last_fd >= 0)
		km_load(ds, ds->last_fd, le32(b + 4));

	/* Popup lifecycle: geometry + dismissal. */
	if (dir == DUMP_EV && m && !strcmp(e->name, "xdg_popup")) {
		if (!strcmp(m->name, "configure") && blen >= 16) {
			for (int i = 0; i < ds->npopups; i++)
				if (ds->popups[i].popup == oid) {
					ds->popups[i].x = (int32_t)le32(b);
					ds->popups[i].y = (int32_t)le32(b + 4);
					ds->popups[i].w = (int32_t)le32(b + 8);
					ds->popups[i].h = (int32_t)le32(b + 12);
				}
		} else if (!strcmp(m->name, "popup_done"))
			popup_del(ds, oid, 0);
	}

	if (dir == DUMP_REQ && !strcmp(m->name, "destroy")) {
		if (!strcmp(e->name, "wl_shm_pool")) {
			for (int i = 0; i < ds->npools; i++)
				if (ds->pools[i].id == oid) {
					close(ds->pools[i].fd);
					ds->pools[i] =
						ds->pools[--ds->npools];
					break;
				}
			for (int i = 0; i < ds->nbufs; i++)
				if (ds->bufs[i].pool == oid) {
					ds->bufs[i] = ds->bufs[--ds->nbufs];
					i--;
				}
		} else if (!strcmp(e->name, "wl_buffer")) {
			for (int i = 0; i < ds->nbufs; i++)
				if (ds->bufs[i].id == oid) {
					ds->bufs[i] = ds->bufs[--ds->nbufs];
					break;
				}
		}
		popup_del(ds, oid, oid);
		obj_del(ds, oid);
	}
	if (dir == DUMP_EV && !strcmp(e->name, "wl_display") &&
	    op == 1 && blen >= 4)
		obj_del(ds, le32(b)); /* wl_display.delete_id */
}

int dump_target_info(struct dump_state *ds, struct dump_target *t)
{
	memset(t, 0, sizeof(*t));
	t->pointer = ds->last_pointer;
	t->keyboard = ds->last_keyboard;
	t->seat_version = ds->seat_version;
	t->real_serial = ds->last_press_serial;
	t->nkeymap = ds->nkm;
	for (int i = ds->nobj - 1; i >= 0; i--) {
		struct objent *e = &ds->objs[i];
		if (!strcmp(e->name, "xdg_toplevel") && e->aux) {
			t->surface = e->aux;
			struct objent *se = obj_find(ds, e->aux);
			if (se)
				t->shotbuf = se->aux2;
			if (e->app_id)
				snprintf(t->app_id, sizeof(t->app_id),
					 "%s", e->app_id);
			if (e->title)
				snprintf(t->title, sizeof(t->title),
					 "%s", e->title);
			break;
		}
	}
	for (int i = 0; i < ds->npopups; i++) {
		t->popups[i].surface = ds->popups[i].surface;
		t->popups[i].parent = ds->popups[i].parent;
		t->popups[i].x = ds->popups[i].x;
		t->popups[i].y = ds->popups[i].y;
		t->popups[i].w = ds->popups[i].w;
		t->popups[i].h = ds->popups[i].h;
	}
	t->npopups = ds->npopups;
	return t->surface != 0;
}

void dump_set_injecting(struct dump_state *ds, int on)
{
	if (ds)
		ds->injecting = on;
}

int dump_keymap_lookup(struct dump_state *ds, uint32_t cp,
		       int *evdev, int *shift)
{
	for (int i = 0; i < ds->nkm; i++)
		if (ds->km[i].cp == cp) {
			*evdev = ds->km[i].evdev;
			*shift = ds->km[i].shift;
			return 1;
		}
	return 0;
}

int dump_shot(struct dump_state *ds, const char *path)
{
	uint32_t surf = 0;
	for (int i = ds->nobj - 1; i >= 0; i--)
		if (!strcmp(ds->objs[i].name, "xdg_toplevel") &&
		    ds->objs[i].aux) {
			surf = ds->objs[i].aux;
			break;
		}
	struct objent *se = surf ? obj_find(ds, surf) : NULL;
	if (!se || !se->aux2) {
		errno = ENODEV; /* no toplevel or no committed buffer */
		return -1;
	}
	struct shm_buf *b = NULL;
	struct shm_pool *pl = NULL;
	for (int i = 0; i < ds->nbufs; i++)
		if (ds->bufs[i].id == se->aux2) {
			b = &ds->bufs[i];
			break;
		}
	if (b)
		for (int i = 0; i < ds->npools; i++)
			if (ds->pools[i].id == b->pool) {
				pl = &ds->pools[i];
				break;
			}
	if (!b || !pl || (b->fmt != 0 && b->fmt != 1) || !b->w || !b->h ||
	    (uint64_t)b->off + (uint64_t)b->stride * (b->h - 1) +
	    (uint64_t)b->w * 4 > pl->size) {
		errno = EINVAL; /* not shm-backed, or unsupported format */
		return -1;
	}
	uint8_t *m = mmap(NULL, pl->size, PROT_READ, MAP_SHARED,
			  pl->fd, 0);
	if (m == MAP_FAILED)
		return -1;
	FILE *f = fopen(path, "wb");
	if (!f) {
		int e = errno;
		munmap(m, pl->size);
		errno = e;
		return -1;
	}
	fprintf(f, "P6\n%u %u\n255\n", b->w, b->h);
	for (uint32_t y = 0; y < b->h; y++) {
		const uint8_t *row = m + b->off + (size_t)y * b->stride;
		for (uint32_t x = 0; x < b->w; x++) {
			uint32_t px = le32(row + x * 4);
			uint8_t rgb[3] = { px >> 16, px >> 8, px };
			fwrite(rgb, 1, 3, f);
		}
	}
	int bad = ferror(f) | (fclose(f) != 0);
	int e = errno;
	munmap(m, pl->size);
	if (bad) {
		errno = e ? e : EIO;
		return -1;
	}
	return 0;
}

/* Requests whose serial argument the compositor validates. off =
 * byte offset of the serial within the message body. kind: 0 = needs
 * the last press serial (grabs/moves/drags), 1 = wants the pointer
 * enter serial. soft: failure is non-fatal, keep the request when no
 * usable serial is known; !soft: drop it (a rejected grab kills its
 * popup; a dropped one still maps, non-grabbing). */
struct serfix {
	const char *iface, *method;
	uint8_t off;
	uint8_t kind;
	uint8_t soft;
};
static const struct serfix serfixes[] = {
	{ "xdg_popup", "grab", 4, 0, 0 },
	{ "xdg_toplevel", "show_window_menu", 4, 0, 0 },
	{ "xdg_toplevel", "move", 4, 0, 0 },
	{ "xdg_toplevel", "resize", 4, 0, 0 },
	{ "zxdg_popup_v6", "grab", 4, 0, 0 },
	{ "zxdg_toplevel_v6", "show_window_menu", 4, 0, 0 },
	{ "zxdg_toplevel_v6", "move", 4, 0, 0 },
	{ "zxdg_toplevel_v6", "resize", 4, 0, 0 },
	{ "wl_shell_surface", "move", 4, 0, 0 },
	{ "wl_shell_surface", "resize", 4, 0, 0 },
	{ "wl_shell_surface", "set_popup", 4, 0, 0 },
	{ "wl_data_device", "start_drag", 12, 0, 0 },
	{ "wl_pointer", "set_cursor", 0, 1, 1 },
	{ "wl_data_device", "set_selection", 4, 0, 1 },
	{ "zwp_primary_selection_device_v1", "set_selection", 4, 0, 1 },
	{ "gtk_primary_selection_device", "set_selection", 4, 0, 1 },
	{ "xdg_activation_token_v1", "set_serial", 0, 0, 1 },
};

/* returns 0 keep, 1 patch serial to *ser at *off, -1 drop */
static int req_action(struct dump_state *ds, struct objent *e,
		      const struct method *m, uint32_t blen, uint8_t *off,
		      uint32_t *ser)
{
	if (!e || !m)
		return 0;
	for (size_t i = 0; i < sizeof(serfixes) / sizeof(serfixes[0]);
	     i++)
		if (!strcmp(e->name, serfixes[i].iface) &&
		    !strcmp(m->name, serfixes[i].method)) {
			uint32_t s = serfixes[i].kind
				? ds->last_enter_serial
				: ds->last_press_serial;
			if ((uint32_t)serfixes[i].off + 4 > blen)
				return 0;
			if (s) {
				*off = serfixes[i].off;
				*ser = s;
				return 1;
			}
			return serfixes[i].soft ? 0 : -1;
		}
	return 0;
}

/* Shared message-boundary walk over pb->data. Each complete message
 * goes to dump_message. `filter` enables REQ splicing: serial
 * arguments are rewritten to the last real input serial, and
 * no-serial grabs are dropped. Kept messages are emitted to `out`
 * when non-NULL (up to cap bytes; overflow stays buffered for
 * later flush calls). Consumed bytes leave pb->data. */
static size_t walk(struct dump_state *ds, int dir, uint8_t *out,
		   size_t cap, int filter)
{
	struct pbuf *pb = &ds->pb[dir];
	size_t off = 0, o = 0;

	if (pb->broken) {
		size_t n = pb->len;
		if (out) { /* fail open: emit as much as fits */
			n = n < cap ? n : cap;
			memcpy(out, pb->data, n);
		}
		pb->len -= n;
		memmove(pb->data, pb->data + n, pb->len);
		return out ? n : 0;
	}

	while (pb->len - off >= 8) {
		uint32_t obj = le32(pb->data + off);
		uint16_t op = (uint16_t)(pb->data[off + 4] |
					 pb->data[off + 5] << 8);
		uint32_t sz = (uint32_t)pb->data[off + 6] |
			      (uint32_t)pb->data[off + 7] << 8;
		if (sz < 8 || sz > (1u << 22)) {
			if (!ds->quiet)
				printf("[%10.3f] [c%d] %s !! desync: bad size %u, "
				       "dump disabled for this direction\n",
				       now_ms(), ds->conn_id,
				       dir == DUMP_EV ? " -> " : "    ", sz);
			pb->broken = true;
			break;
		}
		if (pb->len - off < sz)
			break;

		uint8_t poff = 0;
		uint32_t pser = 0;
		int act = 0;
		if (filter && dir == DUMP_REQ) {
			struct objent *e = obj_find(ds, obj);
			const struct method *tab =
				e && e->def ? e->def->req : NULL;
			int n = nmethods(tab);
			const struct method *m =
				op < n ? &tab[op] : NULL;
			act = req_action(ds, e, m, sz - 8, &poff, &pser);
			if (act == -1)
				ds->mark_drop = 1;
		}
		if (out && act >= 0 && o + sz > cap)
			break; /* no room; leave for flush */
		dump_message(ds, dir, obj, op, pb->data + off + 8, sz - 8);
		if (out && act >= 0) {
			memcpy(out + o, pb->data + off, sz);
			if (act == 1)
				memcpy(out + o + 8 + poff, &pser, 4);
			o += sz;
		}
		off += sz;
	}

	if (off) {
		pb->len -= off;
		memmove(pb->data, pb->data + off, pb->len);
	}
	if (pb->nused) {
		pb->nfds -= pb->nused;
		memmove(pb->fds, pb->fds + pb->nused,
			pb->nfds * sizeof(int));
		pb->nused = 0;
	}
	return o;
}

size_t dump_splice_req(struct dump_state *ds, uint8_t *data, size_t len)
{
	struct pbuf *pb = &ds->pb[DUMP_REQ];

	if (pb->len + len > pb->cap) {
		pb->cap = (pb->cap + len) * 2 + 4096;
		pb->data = xrealloc(pb->data, pb->cap);
	}
	memcpy(pb->data + pb->len, data, len);
	pb->len += len;

	return walk(ds, DUMP_REQ, data, len, 1);
}

size_t dump_splice_flush(struct dump_state *ds, uint8_t *out, size_t cap)
{
	return walk(ds, DUMP_REQ, out, cap, 1);
}

/* ---------------- feed ---------------- */

static void *xrealloc(void *p, size_t n)
{
	void *r = realloc(p, n);
	if (!r) {
		perror("realloc");
		exit(1);
	}
	return r;
}

void dump_feed(struct dump_state *ds, int dir, const uint8_t *data,
	       size_t len, const int *fds, int nfds)
{
	struct pbuf *pb = &ds->pb[dir];

	if (pb->len + len > pb->cap) {
		pb->cap = (pb->cap + len) * 2 + 4096;
		pb->data = xrealloc(pb->data, pb->cap);
	}
	memcpy(pb->data + pb->len, data, len);
	pb->len += len;

	if (nfds) {
		if (nfds > pb->fdcap - pb->nfds) {
			pb->fdcap = (pb->fdcap + nfds) * 2 + 16;
			pb->fds = xrealloc(pb->fds, pb->fdcap * sizeof(int));
		}
		memcpy(pb->fds + pb->nfds, fds, nfds * sizeof(int));
		pb->nfds += nfds;
	}

	if (pb->broken) {
		pb->len = 0;
		pb->nfds = 0;
		pb->nused = 0;
		return;
	}

	walk(ds, dir, NULL, 0, 0);
}
