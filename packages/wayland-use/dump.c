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

#include "dmabuf_read.h"
#include "dump.h"
#include "shot.h"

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
	M("release", "", NULL),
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
	M("release", "", NULL),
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
	M("get_release", "n", "wl_callback"),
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
	M("shape", "iff", NULL),
	M("orientation", "if", NULL),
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
	M("get_surface_feedback", "no", "zwp_linux_dmabuf_feedback_v1"),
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
	M("create", "iiuu", NULL),
	M("create_immed", "niiuu", "wl_buffer"),
	M("set_sampling_device", "a", NULL),
	X,
};
static const struct method zwp_linux_buffer_params_ev[] = {
	M("created", "n", "wl_buffer"),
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
	M("get_tablet_tool_v2", "no", "wp_cursor_shape_device_v1"),
	X,
};
static const struct method wp_cursor_shape_device_req[] = {
	M("destroy", "", NULL),
	M("set_shape", "uu", NULL),
	X,
};
static const struct method xdg_activation_req[] = {
	M("destroy", "", NULL),
	M("get_activation_token", "n", "xdg_activation_token_v1"),
	M("activate", "so", NULL),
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
	uint64_t gen;
	char *name;
	const struct interface_def *def;
	uint32_t version;       /* wl_seat / wl_pointer / wl_keyboard bound version */
	uint32_t aux;           /* xdg_surface/xdg_toplevel: backing wl_surface */
	uint32_t aux2;          /* wl_surface: committed wl_buffer id */
	uint32_t aux3;          /* wl_surface: buffer_scale (0 = unset, i.e. 1) */
	uint32_t buf_transform; /* wl_surface: buffer_transform */
	int buf_w, buf_h;       /* wl_surface: committed buffer pixel size */
	int surface_clean;
	int client_set_geom;    /* xdg_surface: client called set_window_geometry */
	int proxy_geom_managed; /* xdg_surface: proxy maintains set_window_geometry */
	int proxy_geom_w;       /* xdg_surface: last proxy-sent window geometry width */
	int proxy_geom_h;       /* xdg_surface: last proxy-sent window geometry height */
	int32_t geom_x, geom_y, geom_w, geom_h; /* xdg_surface client geometry */
	char *app_id;           /* xdg_toplevel */
	char *title;            /* xdg_toplevel */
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
 * client may close its own and the mapping must stay valid. Buffers
 * outlive their pool object (clients routinely destroy pools right
 * after create_buffer), so a destroyed pool keeps its fd while any
 * buffer still references it. */
struct shm_pool {
	uint32_t id;
	int fd;
	uint32_t size;
	int dead; /* pool object destroyed; drop when unreferenced */
};

struct shm_buf {
	uint32_t id, pool;          /* buffer / owning pool object ids */
	uint32_t off, w, h, stride; /* placement within the pool */
	uint32_t fmt;               /* wl_shm_format */
};

/* zwp_linux_dmabuf_v1 bookkeeping for `shot` on GPU-rendered
 * clients: params objects gather planes until create/create_immed
 * turns them into a wl_buffer. Plane fds are dup'd so the buffer
 * stays readable after the client moves on. */
struct dparams {
	uint32_t id;
	struct dmbuf_info b;
	int pending; /* create() issued, 'created' event carries the id */
};
struct dmbuf {
	uint32_t id; /* wl_buffer id */
	struct dmbuf_info b;
};

/* wp_viewport per surface: the src rect (buffer px, fixed-point
 * /256) is stretched onto dst (surface units). Needed to map `shot`
 * image pixels back to click surface coordinates. */
struct vport {
	uint32_t id, surf;
	int has_src, sx, sy, sw, sh;
	int has_dst, dw, dh;
};

/* wl_subsurface placement and z-order for compositing subsurfaces
 * (e.g. Firefox WebRender dmabuf child under GTK shm toplevel) in `shot`.
 * subs[] is kept in bottom-to-top stacking order; `below` partitions
 * children placed below their parent from those above. */
struct subsurf {
	uint32_t id;
	uint32_t surface;
	uint32_t parent;
	int32_t x, y;
	int32_t pend_x, pend_y;
	int has_pend_pos;
	int below;
};

/* One key+level of the client's keymap, inverted for `type`. */
struct km_ent {
	uint32_t cp;
	uint8_t evdev;
	int8_t shift;
};

struct km_code { char name[12]; int ev; };
#define KM_MAXCODES 280
#define DUMP_MAX_POOLS   64
#define DUMP_MAX_BUFS    256
#define DUMP_MAX_DPARAMS 32
#define DUMP_MAX_DMBS    128
#define DUMP_MAX_VPORTS  64
#define DUMP_MAX_SUBS    128
#define DUMP_MAX_PEND    64

struct dump_state {
	int conn_id;
	struct objent *objs;
	int nobj, capobj;
	uint64_t next_gen;
	struct pbuf pb[2];
	uint32_t last_pointer, last_keyboard;
	uint32_t seat_version;
	uint32_t last_enter_serial; /* last real wl_pointer.enter serial */
	uint32_t last_press_serial; /* last real button/key down serial */
	uint32_t forged_serials[32];
	uint8_t forged_serial_pos;
	int last_input_was_forged;  /* most recent input event came from wayluse */
	int injecting;             /* forged events in flight */
	int unknown_request_seen;  /* an extension request with unknown FD signature */
	int request_fd_missing;
	int mark_drop;             /* print marker for dropped req */
	uint32_t registry_for_subcompositor, subcompositor_name, subcompositor_version;
	uint32_t shm_global_name, shm_global_version;
	struct popup_rec popups[8];
	int npopups;
	struct shm_pool pools[DUMP_MAX_POOLS];
	int npools;
	struct shm_buf bufs[DUMP_MAX_BUFS];
	int nbufs;
	struct dparams dparams[DUMP_MAX_DPARAMS];
	int ndparams;
	struct dmbuf dmbs[DUMP_MAX_DMBS];
	int ndmbs;
	struct vport vports[DUMP_MAX_VPORTS];
	int nvports;
	struct subsurf subs[DUMP_MAX_SUBS];
	int nsub;
	struct { uint32_t surf, buf; int w, h, has_dim; } pend[DUMP_MAX_PEND]; /* attach w/o commit */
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
		free(e->app_id);
		free(e->title);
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
	}
	memset(e, 0, sizeof(*e));
	e->id = id;
	e->gen = ++ds->next_gen;
	e->name = strdup(name);
	e->def = find_def(name);
}

static void obj_del(struct dump_state *ds, uint32_t id)
{
	for (int i = 0; i < ds->nobj; i++) {
		if (ds->objs[i].id == id) {
			int was_kb = ds->objs[i].name &&
				     !strcmp(ds->objs[i].name, "wl_keyboard");
			if (ds->last_pointer == id) ds->last_pointer = 0;
			if (ds->last_keyboard == id) ds->last_keyboard = 0;
			free(ds->objs[i].name);
			free(ds->objs[i].app_id);
			free(ds->objs[i].title);
			ds->objs[i] = ds->objs[--ds->nobj];
			if (was_kb) {
				int any_kb = 0;
				for (int j = 0; j < ds->nobj; j++)
					if (ds->objs[j].name &&
					    !strcmp(ds->objs[j].name, "wl_keyboard")) {
						any_kb = 1;
						break;
					}
				if (!any_kb)
					ds->nkm = 0;
			}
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
	for (int i = 0; i < ds->nobj; i++) {
		free(ds->objs[i].name);
		free(ds->objs[i].app_id);
		free(ds->objs[i].title);
	}
	free(ds->objs);
	for (int i = 0; i < ds->npools; i++)
		close(ds->pools[i].fd);
	for (int i = 0; i < ds->ndmbs; i++)
		for (int j = 0; j < ds->dmbs[i].b.nplanes; j++)
			if (ds->dmbs[i].b.fds[j] >= 0)
				close(ds->dmbs[i].b.fds[j]);
	for (int i = 0; i < ds->ndparams; i++)
		for (int j = 0; j < ds->dparams[i].b.nplanes; j++)
			if (ds->dparams[i].b.fds[j] >= 0)
				close(ds->dparams[i].b.fds[j]);
	dmbuf_read_shutdown();
	free(ds->km);
	for (int d = 0; d < 2; d++) {
		free(ds->pb[d].data);
		free(ds->pb[d].fds);
	}
	free(ds);
}

static struct dparams *dparams_find(struct dump_state *ds, uint32_t id)
{
	for (int i = 0; i < ds->ndparams; i++)
		if (ds->dparams[i].id == id)
			return &ds->dparams[i];
	return NULL;
}

static void dparams_drop(struct dump_state *ds, uint32_t id)
{
	for (int i = 0; i < ds->ndparams; i++)
		if (ds->dparams[i].id == id) {
			for (int j = 0; j < ds->dparams[i].b.nplanes; j++)
				if (ds->dparams[i].b.fds[j] >= 0)
					close(ds->dparams[i].b.fds[j]);
			ds->dparams[i] = ds->dparams[--ds->ndparams];
			return;
		}
}

/* Planes from a finished params object become a tracked wl_buffer;
 * fd ownership moves (params keeps only unclaimed slots). */
static void dmabuf_finish(struct dump_state *ds, struct dparams *dp,
			  uint32_t buf_id)
{
	if (ds->ndmbs >= DUMP_MAX_DMBS || !dp->b.nplanes)
		return;
	struct dmbuf *d = &ds->dmbs[ds->ndmbs++];
	d->id = buf_id;
	d->b = dp->b;
	for (int i = 0; i < dp->b.nplanes; i++)
		dp->b.fds[i] = -1;
}

/* Drop a destroyed pool once no buffer references it. */
static void pool_gc(struct dump_state *ds, uint32_t pool)
{
	for (int i = 0; i < ds->npools; i++)
		if (ds->pools[i].id == pool) {
			if (!ds->pools[i].dead)
				return;
			for (int j = 0; j < ds->nbufs; j++)
				if (ds->bufs[j].pool == pool)
					return;
			close(ds->pools[i].fd);
			ds->pools[i] = ds->pools[--ds->npools];
			return;
		}
}

static struct subsurf *subsurf_find(struct dump_state *ds, uint32_t id)
{
	for (int i = 0; i < ds->nsub; i++)
		if (ds->subs[i].id == id)
			return &ds->subs[i];
	return NULL;
}

static void subsurf_del_at(struct dump_state *ds, int idx)
{
	if (idx < 0 || idx >= ds->nsub)
		return;
	if (idx + 1 < ds->nsub)
		memmove(&ds->subs[idx], &ds->subs[idx + 1],
			(size_t)(ds->nsub - idx - 1) * sizeof(ds->subs[0]));
	ds->nsub--;
}

static void subsurf_del(struct dump_state *ds, uint32_t id)
{
	for (int i = 0; i < ds->nsub; i++)
		if (ds->subs[i].id == id) {
			subsurf_del_at(ds, i);
			return;
		}
}

static void subsurf_del_for_surface(struct dump_state *ds, uint32_t surf)
{
	for (int i = 0; i < ds->nsub; ) {
		if (ds->subs[i].surface == surf || ds->subs[i].parent == surf)
			subsurf_del_at(ds, i);
		else
			i++;
	}
}

static void subsurf_add(struct dump_state *ds, uint32_t id, uint32_t surface,
			uint32_t parent)
{
	subsurf_del(ds, id);
	if (ds->nsub >= DUMP_MAX_SUBS)
		return;
	struct subsurf *s = &ds->subs[ds->nsub++];
	memset(s, 0, sizeof(*s));
	s->id = id;
	s->surface = surface;
	s->parent = parent;
}

static void subsurf_place(struct dump_state *ds, uint32_t id,
			  uint32_t sibling, int above)
{
	int idx = -1;
	for (int i = 0; i < ds->nsub; i++)
		if (ds->subs[i].id == id) {
			idx = i;
			break;
		}
	if (idx < 0 || ds->subs[idx].surface == sibling)
		return;
	struct subsurf cur = ds->subs[idx];
	subsurf_del_at(ds, idx);
	int ins = -1;
	if (sibling == cur.parent) {
		cur.below = above ? 0 : 1;
		ins = above ? 0 : ds->nsub;
	} else {
		for (int i = 0; i < ds->nsub; i++)
			if (ds->subs[i].surface == sibling &&
			    ds->subs[i].parent == cur.parent) {
				cur.below = ds->subs[i].below;
				ins = above ? i + 1 : i;
				break;
			}
	}
	if (ins < 0)
		ins = idx;
	if (ins < ds->nsub)
		memmove(&ds->subs[ins + 1], &ds->subs[ins],
			(size_t)(ds->nsub - ins) * sizeof(ds->subs[0]));
	ds->subs[ins] = cur;
	ds->nsub++;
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
			if (l == 0) {
				dprintf("nil");
				last_str = "";
				break;
			}
			size_t pad = ((size_t)l + 3u) & ~(size_t)3u;
			if (pad > (size_t)(end - p))
				goto trunc;
			dprintf("\"%.*s\"", (int)(l - 1), (const char *)p);
			last_str = (const char *)p;
			p += pad;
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
			size_t pad = ((size_t)l + 3u) & ~(size_t)3u;
			if (pad > (size_t)(end - p))
				goto trunc;
			p += pad;
			break;
		}
		case 'h':
			/* fds travel out-of-band; no body word is consumed */
			if (pb->nused < pb->nfds) {
				ds->last_fd = pb->fds[pb->nused++];
				dprintf("fd %d", ds->last_fd);
			} else {
				if (pb == &ds->pb[DUMP_REQ]) ds->request_fd_missing = 1;
				dprintf("fd??");
			}
			break;
		case 'n': {
			uint32_t id = le32(p);
			p += 4;
			const char *ni = m->new_iface ? m->new_iface : "?";
			dprintf("new id %s@%u", ni, id);
			if (id)
				obj_add(ds, id, ni);
			break;
		}
		case 'N': {
			uint32_t id = le32(p);
			p += 4;
			dprintf("new id %s@%u", last_str, id);
			if (id)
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
	if (dir == DUMP_REQ) ds->request_fd_missing = 1;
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

static int buffer_dims(const struct dump_state *ds, uint32_t buf_id,
		       int *w, int *h)
{
	if (!ds || !buf_id)
		return 0;
	for (int i = 0; i < ds->nbufs; i++)
		if (ds->bufs[i].id == buf_id) {
			*w = (int)ds->bufs[i].w;
			*h = (int)ds->bufs[i].h;
			return 1;
		}
	for (int i = 0; i < ds->ndmbs; i++)
		if (ds->dmbs[i].id == buf_id) {
			*w = (int)ds->dmbs[i].b.w;
			*h = (int)ds->dmbs[i].b.h;
			return 1;
		}
	return 0;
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
		if (dir == DUMP_REQ) ds->unknown_request_seen = 1;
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
		if (dir == DUMP_REQ) ds->unknown_request_seen = 1;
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
	/* dump_args may grow the object table while decoding a new_id. */
	e = obj_find(ds, oid);
	if (!e) return;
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
			if (il == sizeof("wl_seat") && voff + 8 <= blen &&
			    !memcmp(b + 8, "wl_seat", sizeof("wl_seat"))) {
				uint32_t ver = le32(b + voff);
				uint32_t seat_id = le32(b + voff + 4);
				ds->seat_version = ver;
				struct objent *seat = obj_find(ds, seat_id);
				if (seat)
					seat->version = ver;
			}
		} else if (!strcmp(m->name, "get_pointer") &&
			   !strcmp(e->name, "wl_seat")) {
			uint32_t pid = le32(b);
			uint32_t ver = e->version ? e->version : ds->seat_version;
			ds->last_pointer = pid;
			struct objent *pe = obj_find(ds, pid);
			if (pe)
				pe->version = ver;
		} else if (!strcmp(m->name, "get_keyboard") &&
			 !strcmp(e->name, "wl_seat")) {
			uint32_t kid = le32(b);
			uint32_t ver = e->version ? e->version : ds->seat_version;
			ds->last_keyboard = kid;
			struct objent *ke = obj_find(ds, kid);
			if (ke)
				ke->version = ver;
		} else if (!strcmp(m->name, "get_xdg_surface") &&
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
		} else if (!strcmp(m->name, "get_subsurface") &&
			   !strcmp(e->name, "wl_subcompositor") && blen >= 12) {
			uint32_t sub_id = le32(b);
			uint32_t surf_id = le32(b + 4);
			uint32_t par_id = le32(b + 8);
			struct objent *sub = obj_find(ds, sub_id);
			if (sub) { sub->aux = surf_id; sub->aux2 = par_id; }
			subsurf_add(ds, sub_id, surf_id, par_id);
		} else if (!strcmp(e->name, "wl_subsurface") &&
			   !strcmp(m->name, "set_position") && blen >= 8) {
			struct subsurf *s = subsurf_find(ds, oid);
			if (s) {
				s->pend_x = (int32_t)le32(b);
				s->pend_y = (int32_t)le32(b + 4);
				s->has_pend_pos = 1;
			}
		} else if (!strcmp(e->name, "wl_subsurface") &&
			   !strcmp(m->name, "place_above") && blen >= 4) {
			subsurf_place(ds, oid, le32(b), 1);
		} else if (!strcmp(e->name, "wl_subsurface") &&
			   !strcmp(m->name, "place_below") && blen >= 4) {
			subsurf_place(ds, oid, le32(b), 0);
		} else if (!strcmp(m->name, "get_popup") &&
			   !strcmp(e->name, "xdg_surface") && blen >= 12) {
			/* xdg_surface.get_popup(new id popup,
			 *   parent xdg_surface, positioner):
			 * e->aux is this surface's wl_surface. */
			struct objent *par = obj_find(ds, le32(b + 4));
			struct objent *popup = obj_find(ds, le32(b));
			if (popup) popup->aux = e->aux;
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
			   ds->last_fd >= 0 && ds->npools < DUMP_MAX_POOLS) {
			int d = dup(ds->last_fd);
			if (d >= 0) {
				struct shm_pool *pl =
					&ds->pools[ds->npools++];
				pl->id = le32(b);
				pl->fd = d;
				pl->size = le32(b + 4);
				pl->dead = 0;
			}
		} else if (!strcmp(m->name, "create_buffer") &&
			   !strcmp(e->name, "wl_shm_pool") && blen >= 24 &&
			   ds->nbufs < DUMP_MAX_BUFS) {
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
		} else if (!strcmp(m->name, "create_params") &&
			   !strcmp(e->name, "zwp_linux_dmabuf_v1") &&
			   ds->ndparams < DUMP_MAX_DPARAMS) {
			struct dparams *dp = &ds->dparams[ds->ndparams++];
			memset(dp, 0, sizeof(*dp));
			dp->id = le32(b);
			for (int i = 0; i < 4; i++)
				dp->b.fds[i] = -1;
		} else if (!strcmp(m->name, "add") &&
			   !strcmp(e->name, "zwp_linux_buffer_params_v1") &&
			   blen >= 20 && ds->last_fd >= 0) {
			/* add(fd, plane_idx, offset, stride, mod_hi, mod_lo):
			 * 'h' sits in the fd queue, the body is 5 u32s. */
			struct dparams *dp = dparams_find(ds, oid);
			if (dp && dp->b.nplanes < 4) {
				int i = le32(b);
				if (i < 4 && dp->b.fds[i] < 0) {
					dp->b.fds[i] = dup(ds->last_fd);
					dp->b.off[i] = le32(b + 4);
					dp->b.stride[i] = le32(b + 8);
					dp->b.modifier =
						(uint64_t)le32(b + 12) << 32 |
						le32(b + 16);
					if (i >= dp->b.nplanes)
						dp->b.nplanes = i + 1;
				}
			}
		} else if ((!strcmp(m->name, "create_immed") ||
			    !strcmp(m->name, "create")) &&
			   !strcmp(e->name, "zwp_linux_buffer_params_v1") &&
			   blen >= 16) {
			struct dparams *dp = dparams_find(ds, oid);
			if (dp) {
				if (!strcmp(m->name, "create_immed")) {
					dp->b.w = le32(b + 4);
					dp->b.h = le32(b + 8);
					dp->b.fmt = le32(b + 12);
					dp->b.flags = blen >= 20 ? le32(b + 16) : 0;
					dmabuf_finish(ds, dp, le32(b));
				} else {
					dp->b.w = le32(b);
					dp->b.h = le32(b + 4);
					dp->b.fmt = le32(b + 8);
					dp->b.flags = le32(b + 12);
					dp->pending = 1;
				}
			}
		} else if (!strcmp(m->name, "set_window_geometry") &&
			   !strcmp(e->name, "xdg_surface") && blen >= 16) {
			e->client_set_geom = 1;
			e->proxy_geom_managed = 0;
			e->geom_x = (int32_t)le32(b);
			e->geom_y = (int32_t)le32(b + 4);
			e->geom_w = (int32_t)le32(b + 8);
			e->geom_h = (int32_t)le32(b + 12);
		} else if (!strcmp(m->name, "set_buffer_transform") &&
			   !strcmp(e->name, "wl_surface") && blen >= 4) {
			e->buf_transform = le32(b);
		} else if (!strcmp(m->name, "set_buffer_scale") &&
			   !strcmp(e->name, "wl_surface") && blen >= 4) {
			e->aux3 = le32(b);
		} else if (!strcmp(m->name, "get_viewport") &&
			   !strcmp(e->name, "wp_viewporter") && blen >= 8 &&
			   ds->nvports < DUMP_MAX_VPORTS) {
			struct vport *v = &ds->vports[ds->nvports++];
			memset(v, 0, sizeof(*v));
			v->id = le32(b);
			v->surf = le32(b + 4);
		} else if (!strcmp(e->name, "wp_viewport") &&
			   (!strcmp(m->name, "set_source") ||
			    !strcmp(m->name, "set_destination")) &&
			   blen >= 8) {
			struct vport *v = NULL;
			for (int i = 0; i < ds->nvports; i++)
				if (ds->vports[i].id == oid)
					v = &ds->vports[i];
			if (v && !strcmp(m->name, "set_source") && blen >= 16) {
				v->has_src = 1;
				v->sx = (int32_t)le32(b) / 256;
				v->sy = (int32_t)le32(b + 4) / 256;
				v->sw = (int32_t)le32(b + 8) / 256;
				v->sh = (int32_t)le32(b + 12) / 256;
			} else if (v) {
				v->has_dst = 1;
				v->dw = (int32_t)le32(b);
				v->dh = (int32_t)le32(b + 4);
			}
		} else if (!strcmp(m->name, "attach") &&
			   !strcmp(e->name, "wl_surface")) {
			int i;
			for (i = 0; i < ds->npend; i++)
				if (ds->pend[i].surf == oid)
					break;
			if (i == ds->npend && ds->npend < DUMP_MAX_PEND)
				ds->pend[ds->npend++].surf = oid;
			if (i < ds->npend) {
				uint32_t buf_id = le32(b);
				int bw = 0, bh = 0;
				ds->pend[i].buf = buf_id;
				if (!buf_id) {
					ds->pend[i].w = 0;
					ds->pend[i].h = 0;
					ds->pend[i].has_dim = 1;
				} else if (buffer_dims(ds, buf_id, &bw, &bh)) {
					ds->pend[i].w = bw;
					ds->pend[i].h = bh;
					ds->pend[i].has_dim = 1;
				} else {
					ds->pend[i].has_dim = 0;
				}
			}
		}
	}

	/* wl_surface.commit has no args: the pending attach buffer
	 * becomes the committed one on the surface's objent, and
	 * pending positions on child subsurfaces take effect. */
	if (dir == DUMP_REQ && !strcmp(m->name, "commit") &&
	    !strcmp(e->name, "wl_surface")) {
		for (int i = 0; i < ds->npend; i++)
			if (ds->pend[i].surf == oid) {
				e->aux2 = ds->pend[i].buf;
				if (ds->pend[i].has_dim) {
					e->buf_w = ds->pend[i].w;
					e->buf_h = ds->pend[i].h;
				} else if (!e->aux2) {
					e->buf_w = e->buf_h = 0;
				} else {
					int bw = 0, bh = 0;
					if (buffer_dims(ds, e->aux2, &bw, &bh)) {
						e->buf_w = bw;
						e->buf_h = bh;
					}
				}
				ds->pend[i] = ds->pend[--ds->npend];
				break;
			}
		for (int i = 0; i < ds->nsub; i++)
			if (ds->subs[i].parent == oid &&
			    ds->subs[i].has_pend_pos) {
				ds->subs[i].x = ds->subs[i].pend_x;
				ds->subs[i].y = ds->subs[i].pend_y;
				ds->subs[i].has_pend_pos = 0;
			}
	}

	/* Real compositor-issued input serials. Grabs/moves/drags are
	 * validated against the serial of the last press (button down /
	 * key down / touch down); set_cursor wants the pointer enter
	 * serial. Forged events feed through here too, so record their
	 * serials separately so xdg_popup.grab triggered by injected input
	 * can be dropped instead of patched with a stale real serial. */
	if (dir == DUMP_EV && m) {
		int is_ptr = !strcmp(e->name, "wl_pointer");
		int is_kb = !strcmp(e->name, "wl_keyboard");
		int is_touch = !strcmp(e->name, "wl_touch");
		if (ds->injecting) {
			if (is_ptr || is_kb || is_touch)
				ds->last_input_was_forged = 1;
			if (blen >= 4 &&
			    ((is_ptr && (!strcmp(m->name, "enter") ||
					 !strcmp(m->name, "button"))) ||
			     (is_kb && (!strcmp(m->name, "enter") ||
					!strcmp(m->name, "key"))) ||
			     (is_touch && !strcmp(m->name, "down")))) {
				uint32_t fser = le32(b);
				if (fser) {
					ds->forged_serials[ds->forged_serial_pos] = fser;
					ds->forged_serial_pos =
						(uint8_t)((ds->forged_serial_pos + 1) & 31);
				}
			}
		} else if (blen >= 4) {
			uint32_t rser = 0;
			if (is_ptr && !strcmp(m->name, "enter")) {
				rser = le32(b);
				ds->last_enter_serial = rser;
				ds->last_input_was_forged = 0;
			} else if (is_ptr && !strcmp(m->name, "motion")) {
				ds->last_input_was_forged = 0;
			} else if (blen >= 16 &&
				   ((is_ptr && !strcmp(m->name, "button")) ||
				    (is_kb && !strcmp(m->name, "key"))) &&
				   le32(b + 12) == 1) { /* state == pressed */
				rser = le32(b);
				ds->last_press_serial = rser;
				ds->last_input_was_forged = 0;
			} else if (is_touch && !strcmp(m->name, "down")) {
				rser = le32(b);
				ds->last_press_serial = rser;
				ds->last_input_was_forged = 0;
			}
			if (rser) {
				for (int i = 0; i < 32; i++)
					if (ds->forged_serials[i] == rser)
						ds->forged_serials[i] = 0;
			}
		}
	}

	/* wl_keyboard.keymap(format u, fd h, size u): format 1 is the
	 * xkb keymap text - invert it so `type` follows the client's
	 * layout instead of assuming US. */
	if (dir == DUMP_EV && !strcmp(e->name, "wl_keyboard") &&
	    !strcmp(m->name, "keymap") && blen >= 8 && le32(b) == 1 &&
	    le32(b + 4) > 0 && le32(b + 4) <= (4u << 20) &&
	    ds->last_fd >= 0)
		km_load(ds, ds->last_fd, le32(b + 4));

	if (dir == DUMP_EV && !strcmp(e->name, "wl_registry")) {
		if (op == 0 && blen >= 16) {
			uint32_t name = le32(b), length = le32(b + 4);
			size_t padded = ((size_t)length + 3) & ~(size_t)3;
			if (length && padded <= blen - 12 && b[8 + length - 1] == 0) {
				if (!strcmp((const char *)b + 8, "wl_subcompositor")) {
					ds->registry_for_subcompositor = oid;
					ds->subcompositor_name = name;
					ds->subcompositor_version = le32(b + 8 + padded);
				} else if (!strcmp((const char *)b + 8, "wl_shm")) {
					ds->shm_global_name = name;
					ds->shm_global_version = le32(b + 8 + padded);
				}
			}
		} else if (op == 1 && blen >= 4) {
			if (le32(b) == ds->subcompositor_name) {
				ds->registry_for_subcompositor = ds->subcompositor_name = 0;
				ds->subcompositor_version = 0;
			}
			if (le32(b) == ds->shm_global_name)
				ds->shm_global_name = ds->shm_global_version = 0;
		}
	}

	/* Async dmabuf buffer creation completes with a 'created'
	 * event carrying the wl_buffer id; 'failed' voids it. */
	if (dir == DUMP_EV && m &&
	    !strcmp(e->name, "zwp_linux_buffer_params_v1")) {
		struct dparams *dp = dparams_find(ds, oid);
		if (dp && dp->pending) {
			if (op == 0 && blen >= 4)
				dmabuf_finish(ds, dp, le32(b));
			else if (op == 1)
				dp->pending = 0;
		}
	}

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

	if (dir == DUMP_REQ && !strcmp(e->name, "wl_fixes") &&
	    !strcmp(m->name, "destroy_registry") && blen >= 4) {
		obj_del(ds, le32(b));
		return;
	}
	if (dir == DUMP_REQ && (!strcmp(m->name, "destroy") ||
	    !strcmp(m->name, "release"))) {
		if (!strcmp(e->name, "wl_shm_pool")) {
			for (int i = 0; i < ds->npools; i++)
				if (ds->pools[i].id == oid)
					ds->pools[i].dead = 1;
			pool_gc(ds, oid);
		} else if (!strcmp(e->name, "wl_buffer")) {
			uint32_t pool = 0;
			for (int i = 0; i < ds->nbufs; i++)
				if (ds->bufs[i].id == oid) {
					pool = ds->bufs[i].pool;
					ds->bufs[i] = ds->bufs[--ds->nbufs];
					break;
				}
			if (pool)
				pool_gc(ds, pool);
			for (int i = 0; i < ds->ndmbs; i++)
				if (ds->dmbs[i].id == oid) {
					for (int j = 0; j < ds->dmbs[i].b.nplanes; j++)
						if (ds->dmbs[i].b.fds[j] >= 0)
							close(ds->dmbs[i].b.fds[j]);
					ds->dmbs[i] = ds->dmbs[--ds->ndmbs];
					break;
				}
		} else if (!strcmp(e->name, "zwp_linux_buffer_params_v1")) {
			dparams_drop(ds, oid);
		} else if (!strcmp(e->name, "wp_viewport")) {
			for (int i = 0; i < ds->nvports; i++)
				if (ds->vports[i].id == oid) {
					ds->vports[i] = ds->vports[--ds->nvports];
					break;
				}
		} else if (!strcmp(e->name, "wl_subsurface")) {
			subsurf_del(ds, oid);
		} else if (!strcmp(e->name, "wl_surface")) {
			subsurf_del_for_surface(ds, oid);
			for (int i = 0; i < ds->nvports; i++)
				if (ds->vports[i].surf == oid) {
					ds->vports[i] = ds->vports[--ds->nvports];
					i--;
				}
			for (int i = 0; i < ds->npend; i++)
				if (ds->pend[i].surf == oid) {
					ds->pend[i] = ds->pend[--ds->npend];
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

int dump_request_fd_order_uncertain(struct dump_state *ds)
{
	return !ds || ds->unknown_request_seen || ds->request_fd_missing ||
		ds->pb[DUMP_REQ].broken || ds->pb[DUMP_REQ].len || ds->pb[DUMP_REQ].nfds;
}

int dump_is_registry(struct dump_state *ds, uint32_t id)
{
	struct objent *e = ds ? obj_find(ds, id) : NULL;
	return e && !strcmp(e->name, "wl_registry");
}

int dump_globals_info(struct dump_state *ds, struct dump_globals *g)
{
	if (!ds || !g) return 0;
	memset(g, 0, sizeof(*g));
	g->shm_name = ds->shm_global_name;
	g->shm_version = ds->shm_global_version;
	struct objent *registry = obj_find(ds, ds->registry_for_subcompositor);
	if (registry && !strcmp(registry->name, "wl_registry")) {
		g->registry = registry->id;
		g->subcompositor_name = ds->subcompositor_name;
		g->subcompositor_version = ds->subcompositor_version;
	}
	for (int i = ds->nobj - 1; i >= 0; i--) {
		struct objent *e = &ds->objs[i];
		if (!g->compositor && !strcmp(e->name, "wl_compositor")) g->compositor = e->id;
		if (!g->shm && !strcmp(e->name, "wl_shm")) g->shm = e->id;
	}
	return g->registry && g->compositor && g->shm && g->subcompositor_name;
}

static int popup_belongs_to(struct dump_state *ds, int idx,
			    uint32_t root_surface, int is_latest)
{
	uint32_t cur = ds->popups[idx].parent;
	for (int hops = 0; hops < 8; hops++) {
		if (!cur)
			return is_latest;
		if (cur == root_surface)
			return 1;
		uint32_t next = 0;
		for (int j = 0; j < ds->npopups; j++)
			if (ds->popups[j].surface == cur) {
				next = ds->popups[j].parent;
				break;
			}
		if (!next)
			return 0;
		cur = next;
	}
	return 0;
}

static void fill_target_base(struct dump_state *ds, struct dump_target *t)
{
	memset(t, 0, sizeof(*t));
	uint64_t pgen[DUMP_MAX_SEAT_DEVS] = { 0 };
	uint64_t kgen[DUMP_MAX_SEAT_DEVS] = { 0 };
	for (int i = 0; i < ds->nobj; i++) {
		const struct objent *e = &ds->objs[i];
		if (!e->name)
			continue;
		if (!strcmp(e->name, "wl_pointer") &&
		    t->npointers < DUMP_MAX_SEAT_DEVS) {
			uint32_t ver = e->version ? e->version : ds->seat_version;
			int pos = t->npointers++;
			while (pos > 0 && pgen[pos - 1] > e->gen) {
				t->pointers[pos] = t->pointers[pos - 1];
				t->pointer_versions[pos] = t->pointer_versions[pos - 1];
				pgen[pos] = pgen[pos - 1];
				pos--;
			}
			t->pointers[pos] = e->id;
			t->pointer_versions[pos] = ver;
			pgen[pos] = e->gen;
		} else if (!strcmp(e->name, "wl_keyboard") &&
			   t->nkeyboards < DUMP_MAX_SEAT_DEVS) {
			int pos = t->nkeyboards++;
			while (pos > 0 && kgen[pos - 1] > e->gen) {
				t->keyboards[pos] = t->keyboards[pos - 1];
				kgen[pos] = kgen[pos - 1];
				pos--;
			}
			t->keyboards[pos] = e->id;
			kgen[pos] = e->gen;
		}
	}
	t->pointer = t->npointers ? t->pointers[t->npointers - 1] : 0;
	t->keyboard = t->nkeyboards ? t->keyboards[t->nkeyboards - 1] : 0;
	t->seat_version = t->npointers ? t->pointer_versions[t->npointers - 1]
				       : ds->seat_version;
	t->real_serial = ds->last_press_serial;
	t->nkeymap = ds->nkm;
}

static struct objent *obj_find_xdg_surface(struct dump_state *ds, uint32_t surf);
static int surface_logical_size(struct dump_state *ds, uint32_t surf,
				int *ow, int *oh);

static void fill_target_toplevel(struct dump_state *ds, struct objent *e,
				 int is_latest, struct dump_target *t)
{
	fill_target_base(ds, t);
	t->surface = e->aux;
	struct objent *se = obj_find(ds, e->aux);
	if (se)
		t->shotbuf = se->aux2;
	struct objent *xs = obj_find_xdg_surface(ds, e->aux);
	if (xs && xs->client_set_geom) {
		t->has_geom = 1;
		t->geom_x = xs->geom_x;
		t->geom_y = xs->geom_y;
		t->geom_w = xs->geom_w;
		t->geom_h = xs->geom_h;
	} else {
		int lw = 0, lh = 0;
		if (surface_logical_size(ds, e->aux, &lw, &lh)) {
			t->geom_x = 0;
			t->geom_y = 0;
			t->geom_w = lw;
			t->geom_h = lh;
		}
	}
	if (e->app_id)
		snprintf(t->app_id, sizeof(t->app_id), "%s", e->app_id);
	if (e->title)
		snprintf(t->title, sizeof(t->title), "%s", e->title);
	for (int i = 0; i < ds->npopups && t->npopups < 8; i++) {
		if (!popup_belongs_to(ds, i, t->surface, is_latest))
			continue;
		struct dump_popup *dp = &t->popups[t->npopups++];
		dp->surface = ds->popups[i].surface;
		dp->parent = ds->popups[i].parent;
		dp->x = ds->popups[i].x;
		dp->y = ds->popups[i].y;
		dp->w = ds->popups[i].w;
		dp->h = ds->popups[i].h;
	}
}

int dump_target_info(struct dump_state *ds, struct dump_target *t)
{
	fill_target_base(ds, t);
	for (int i = ds->nobj - 1; i >= 0; i--) {
		struct objent *e = &ds->objs[i];
		if (!strcmp(e->name, "xdg_toplevel") && e->aux) {
			fill_target_toplevel(ds, e, 1, t);
			return 1;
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
	return 0;
}

int dump_target_list(struct dump_state *ds, struct dump_target *out, int max)
{
	if (!ds || !out || max <= 0)
		return 0;
	int latest = -1;
	for (int i = ds->nobj - 1; i >= 0; i--)
		if (!strcmp(ds->objs[i].name, "xdg_toplevel") &&
		    ds->objs[i].aux) {
			latest = i;
			break;
		}
	int n = 0;
	for (int i = 0; i < ds->nobj && n < max; i++) {
		struct objent *e = &ds->objs[i];
		if (!strcmp(e->name, "xdg_toplevel") && e->aux)
			fill_target_toplevel(ds, e, i == latest, &out[n++]);
	}
	return n;
}

int dump_target_by_surface(struct dump_state *ds, uint32_t surface,
			   struct dump_target *t)
{
	if (!ds || !surface || !t)
		return 0;
	int latest = -1;
	for (int i = ds->nobj - 1; i >= 0; i--)
		if (!strcmp(ds->objs[i].name, "xdg_toplevel") &&
		    ds->objs[i].aux) {
			latest = i;
			break;
		}
	for (int i = ds->nobj - 1; i >= 0; i--) {
		struct objent *e = &ds->objs[i];
		if (!strcmp(e->name, "xdg_toplevel") && e->aux == surface) {
			fill_target_toplevel(ds, e, i == latest, t);
			return 1;
		}
	}
	return 0;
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

/* Bilinear rescale of RGBA rows. src points at the first pixel of the
 * (already cropped) source, sstride is the source row stride in px.
 * 16.16 fixed point; dst pixel centers map into src. */
static void rgba_rescale(const uint8_t *src, int sstride, int sw, int sh,
			 uint8_t *dst, int dw, int dh)
{
	if (sw == dw && sh == dh) {
		for (int y = 0; y < dh; y++)
			memcpy(dst + (size_t)y * dw * 4,
			       src + (size_t)y * sstride * 4,
			       (size_t)dw * 4);
		return;
	}
	for (int y = 0; y < dh; y++) {
		int64_t fy = ((int64_t)(y * 2 + 1) * sh * 32768) / dh - 32768;
		if (fy < 0)
			fy = 0;
		int y0 = (int)(fy >> 16);
		int fyf = (int)(fy & 0xffff);
		if (y0 >= sh - 1)
			y0 = sh - 1 < 0 ? 0 : sh - 1, fyf = 0;
		int y1 = y0 + 1 < sh ? y0 + 1 : y0;
		for (int x = 0; x < dw; x++) {
			int64_t fx =
				((int64_t)(x * 2 + 1) * sw * 32768) / dw - 32768;
			if (fx < 0)
				fx = 0;
			int x0 = (int)(fx >> 16);
			int fxf = (int)(fx & 0xffff);
			if (x0 >= sw - 1)
				x0 = sw - 1 < 0 ? 0 : sw - 1, fxf = 0;
			int x1 = x0 + 1 < sw ? x0 + 1 : x0;
			const uint8_t *p00 = src + ((size_t)y0 * sstride + x0) * 4;
			const uint8_t *p01 = src + ((size_t)y0 * sstride + x1) * 4;
			const uint8_t *p10 = src + ((size_t)y1 * sstride + x0) * 4;
			const uint8_t *p11 = src + ((size_t)y1 * sstride + x1) * 4;
			for (int c = 0; c < 4; c++) {
				int64_t top = p00[c] * (65536 - fxf) +
					      p01[c] * fxf;
				int64_t bot = p10[c] * (65536 - fxf) +
					      p11[c] * fxf;
				dst[((size_t)y * dw + x) * 4 + c] =
					(uint8_t)((top * (65536 - fyf) +
						   bot * fyf) >> 32);
			}
		}
	}
}

/* Premultiplied Porter-Duff SRC_OVER blend of src onto dst at (ox, oy). */
static void rgba_blend_over(uint8_t *dst, int dw, int dh,
			    const uint8_t *src, int sw, int sh,
			    int ox, int oy)
{
	int x0 = ox < 0 ? -ox : 0;
	int y0 = oy < 0 ? -oy : 0;
	int x1 = ox + sw > dw ? dw - ox : sw;
	int y1 = oy + sh > dh ? dh - oy : sh;
	if (x0 >= x1 || y0 >= y1)
		return;
	for (int sy = y0; sy < y1; sy++) {
		const uint8_t *srow = src + ((size_t)sy * sw + x0) * 4;
		uint8_t *drow = dst + ((size_t)(oy + sy) * dw + (ox + x0)) * 4;
		int count = x1 - x0;
		for (int i = 0; i < count; i++) {
			const uint8_t *s = srow + (size_t)i * 4;
			uint8_t *d = drow + (size_t)i * 4;
			uint8_t sa = s[3];
			if (sa == 0)
				continue;
			if (sa == 255) {
				d[0] = s[0];
				d[1] = s[1];
				d[2] = s[2];
				d[3] = 255;
				continue;
			}
			int inv = 255 - sa;
			for (int c = 0; c < 4; c++) {
				int v = s[c] + (d[c] * inv + 127) / 255;
				d[c] = (uint8_t)(v > 255 ? 255 : v);
			}
		}
	}
}

/* Compute viewport crop and logical output dimensions for a surface buffer. */
static int shot_surface_dims(struct dump_state *ds, struct objent *se,
			     uint32_t surf, int bw, int bh,
			     int *cx_out, int *cy_out, int *cw_out, int *ch_out,
			     int *ow_out, int *oh_out)
{
	uint32_t scale = se->aux3 ? se->aux3 : 1;
	int cx = 0, cy = 0, cw = bw, ch = bh;
	const struct vport *v = NULL;
	for (int i = 0; i < ds->nvports; i++)
		if (ds->vports[i].surf == surf)
			v = &ds->vports[i];
	if (v && v->has_src && v->sw > 0 && v->sh > 0) {
		cx = v->sx;
		cy = v->sy;
		cw = v->sw;
		ch = v->sh;
	}
	if (cx < 0)
		cx = 0;
	if (cy < 0)
		cy = 0;
	if (cx > bw)
		cx = bw;
	if (cy > bh)
		cy = bh;
	if (cx + cw > bw)
		cw = bw - cx;
	if (cy + ch > bh)
		ch = bh - cy;
	if (cw < 1 || ch < 1) {
		errno = EINVAL;
		return -1;
	}
	int ow = cw / (int)scale, oh = ch / (int)scale;
	if (v && v->has_dst && v->dw > 0 && v->dh > 0) {
		ow = v->dw;
		oh = v->dh;
	}
	if (ow < 1)
		ow = 1;
	if (oh < 1)
		oh = 1;
	if (cx_out) *cx_out = cx;
	if (cy_out) *cy_out = cy;
	if (cw_out) *cw_out = cw;
	if (ch_out) *ch_out = ch;
	if (ow_out) *ow_out = ow;
	if (oh_out) *oh_out = oh;
	return 0;
}

/* Read one surface's committed buffer into a newly allocated premultiplied
 * RGBA image rescaled to that surface's logical size.
 * Returns 0 on success, 1 if the surface has no committed buffer, or -1 on
 * error (with errno set). */
static int shot_read_surface_rgba(struct dump_state *ds, uint32_t surf,
				  uint8_t **out_rgba, int *out_w, int *out_h)
{
	struct objent *se = surf ? obj_find(ds, surf) : NULL;
	if (!se || !se->aux2)
		return 1;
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
	uint8_t *raw = NULL;
	int bw = 0, bh = 0;
	if (!b) {
		/* GPU-rendered clients attach zwp_linux_dmabuf_v1
		 * buffers instead. Readable via libgbm (or plain
		 * mmap when the modifier is LINEAR). */
		int found = 0;
		for (int i = 0; i < ds->ndmbs; i++)
			if (ds->dmbs[i].id == se->aux2) {
				found = 1;
				bw = (int)ds->dmbs[i].b.w;
				bh = (int)ds->dmbs[i].b.h;
				if (bw < 1 || bh < 1) {
					errno = EINVAL;
					return -1;
				}
				raw = malloc((size_t)bw * bh * 4);
				if (!raw)
					return -1;
				if (dmbuf_read_rgba(&ds->dmbs[i].b, raw)) {
					free(raw);
					errno = EINVAL;
					return -1;
				}
				break;
			}
		if (!found) {
			errno = EINVAL; /* not shm-backed, or unsupported format */
			return -1;
		}
	} else {
		if (!pl || (b->fmt != 0 && b->fmt != 1) || !b->w || !b->h ||
		    (uint64_t)b->off + (uint64_t)b->stride * (b->h - 1) +
		    (uint64_t)b->w * 4 > pl->size) {
			errno = EINVAL;
			return -1;
		}
		bw = (int)b->w;
		bh = (int)b->h;
		uint8_t *m = mmap(NULL, pl->size, PROT_READ, MAP_SHARED,
				  pl->fd, 0);
		if (m == MAP_FAILED)
			return -1;
		raw = malloc((size_t)bw * bh * 4);
		if (!raw) {
			int e = errno;
			munmap(m, pl->size);
			errno = e;
			return -1;
		}
		int opaque = b->fmt == 1;
		for (uint32_t y = 0; y < b->h; y++) {
			const uint8_t *row = m + b->off + (size_t)y * b->stride;
			for (uint32_t x = 0; x < b->w; x++) {
				uint32_t px = le32(row + x * 4);
				size_t idx = ((size_t)y * b->w + x) * 4;
				raw[idx + 0] = (uint8_t)(px >> 16);
				raw[idx + 1] = (uint8_t)(px >> 8);
				raw[idx + 2] = (uint8_t)(px >> 0);
				raw[idx + 3] = opaque ? 255 : (uint8_t)(px >> 24);
			}
		}
		munmap(m, pl->size);
	}
	int cx, cy, cw, ch, ow, oh;
	if (shot_surface_dims(ds, se, surf, bw, bh,
			      &cx, &cy, &cw, &ch, &ow, &oh)) {
		free(raw);
		return -1;
	}
	uint8_t *scaled = malloc((size_t)ow * oh * 4);
	if (!scaled) {
		free(raw);
		return -1;
	}
	rgba_rescale(raw + ((size_t)cy * bw + cx) * 4, bw, cw, ch,
		     scaled, ow, oh);
	free(raw);
	*out_rgba = scaled;
	*out_w = ow;
	*out_h = oh;
	return 0;
}

static void shot_subsurface_bounds(struct dump_state *ds, uint32_t surf,
				   int ox, int oy, int depth,
				   int *max_w, int *max_h)
{
	if (depth > 16)
		return;
	struct objent *se = surf ? obj_find(ds, surf) : NULL;
	if (se && se->aux2) {
		int bw = 0, bh = 0;
		if (buffer_dims(ds, se->aux2, &bw, &bh) && bw > 0 && bh > 0) {
			int ow = 0, oh = 0;
			if (!shot_surface_dims(ds, se, surf, bw, bh,
					       NULL, NULL, NULL, NULL,
					       &ow, &oh)) {
				if (ox + ow > *max_w)
					*max_w = ox + ow;
				if (oy + oh > *max_h)
					*max_h = oy + oh;
			}
		}
	}
	for (int i = 0; i < ds->nsub; i++)
		if (ds->subs[i].parent == surf)
			shot_subsurface_bounds(ds, ds->subs[i].surface,
					       ox + ds->subs[i].x,
					       oy + ds->subs[i].y,
					       depth + 1, max_w, max_h);
}

static void shot_composite_children(struct dump_state *ds, uint32_t parent,
				    int ox, int oy, int below, int depth,
				    uint8_t *canvas, int cw, int ch, int *drawn);

static void shot_composite_sub(struct dump_state *ds, uint32_t surf,
			       int ox, int oy, int depth,
			       uint8_t *canvas, int cw, int ch, int *drawn)
{
	if (depth > 16)
		return;
	shot_composite_children(ds, surf, ox, oy, 1, depth + 1,
				canvas, cw, ch, drawn);
	uint8_t *rgba = NULL;
	int sw = 0, sh = 0;
	if (shot_read_surface_rgba(ds, surf, &rgba, &sw, &sh) == 0) {
		rgba_blend_over(canvas, cw, ch, rgba, sw, sh, ox, oy);
		free(rgba);
		(*drawn)++;
	}
	shot_composite_children(ds, surf, ox, oy, 0, depth + 1,
				canvas, cw, ch, drawn);
}

static void shot_composite_children(struct dump_state *ds, uint32_t parent,
				    int ox, int oy, int below, int depth,
				    uint8_t *canvas, int cw, int ch, int *drawn)
{
	if (depth > 16)
		return;
	for (int i = 0; i < ds->nsub; i++)
		if (ds->subs[i].parent == parent &&
		    ds->subs[i].below == below)
			shot_composite_sub(ds, ds->subs[i].surface,
					   ox + ds->subs[i].x,
					   oy + ds->subs[i].y,
					   depth, canvas, cw, ch, drawn);
}

static int shot_write_rgb_file(const char *path, const uint8_t *rgb,
			       int ow, int oh)
{
	size_t plen = strlen(path);
	if (plen >= 4 && !strcmp(path + plen - 4, ".ppm")) {
		FILE *f = fopen(path, "wb");
		if (!f)
			return -1;
		fprintf(f, "P6\n%d %d\n255\n", ow, oh);
		fwrite(rgb, 3, (size_t)ow * oh, f);
		return ferror(f) | (fclose(f) != 0) ? -1 : 0;
	}
	return shot_write_png(path, rgb, ow, oh, (uint32_t)ow * 3);
}

int dump_shot_surface(struct dump_state *ds, uint32_t surf,
		      const char *path, int *w, int *h)
{
	struct objent *se = surf ? obj_find(ds, surf) : NULL;
	if (!se) {
		errno = ENODEV;
		return -1;
	}
	uint8_t *root_rgba = NULL;
	int cw = 0, ch = 0;
	int root_rc = shot_read_surface_rgba(ds, surf, &root_rgba, &cw, &ch);
	if (root_rc < 0)
		return -1;
	if (root_rc > 0) {
		/* Root surface has no buffer of its own; size canvas from
		 * committed descendant subsurfaces if any exist. */
		shot_subsurface_bounds(ds, surf, 0, 0, 0, &cw, &ch);
		if (cw < 1 || ch < 1) {
			errno = ENODEV;
			return -1;
		}
	}
	uint8_t *canvas = calloc((size_t)cw * ch * 4, 1);
	if (!canvas) {
		free(root_rgba);
		return -1;
	}
	int drawn = 0;
	shot_composite_children(ds, surf, 0, 0, 1, 1, canvas, cw, ch, &drawn);
	if (root_rgba) {
		rgba_blend_over(canvas, cw, ch, root_rgba, cw, ch, 0, 0);
		free(root_rgba);
		drawn++;
	}
	shot_composite_children(ds, surf, 0, 0, 0, 1, canvas, cw, ch, &drawn);
	if (!drawn) {
		free(canvas);
		errno = EINVAL;
		return -1;
	}
	uint8_t *rgb = malloc((size_t)cw * ch * 3);
	if (!rgb) {
		free(canvas);
		return -1;
	}
	size_t npix = (size_t)cw * ch;
	for (size_t i = 0; i < npix; i++) {
		rgb[i * 3 + 0] = canvas[i * 4 + 0];
		rgb[i * 3 + 1] = canvas[i * 4 + 1];
		rgb[i * 3 + 2] = canvas[i * 4 + 2];
	}
	free(canvas);
	int rc = shot_write_rgb_file(path, rgb, cw, ch);
	free(rgb);
	if (!rc && w && h) {
		*w = cw;
		*h = ch;
	}
	return rc;
}

int dump_shot(struct dump_state *ds, const char *path, int *w, int *h)
{
	uint32_t surf = 0;
	for (int i = ds->nobj - 1; i >= 0; i--)
		if (!strcmp(ds->objs[i].name, "xdg_toplevel") &&
		    ds->objs[i].aux) {
			surf = ds->objs[i].aux;
			break;
		}
	return dump_shot_surface(ds, surf, path, w, h);
}

/* Requests whose serial argument the compositor validates. off =
 * byte offset of the serial within the message body. kind: 0 = needs
 * the last press serial (grabs/moves/drags), 1 = wants the pointer
 * enter serial. soft: failure is non-fatal, keep the request when no
 * usable serial is known; !soft: drop it (a rejected grab kills its
 * popup; a dropped one still maps, non-grabbing). drop_forged: drop
 * outright when triggered by injected input, because patching to an
 * earlier real serial while unfocused causes compositors like niri to
 * reject the grab and immediately dismiss the popup with popup_done. */
struct serfix {
	const char *iface, *method;
	uint8_t off;
	uint8_t kind;
	uint8_t soft;
	uint8_t drop_forged;
};
static const struct serfix serfixes[] = {
	{ "xdg_popup", "grab", 4, 0, 0, 1 },
	{ "xdg_toplevel", "show_window_menu", 4, 0, 0, 0 },
	{ "xdg_toplevel", "move", 4, 0, 0, 0 },
	{ "xdg_toplevel", "resize", 4, 0, 0, 0 },
	{ "zxdg_popup_v6", "grab", 4, 0, 0, 1 },
	{ "zxdg_toplevel_v6", "show_window_menu", 4, 0, 0, 0 },
	{ "zxdg_toplevel_v6", "move", 4, 0, 0, 0 },
	{ "zxdg_toplevel_v6", "resize", 4, 0, 0, 0 },
	{ "wl_shell_surface", "move", 4, 0, 0, 0 },
	{ "wl_shell_surface", "resize", 4, 0, 0, 0 },
	{ "wl_shell_surface", "set_popup", 4, 0, 0, 0 },
	{ "wl_data_device", "start_drag", 12, 0, 0, 0 },
	{ "wl_pointer", "set_cursor", 0, 1, 1, 0 },
	{ "wl_data_device", "set_selection", 4, 0, 1, 0 },
	{ "zwp_primary_selection_device_v1", "set_selection", 4, 0, 1, 0 },
	{ "gtk_primary_selection_device", "set_selection", 4, 0, 1, 0 },
	{ "xdg_activation_token_v1", "set_serial", 0, 0, 1, 0 },
};

static int is_forged_serial(const struct dump_state *ds, uint32_t ser)
{
	if (!ser)
		return 0;
	for (int i = 0; i < 32; i++)
		if (ds->forged_serials[i] == ser)
			return 1;
	return 0;
}

/* returns 0 keep, 1 patch serial to *ser at *off, -1 drop */
static int req_action(struct dump_state *ds, struct objent *e,
		      const struct method *m, const uint8_t *b, uint32_t blen,
		      uint8_t *off, uint32_t *ser)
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
			uint32_t req_ser = le32(b + serfixes[i].off);
			if (serfixes[i].drop_forged &&
			    (ds->last_input_was_forged ||
			     is_forged_serial(ds, req_ser)))
				return -1;
			if (s) {
				*off = serfixes[i].off;
				*ser = s;
				return 1;
			}
			return serfixes[i].soft ? 0 : -1;
		}
	return 0;
}

/* A proxy commit is safe only when no client state is waiting on it. */
static void dirty_surface(struct dump_state *ds, uint32_t surface)
{
	for (int depth = 0; surface && depth <= ds->nobj; depth++) {
		struct objent *e = obj_find(ds, surface);
		if (!e || strcmp(e->name, "wl_surface")) return;
		e->surface_clean = 0;
		uint32_t parent = 0;
		for (int i = 0; i < ds->nobj; i++) {
			struct objent *sub = &ds->objs[i];
			if (!strcmp(sub->name, "wl_subsurface") && sub->aux == surface) {
				parent = sub->aux2;
				break;
			}
		}
		surface = parent;
	}
}

static void track_surface_pending(struct dump_state *ds, uint32_t obj, uint16_t op,
				  const uint8_t *args, uint32_t size)
{
	struct objent *e = obj_find(ds, obj);
	if (e && !strcmp(e->name, "wl_surface")) {
		dirty_surface(ds, obj);
		if (op == 6) e->surface_clean = 1;
		return;
	}
	if (e && (!strcmp(e->name, "xdg_surface") ||
		  !strcmp(e->name, "xdg_toplevel") || !strcmp(e->name, "xdg_popup"))) {
		dirty_surface(ds, e->aux);
		return;
	}
	if (e && !strcmp(e->name, "wl_subsurface")) {
		dirty_surface(ds, e->aux2);
		return;
	}
	if (e && !strcmp(e->name, "wl_subcompositor")) {
		if (op == 1 && size >= 12) dirty_surface(ds, le32(args + 8));
		return;
	}
	if (e && (!strcmp(e->name, "wl_display") || !strcmp(e->name, "wl_registry") ||
		  !strcmp(e->name, "wl_compositor") || !strcmp(e->name, "wl_region") ||
		  !strcmp(e->name, "wl_shm") || !strcmp(e->name, "wl_shm_pool") ||
		  !strcmp(e->name, "wl_buffer") || !strcmp(e->name, "wl_seat") ||
		  !strcmp(e->name, "wl_pointer") || !strcmp(e->name, "wl_keyboard") ||
		  !strcmp(e->name, "xdg_wm_base") || !strcmp(e->name, "xdg_positioner")))
		return;
	/* Unknown extensions may stage state on a surface: do not guess. */
	for (int i = 0; i < ds->nobj; i++)
		if (!strcmp(ds->objs[i].name, "wl_surface"))
			ds->objs[i].surface_clean = 0;
}

static struct objent *obj_find_xdg_surface(struct dump_state *ds, uint32_t surf)
{
	if (!ds || !surf)
		return NULL;
	for (int i = ds->nobj - 1; i >= 0; i--)
		if (!strcmp(ds->objs[i].name, "xdg_surface") &&
		    ds->objs[i].aux == surf)
			return &ds->objs[i];
	return NULL;
}

static int surface_logical_size(struct dump_state *ds, uint32_t surf,
				int *ow, int *oh)
{
	struct objent *se = ds ? obj_find(ds, surf) : NULL;
	if (!se || strcmp(se->name, "wl_surface") || !se->aux2)
		return 0;
	const struct vport *v = NULL;
	for (int i = 0; i < ds->nvports; i++)
		if (ds->vports[i].surf == surf)
			v = &ds->vports[i];
	if (v && v->has_dst && v->dw > 0 && v->dh > 0) {
		*ow = v->dw;
		*oh = v->dh;
		return 1;
	}
	if (v && v->has_src && v->sw > 0 && v->sh > 0) {
		*ow = v->sw;
		*oh = v->sh;
		return 1;
	}
	int bw = se->buf_w, bh = se->buf_h;
	if ((bw <= 0 || bh <= 0) && !buffer_dims(ds, se->aux2, &bw, &bh))
		return 0;
	if (bw <= 0 || bh <= 0)
		return 0;
	if (se->buf_transform & 1u) {
		int tmp = bw;
		bw = bh;
		bh = tmp;
	}
	int scale = se->aux3 ? (int)se->aux3 : 1;
	int w = bw / scale, h = bh / scale;
	if (w < 1 || h < 1)
		return 0;
	*ow = w;
	*oh = h;
	return 1;
}

static int build_proxy_geom_msg(struct dump_state *ds, uint32_t surf,
				uint32_t msg[6], int update_cached)
{
	struct objent *xs = obj_find_xdg_surface(ds, surf);
	if (!xs || xs->client_set_geom || !xs->proxy_geom_managed)
		return 0;
	int w = 0, h = 0;
	if (!surface_logical_size(ds, surf, &w, &h))
		return 0;
	if (w == xs->proxy_geom_w && h == xs->proxy_geom_h)
		return 0;
	msg[0] = xs->id;
	msg[1] = (24u << 16) | 3u; /* xdg_surface.set_window_geometry */
	msg[2] = 0;
	msg[3] = 0;
	msg[4] = (uint32_t)w;
	msg[5] = (uint32_t)h;
	if (update_cached) {
		xs->proxy_geom_w = w;
		xs->proxy_geom_h = h;
	}
	return 1;
}

void dump_surface_manage_window_geometry(struct dump_state *ds, uint32_t surface)
{
	struct objent *xs = obj_find_xdg_surface(ds, surface);
	if (xs && !xs->client_set_geom)
		xs->proxy_geom_managed = 1;
}

int dump_surface_needs_window_geometry(struct dump_state *ds, uint32_t surface)
{
	struct objent *xs = obj_find_xdg_surface(ds, surface);
	if (!xs || xs->client_set_geom || xs->proxy_geom_w > 0)
		return 0;
	int w = 0, h = 0;
	return surface_logical_size(ds, surface, &w, &h);
}

int dump_surface_prepare_window_geometry(struct dump_state *ds, uint32_t surface,
					 uint32_t msg[6], int *w, int *h)
{
	dump_surface_manage_window_geometry(ds, surface);
	if (!build_proxy_geom_msg(ds, surface, msg, 0))
		return 0;
	if (w) *w = (int)msg[4];
	if (h) *h = (int)msg[5];
	return 1;
}

void dump_surface_commit_window_geometry(struct dump_state *ds, uint32_t surface,
					 int w, int h)
{
	struct objent *xs = obj_find_xdg_surface(ds, surface);
	if (xs && !xs->client_set_geom && xs->proxy_geom_managed) {
		xs->proxy_geom_w = w;
		xs->proxy_geom_h = h;
	}
}

struct outbuf {
	uint8_t *data;
	size_t len, cap;
	int dynamic;
};

static int outbuf_reserve(struct outbuf *ob, size_t need)
{
	if (!ob)
		return 1;
	if (need <= ob->cap - ob->len)
		return 1;
	if (!ob->dynamic)
		return 0;
	size_t next = (ob->cap + need) * 2 + 256;
	ob->data = xrealloc(ob->data, next);
	ob->cap = next;
	return 1;
}

static void outbuf_append(struct outbuf *ob, const void *src, size_t len)
{
	if (!ob || !len)
		return;
	outbuf_reserve(ob, len);
	memcpy(ob->data + ob->len, src, len);
	ob->len += len;
}

/* Shared message-boundary walk over pb->data. Each complete message
 * goes to dump_message. `filter` enables REQ splicing: serial
 * arguments are rewritten to the last real input serial, and
 * no-serial grabs are dropped. Kept messages are emitted to `ob`
 * when non-NULL (with synthetic xdg_surface.set_window_geometry
 * inserted ahead of wl_surface.commit for proxy-managed surfaces).
 * Consumed bytes leave pb->data. */
static size_t walk(struct dump_state *ds, int dir, struct outbuf *ob, int filter)
{
	struct pbuf *pb = &ds->pb[dir];
	size_t off = 0;

	if (pb->broken) {
		size_t n = pb->len;
		if (ob) { /* fail open: emit as much as fits */
			if (!ob->dynamic && n > ob->cap - ob->len)
				n = ob->cap - ob->len;
			outbuf_append(ob, pb->data, n);
		}
		pb->len -= n;
		memmove(pb->data, pb->data + n, pb->len);
		return ob ? ob->len : 0;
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
			if (ob && ob->dynamic && pb->len > off) {
				outbuf_append(ob, pb->data + off, pb->len - off);
				off = pb->len;
			}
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
			act = req_action(ds, e, m, pb->data + off + 8, sz - 8,
					 &poff, &pser);
			if (act == -1)
				ds->mark_drop = 1;
		}
		size_t need = sz;
		if (ob && dir == DUMP_REQ && act >= 0 && op == 6 &&
		    dump_surface_exists(ds, obj))
			need += 24;
		if (ob && act >= 0 && !outbuf_reserve(ob, need))
			break; /* no room; leave for flush */
		if (dir == DUMP_REQ && act >= 0)
			track_surface_pending(ds, obj, op, pb->data + off + 8, sz - 8);
		dump_message(ds, dir, obj, op, pb->data + off + 8, sz - 8);
		if (ob && act >= 0) {
			if (dir == DUMP_REQ && op == 6 &&
			    dump_surface_exists(ds, obj)) {
				uint32_t geom[6];
				if (build_proxy_geom_msg(ds, obj, geom, 1))
					outbuf_append(ob, geom, sizeof(geom));
			}
			size_t msg_off = ob->len;
			outbuf_append(ob, pb->data + off, sz);
			if (act == 1)
				memcpy(ob->data + msg_off + 8 + poff, &pser, 4);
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
	return ob ? ob->len : 0;
}

static void pbuf_append(struct pbuf *pb, const uint8_t *data, size_t len,
			const int *fds, int nfds)
{
	if (len) {
		if (pb->len + len > pb->cap) {
			pb->cap = (pb->cap + len) * 2 + 4096;
			pb->data = xrealloc(pb->data, pb->cap);
		}
		memcpy(pb->data + pb->len, data, len);
		pb->len += len;
	}
	if (nfds) {
		if (nfds > pb->fdcap - pb->nfds) {
			pb->fdcap = (pb->fdcap + nfds) * 2 + 16;
			pb->fds = xrealloc(pb->fds, pb->fdcap * sizeof(int));
		}
		memcpy(pb->fds + pb->nfds, fds, nfds * sizeof(int));
		pb->nfds += nfds;
	}
}

size_t dump_splice_req(struct dump_state *ds, uint8_t *data, size_t len)
{
	pbuf_append(&ds->pb[DUMP_REQ], data, len, NULL, 0);
	struct outbuf ob = { .data = data, .cap = len, .dynamic = 0 };
	return walk(ds, DUMP_REQ, &ob, 1);
}

size_t dump_splice_flush(struct dump_state *ds, uint8_t *out, size_t cap)
{
	struct outbuf ob = { .data = out, .cap = cap, .dynamic = 0 };
	return walk(ds, DUMP_REQ, &ob, 1);
}

int dump_process_req(struct dump_state *ds, const uint8_t *data, size_t len,
		     const int *fds, int nfds, int filter_serials,
		     uint8_t **out, size_t *outlen)
{
	pbuf_append(&ds->pb[DUMP_REQ], data, len, fds, nfds);
	struct outbuf ob = { .dynamic = 1 };
	walk(ds, DUMP_REQ, &ob, filter_serials);
	*out = ob.len ? ob.data : (free(ob.data), NULL);
	*outlen = ob.len;
	return 0;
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
	pbuf_append(pb, data, len, fds, nfds);

	if (pb->broken) {
		pb->len = 0;
		pb->nfds = 0;
		pb->nused = 0;
		return;
	}

	walk(ds, dir, NULL, 0);
}

int dump_surface_exists(struct dump_state *ds, uint32_t surface)
{
	struct objent *e = ds ? obj_find(ds, surface) : NULL;
	return e && !strcmp(e->name, "wl_surface");
}

int dump_surface_commit_is_safe(struct dump_state *ds, uint32_t surface)
{
	struct objent *e = ds ? obj_find(ds, surface) : NULL;
	return e && !strcmp(e->name, "wl_surface") && e->surface_clean &&
		!ds->pb[DUMP_REQ].broken && ds->pb[DUMP_REQ].len == 0;
}

uint64_t dump_object_gen(struct dump_state *ds, uint32_t id,
			 const char *iface)
{
	struct objent *e = ds ? obj_find(ds, id) : NULL;
	if (!e || !iface || !e->name || strcmp(e->name, iface))
		return 0;
	return e->gen;
}
