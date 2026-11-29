#include "atspi_client.h"
#include "atspi_bus.h"
#include "atspi_dbus.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_MAX_NODES 1024u
#define DEFAULT_MAX_DEPTH 24u
#define MANAGES_DESCENDANTS_CAP 64u

struct atspi_client {
	const char *backend;
	struct atspi_dbus_conn *dbus;
	char *bus_addr;
	struct atspi_node *last_tree;
};

static char *dup_str(const char *s)
{
	size_t n;
	char *out;

	if (s == NULL)
		return NULL;
	n = strlen(s) + 1u;
	out = malloc(n);
	if (out == NULL)
		return NULL;
	memcpy(out, s, n);
	return out;
}

static int eq_case(const char *a, const char *b)
{
	if (a == NULL || b == NULL)
		return 0;
	while (*a && *b) {
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return 0;
		a++;
		b++;
	}
	return *a == *b;
}

static int contains_case(const char *hay, const char *needle)
{
	size_t hlen, nlen, i, j;

	if (hay == NULL || needle == NULL)
		return 0;
	nlen = strlen(needle);
	if (nlen == 0)
		return 1;
	hlen = strlen(hay);
	if (nlen > hlen)
		return 0;
	for (i = 0; i + nlen <= hlen; i++) {
		for (j = 0; j < nlen; j++) {
			if (tolower((unsigned char)hay[i + j]) !=
			    tolower((unsigned char)needle[j]))
				break;
		}
		if (j == nlen)
			return 1;
	}
	return 0;
}

static void norm_alnum(const char *src, char *dst, size_t cap)
{
	size_t j = 0;

	if (!src || !cap)
		return;
	while (*src && j + 1u < cap) {
		unsigned char c = (unsigned char)*src++;
		if (isalnum(c))
			dst[j++] = (char)tolower(c);
	}
	dst[j] = '\0';
}

static int app_name_score(const char *app_id, const char *candidate)
{
	char a_norm[128], b_norm[128], base_norm[128];
	const char *dot;

	if (app_id == NULL || app_id[0] == '\0' || candidate == NULL || candidate[0] == '\0')
		return 0;
	if (eq_case(app_id, candidate))
		return 300;
	norm_alnum(app_id, a_norm, sizeof(a_norm));
	norm_alnum(candidate, b_norm, sizeof(b_norm));
	if (a_norm[0] != '\0' && strcmp(a_norm, b_norm) == 0)
		return 250;
	dot = strrchr(app_id, '.');
	if (dot != NULL && dot[1] != '\0') {
		norm_alnum(dot + 1, base_norm, sizeof(base_norm));
		if (base_norm[0] != '\0' &&
		    (strcmp(base_norm, b_norm) == 0 || contains_case(candidate, dot + 1)))
			return 200;
	}
	if (contains_case(candidate, app_id) || contains_case(app_id, candidate))
		return 150;
	if (a_norm[0] != '\0' && b_norm[0] != '\0' &&
	    (strstr(b_norm, a_norm) != NULL || strstr(a_norm, b_norm) != NULL))
		return 120;
	return 0;
}

static int is_null_ref(const struct atspi_dbus_ref *ref)
{
	if (ref == NULL || ref->bus_name == NULL || ref->bus_name[0] == '\0' ||
	    ref->path == NULL || ref->path[0] == '\0')
		return 1;
	return strcmp(ref->path, ATSPI_NULL_PATH) == 0;
}

struct atspi_client *atspi_client_connect(const char *bus_addr)
{
	struct atspi_client *client = calloc(1, sizeof(*client));
	char resolved[512];
	const char *target = NULL;
	struct atspi_dbus_conn *conn = NULL;

	if (client == NULL)
		return NULL;
	client->backend = "unavailable";

	if (bus_addr != NULL && bus_addr[0] != '\0') {
		target = bus_addr;
	} else if (atspi_dbus_resolve_a11y_address(resolved, sizeof(resolved), 1500) == ATSPI_OK) {
		target = resolved;
	}

	if (target != NULL && atspi_dbus_connect(target, 3000, &conn) == ATSPI_OK) {
		client->dbus = conn;
		client->bus_addr = dup_str(target);
		client->backend = "dbus";
	}
	return client;
}

struct atspi_client *atspi_client_new(void)
{
	return atspi_client_connect(NULL);
}

void atspi_client_free(struct atspi_client *client)
{
	if (client == NULL)
		return;
	atspi_dbus_close(client->dbus);
	free(client->bus_addr);
	atspi_node_free(client->last_tree);
	free(client);
}

const char *atspi_client_backend(const struct atspi_client *client)
{
	if (client == NULL)
		return "unavailable";
	return client->backend;
}

void atspi_app_list_free(struct atspi_app_list *list)
{
	size_t i;

	if (list == NULL)
		return;
	for (i = 0; i < list->count; i++) {
		free(list->apps[i].bus_name);
		free(list->apps[i].path);
		free(list->apps[i].name);
	}
	free(list->apps);
	list->apps = NULL;
	list->count = 0;
}

atspi_err_t atspi_client_list_apps(struct atspi_client *client, struct atspi_app_list *out_list)
{
	struct atspi_dbus_ref *refs = NULL;
	size_t nrefs = 0, i;
	struct atspi_app_info *apps = NULL;
	size_t count = 0;
	atspi_err_t err;

	if (out_list == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	out_list->apps = NULL;
	out_list->count = 0;
	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;

	err = atspi_dbus_call_get_children(client->dbus, ATSPI_REGISTRY_BUS_NAME,
					   ATSPI_ROOT_PATH, &refs, &nrefs);
	if (err != ATSPI_OK)
		return err;
	if (nrefs == 0)
		return ATSPI_OK;

	apps = calloc(nrefs, sizeof(*apps));
	if (apps == NULL) {
		atspi_dbus_ref_list_free(refs, nrefs);
		return ATSPI_ERR_NOMEM;
	}
	for (i = 0; i < nrefs; i++) {
		uint32_t pid = 0;
		char *name = NULL;
		if (is_null_ref(&refs[i]))
			continue;
		(void)atspi_dbus_call_get_pid(client->dbus, refs[i].bus_name, &pid);
		(void)atspi_dbus_call_get_prop_string(client->dbus, refs[i].bus_name, refs[i].path,
						      ATSPI_IFACE_ACCESSIBLE, "Name", &name);
		apps[count].bus_name = dup_str(refs[i].bus_name);
		apps[count].path = dup_str(refs[i].path);
		apps[count].name = name;
		apps[count].pid = pid;
		if (apps[count].bus_name == NULL || apps[count].path == NULL) {
			atspi_dbus_ref_list_free(refs, nrefs);
			out_list->apps = apps;
			out_list->count = count + 1u;
			atspi_app_list_free(out_list);
			return ATSPI_ERR_NOMEM;
		}
		count++;
	}
	atspi_dbus_ref_list_free(refs, nrefs);
	out_list->apps = apps;
	out_list->count = count;
	return ATSPI_OK;
}

struct visited_entry {
	char *bus_name;
	char *path;
};

struct walk_ctx {
	struct atspi_dbus_conn *dbus;
	size_t max_nodes;
	size_t max_depth;
	int prune_web;
	size_t next_id;
	struct visited_entry *visited;
	size_t nvisited;
	size_t cap_visited;
};

static int ctx_seen(struct walk_ctx *ctx, const char *bus, const char *path)
{
	size_t i;

	for (i = 0; i < ctx->nvisited; i++) {
		if (strcmp(ctx->visited[i].bus_name, bus) == 0 &&
		    strcmp(ctx->visited[i].path, path) == 0)
			return 1;
	}
	return 0;
}

static int ctx_mark(struct walk_ctx *ctx, const char *bus, const char *path)
{
	if (ctx_seen(ctx, bus, path))
		return 0;
	if (ctx->nvisited == ctx->cap_visited) {
		size_t nc = ctx->cap_visited == 0 ? 64u : ctx->cap_visited * 2u;
		struct visited_entry *next = realloc(ctx->visited, nc * sizeof(*next));
		if (next == NULL)
			return -1;
		ctx->visited = next;
		ctx->cap_visited = nc;
	}
	ctx->visited[ctx->nvisited].bus_name = dup_str(bus);
	ctx->visited[ctx->nvisited].path = dup_str(path);
	if (ctx->visited[ctx->nvisited].bus_name == NULL ||
	    ctx->visited[ctx->nvisited].path == NULL) {
		free(ctx->visited[ctx->nvisited].bus_name);
		free(ctx->visited[ctx->nvisited].path);
		return -1;
	}
	ctx->nvisited++;
	return 1;
}

static void ctx_free_visited(struct walk_ctx *ctx)
{
	size_t i;

	for (i = 0; i < ctx->nvisited; i++) {
		free(ctx->visited[i].bus_name);
		free(ctx->visited[i].path);
	}
	free(ctx->visited);
	ctx->visited = NULL;
	ctx->nvisited = 0;
	ctx->cap_visited = 0;
}

static int has_iface(char *const *ifaces, size_t n, const char *target)
{
	size_t i;

	for (i = 0; i < n; i++) {
		if (ifaces[i] != NULL && strcmp(ifaces[i], target) == 0)
			return 1;
	}
	return 0;
}

static int is_clean_action_name(const char *s)
{
	if (s == NULL || s[0] == '\0')
		return 0;
	while (*s) {
		unsigned char c = (unsigned char)*s++;
		if (!(isalnum(c) || c == '_' || c == '-' || c == ' '))
			return 0;
	}
	return 1;
}

static void normalize_action_label(char *s)
{
	size_t i;

	if (s == NULL)
		return;
	for (i = 0; s[i] != '\0'; i++) {
		if (s[i] == ' ')
			s[i] = '-';
		else
			s[i] = (char)tolower((unsigned char)s[i]);
	}
}

static struct atspi_node *walk_node(struct walk_ctx *ctx, const char *bus_name, const char *path,
				    size_t depth)
{
	char idbuf[32];
	char **ifaces = NULL;
	size_t nifaces = 0;
	int have_iface_list = 0;
	int has_comp = 1, has_act = 1, has_val = 0, has_txt = 0;
	char *role_name = NULL;
	uint32_t wire_role = 0;
	atspi_role_t role = ATSPI_ROLE_UNKNOWN;
	struct atspi_node *node = NULL;
	char *name = NULL, *desc = NULL;
	uint64_t state_bits = 0;
	int manages_descendants = 0;

	if (bus_name == NULL || path == NULL || strcmp(path, ATSPI_NULL_PATH) == 0)
		return NULL;
	if (ctx->next_id > ctx->max_nodes || depth > ctx->max_depth)
		return NULL;
	if (ctx_mark(ctx, bus_name, path) != 1)
		return NULL;

	if (atspi_dbus_call_get_interfaces(ctx->dbus, bus_name, path, &ifaces, &nifaces) ==
	    ATSPI_OK) {
		have_iface_list = 1;
		has_comp = has_iface(ifaces, nifaces, ATSPI_IFACE_COMPONENT);
		has_act = has_iface(ifaces, nifaces, ATSPI_IFACE_ACTION);
		has_val = has_iface(ifaces, nifaces, ATSPI_IFACE_VALUE);
		has_txt = has_iface(ifaces, nifaces, ATSPI_IFACE_TEXT);
		atspi_dbus_str_list_free(ifaces, nifaces);
	}

	if (atspi_dbus_call_get_role_name(ctx->dbus, bus_name, path, &role_name) == ATSPI_OK &&
	    role_name != NULL && role_name[0] != '\0') {
		role = atspi_role_from_name(role_name);
	}
	if (role == ATSPI_ROLE_UNKNOWN &&
	    atspi_dbus_call_get_role(ctx->dbus, bus_name, path, &wire_role) == ATSPI_OK) {
		role = atspi_role_from_wire_id(wire_role);
	}

	snprintf(idbuf, sizeof(idbuf), "%zu", ctx->next_id++);
	node = atspi_node_new(idbuf, role);
	if (node == NULL) {
		free(role_name);
		return NULL;
	}
	(void)atspi_node_set_origin(node, bus_name, path);
	if (role_name != NULL) {
		(void)atspi_node_set_role_name(node, role_name);
		free(role_name);
	}

	if (atspi_dbus_call_get_prop_string(ctx->dbus, bus_name, path, ATSPI_IFACE_ACCESSIBLE,
					    "Name", &name) == ATSPI_OK &&
	    name != NULL && name[0] != '\0') {
		(void)atspi_node_set_name(node, name);
	}
	free(name);

	if (atspi_dbus_call_get_prop_string(ctx->dbus, bus_name, path, ATSPI_IFACE_ACCESSIBLE,
					    "Description", &desc) == ATSPI_OK &&
	    desc != NULL && desc[0] != '\0') {
		(void)atspi_node_set_description(node, desc);
	}
	free(desc);

	if (atspi_dbus_call_get_state(ctx->dbus, bus_name, path, &state_bits) == ATSPI_OK) {
		int bit;
		for (bit = 1; bit < ATSPI_STATE_LAST; bit++) {
			if ((state_bits & (1ULL << bit)) != 0ULL) {
				(void)atspi_node_add_state(node, (atspi_state_t)bit);
				if (bit == ATSPI_STATE_MANAGES_DESCENDANTS)
					manages_descendants = 1;
			}
		}
	}

	if (has_comp) {
		struct atspi_rect rect;
		if (atspi_dbus_call_get_extents(ctx->dbus, bus_name, path, ATSPI_COORD_WINDOW,
						&rect) == ATSPI_OK &&
		    rect.width >= 0 && rect.height >= 0 && (rect.width > 0 || rect.height > 0)) {
			atspi_node_set_bounds(node, rect.x, rect.y, rect.width, rect.height);
		}
	}

	if (has_act) {
		char **acts = NULL;
		size_t nacts = 0, i;
		if (atspi_dbus_call_get_actions(ctx->dbus, bus_name, path, &acts, &nacts) ==
		    ATSPI_OK) {
			for (i = 0; i < nacts; i++) {
				char *chosen = acts[i];
				char *machine = NULL;
				if ((!is_clean_action_name(chosen)) && i < 8u &&
				    atspi_dbus_call_get_action_name(ctx->dbus, bus_name, path,
								    (int32_t)i, &machine) ==
					    ATSPI_OK &&
				    machine != NULL && machine[0] != '\0') {
					chosen = machine;
				}
				if (chosen != NULL && chosen[0] != '\0') {
					normalize_action_label(chosen);
					(void)atspi_node_add_action(node, chosen);
				}
				free(machine);
			}
			atspi_dbus_str_list_free(acts, nacts);
		}
	}

	if (has_val) {
		double val = 0.0;
		if (atspi_dbus_call_get_prop_double(ctx->dbus, bus_name, path, ATSPI_IFACE_VALUE,
						    "CurrentValue", &val) == ATSPI_OK) {
			char vbuf[64];
			snprintf(vbuf, sizeof(vbuf), "%.6g", val);
			(void)atspi_node_set_value(node, vbuf);
		}
	} else if (has_txt && (node->role == ATSPI_ROLE_ENTRY ||
			       node->role == ATSPI_ROLE_TEXT ||
			       node->role == ATSPI_ROLE_SPIN_BUTTON ||
			       node->role == ATSPI_ROLE_COMBO_BOX)) {
		int32_t cnt = 0;
		char *txt = NULL;
		if (atspi_dbus_call_get_prop_i32(ctx->dbus, bus_name, path, ATSPI_IFACE_TEXT,
						 "CharacterCount", &cnt) == ATSPI_OK &&
		    cnt > 0) {
			if (cnt > 4096)
				cnt = 4096;
			if (atspi_dbus_call_get_text(ctx->dbus, bus_name, path, 0, cnt, &txt) ==
				    ATSPI_OK &&
			    txt != NULL) {
				(void)atspi_node_set_value(node, txt);
			}
			free(txt);
		}
	}
	(void)have_iface_list;

	if (ctx->prune_web && atspi_role_is_web_container(node->role, node->role_name))
		return node;

	if (depth < ctx->max_depth && ctx->next_id <= ctx->max_nodes) {
		struct atspi_dbus_ref *kids = NULL;
		size_t nkids = 0, i;
		if (atspi_dbus_call_get_children(ctx->dbus, bus_name, path, &kids, &nkids) ==
		    ATSPI_OK) {
			size_t limit = manages_descendants && nkids > MANAGES_DESCENDANTS_CAP
					       ? MANAGES_DESCENDANTS_CAP
					       : nkids;
			for (i = 0; i < limit && ctx->next_id <= ctx->max_nodes; i++) {
				struct atspi_node *child;
				if (is_null_ref(&kids[i]))
					continue;
				child = walk_node(ctx, kids[i].bus_name, kids[i].path, depth + 1u);
				if (child != NULL && !atspi_node_add_child(node, child))
					atspi_node_free(child);
			}
			atspi_dbus_ref_list_free(kids, nkids);
		}
	}
	return node;
}

static atspi_err_t pick_window_target(struct atspi_dbus_conn *dbus,
				      const struct atspi_app_list *apps, uint32_t pid,
				      const char *app_id, const char *title, char **out_bus,
				      char **out_path)
{
	size_t i;
	int best_score = -1;
	char *best_bus = NULL;
	char *best_path = NULL;

	for (i = 0; i < apps->count; i++) {
		const struct atspi_app_info *app = &apps->apps[i];
		struct atspi_dbus_ref *kids = NULL;
		size_t nkids = 0, k;
		int app_score = 0;

		if (pid != 0 && app->pid == pid)
			app_score += 1000;
		app_score += app_name_score(app_id, app->name);

		if (atspi_dbus_call_get_children(dbus, app->bus_name, app->path, &kids, &nkids) !=
		    ATSPI_OK)
			nkids = 0;

		if (nkids == 0) {
			if (app_score > best_score && app_score > 0) {
				best_score = app_score;
				free(best_bus);
				free(best_path);
				best_bus = dup_str(app->bus_name);
				best_path = dup_str(app->path);
			}
			atspi_dbus_ref_list_free(kids, nkids);
			continue;
		}

		for (k = 0; k < nkids; k++) {
			char *wname = NULL;
			int score = app_score;
			if (is_null_ref(&kids[k]))
				continue;
			(void)atspi_dbus_call_get_prop_string(dbus, kids[k].bus_name, kids[k].path,
							      ATSPI_IFACE_ACCESSIBLE, "Name",
							      &wname);
			if (title != NULL && title[0] != '\0' && wname != NULL &&
			    wname[0] != '\0') {
				if (eq_case(wname, title))
					score += 500;
				else if (contains_case(wname, title) || contains_case(title, wname))
					score += 250;
			} else if (k == 0) {
				score += 10;
			}
			free(wname);

			if (score > best_score && score > 10) {
				best_score = score;
				free(best_bus);
				free(best_path);
				best_bus = dup_str(kids[k].bus_name);
				best_path = dup_str(kids[k].path);
			}
		}
		atspi_dbus_ref_list_free(kids, nkids);
	}

	if (best_bus == NULL || best_path == NULL) {
		free(best_bus);
		free(best_path);
		return ATSPI_ERR_NOT_FOUND;
	}
	*out_bus = best_bus;
	*out_path = best_path;
	return ATSPI_OK;
}

atspi_err_t atspi_client_snapshot_window(struct atspi_client *client, uint32_t pid,
					 const char *app_id, const char *title,
					 const struct atspi_walk_opts *opts,
					 struct atspi_node **out_root)
{
	struct atspi_app_list apps;
	char *target_bus = NULL, *target_path = NULL;
	struct walk_ctx ctx;
	struct atspi_node *root = NULL;
	atspi_err_t err;

	if (out_root == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	*out_root = NULL;
	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;

	err = atspi_client_list_apps(client, &apps);
	if (err != ATSPI_OK)
		return err;

	err = pick_window_target(client->dbus, &apps, pid, app_id, title, &target_bus,
				 &target_path);
	atspi_app_list_free(&apps);
	if (err != ATSPI_OK)
		return err;

	memset(&ctx, 0, sizeof(ctx));
	ctx.dbus = client->dbus;
	ctx.max_nodes = opts && opts->max_nodes > 0 ? opts->max_nodes : DEFAULT_MAX_NODES;
	ctx.max_depth = opts && opts->max_depth > 0 ? opts->max_depth : DEFAULT_MAX_DEPTH;
	ctx.prune_web = opts ? opts->prune_web_documents : 1;
	ctx.next_id = 1u;

	root = walk_node(&ctx, target_bus, target_path, 0u);
	ctx_free_visited(&ctx);
	free(target_bus);
	free(target_path);

	if (root == NULL)
		return ATSPI_ERR_NOT_FOUND;
	*out_root = root;
	return ATSPI_OK;
}

atspi_err_t atspi_client_do_action(struct atspi_client *client, const char *bus_name,
				   const char *path, const char *action_name)
{
	char **acts = NULL;
	size_t nacts = 0, i;
	int32_t matched_idx = -1;
	int ok = 0;
	atspi_err_t err;
	static const char *const click_aliases[] = {
		"click", "press", "activate", "jump", "toggle", "open", NULL
	};

	if (bus_name == NULL || path == NULL || action_name == NULL || action_name[0] == '\0')
		return ATSPI_ERR_INVALID_INPUT;
	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;

	err = atspi_dbus_call_get_actions(client->dbus, bus_name, path, &acts, &nacts);
	if (err != ATSPI_OK)
		return err;

	for (i = 0; i < nacts && matched_idx < 0; i++) {
		char *machine = NULL;
		if (acts[i] != NULL && eq_case(acts[i], action_name)) {
			matched_idx = (int32_t)i;
			break;
		}
		if (atspi_dbus_call_get_action_name(client->dbus, bus_name, path, (int32_t)i,
						    &machine) == ATSPI_OK &&
		    machine != NULL && eq_case(machine, action_name)) {
			matched_idx = (int32_t)i;
		}
		free(machine);
	}

	if (matched_idx < 0 && eq_case(action_name, "click")) {
		size_t a;
		for (a = 0; click_aliases[a] != NULL && matched_idx < 0; a++) {
			for (i = 0; i < nacts; i++) {
				if (acts[i] != NULL && eq_case(acts[i], click_aliases[a])) {
					matched_idx = (int32_t)i;
					break;
				}
			}
		}
	}

	atspi_dbus_str_list_free(acts, nacts);
	if (matched_idx < 0)
		return ATSPI_ERR_NOT_FOUND;

	err = atspi_dbus_call_do_action(client->dbus, bus_name, path, matched_idx, &ok);
	if (err != ATSPI_OK)
		return err;
	return ok ? ATSPI_OK : ATSPI_ERR_ACTION_FAILED;
}

atspi_err_t atspi_client_set_text(struct atspi_client *client, const char *bus_name,
				  const char *path, const char *text)
{
	int ok = 0;
	atspi_err_t err;

	if (bus_name == NULL || path == NULL || text == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;
	err = atspi_dbus_call_set_text_contents(client->dbus, bus_name, path, text, &ok);
	if (err != ATSPI_OK)
		return err;
	return ok ? ATSPI_OK : ATSPI_ERR_ACTION_FAILED;
}

atspi_err_t atspi_client_set_value(struct atspi_client *client, const char *bus_name,
				   const char *path, double value)
{
	if (bus_name == NULL || path == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;
	return atspi_dbus_call_set_prop_double(client->dbus, bus_name, path, ATSPI_IFACE_VALUE,
					       "CurrentValue", value);
}

atspi_err_t atspi_client_grab_focus(struct atspi_client *client, const char *bus_name,
				    const char *path)
{
	int ok = 0;
	atspi_err_t err;

	if (bus_name == NULL || path == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;
	err = atspi_dbus_call_grab_focus(client->dbus, bus_name, path, &ok);
	if (err != ATSPI_OK)
		return err;
	return ok ? ATSPI_OK : ATSPI_ERR_ACTION_FAILED;
}

atspi_err_t atspi_client_select_child(struct atspi_client *client, const char *bus_name,
				      const char *path, int32_t child_index)
{
	int ok = 0;
	atspi_err_t err;

	if (bus_name == NULL || path == NULL || child_index < 0)
		return ATSPI_ERR_INVALID_INPUT;
	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;
	err = atspi_dbus_call_select_child(client->dbus, bus_name, path, child_index, &ok);
	if (err != ATSPI_OK)
		return err;
	return ok ? ATSPI_OK : ATSPI_ERR_ACTION_FAILED;
}

atspi_err_t atspi_client_get_extents(struct atspi_client *client, const char *bus_name,
				     const char *path, struct atspi_rect *out_rect)
{
	atspi_err_t err;

	if (bus_name == NULL || path == NULL || out_rect == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;
	err = atspi_dbus_call_get_extents(client->dbus, bus_name, path, ATSPI_COORD_WINDOW,
					  out_rect);
	if (err != ATSPI_OK)
		err = atspi_dbus_call_get_extents(client->dbus, bus_name, path, ATSPI_COORD_SCREEN,
						  out_rect);
	return err;
}

atspi_err_t atspi_client_list_applications(struct atspi_client *client)
{
	struct atspi_app_list list;
	atspi_err_t err;

	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;
	err = atspi_client_list_apps(client, &list);
	atspi_app_list_free(&list);
	return err;
}

atspi_err_t atspi_client_get_tree(struct atspi_client *client, const char *app)
{
	struct atspi_node *tree = NULL;
	struct atspi_walk_opts opts = { DEFAULT_MAX_NODES, DEFAULT_MAX_DEPTH, 1 };
	atspi_err_t err;

	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;
	err = atspi_client_snapshot_window(client, 0u, app, app, &opts, &tree);
	if (err != ATSPI_OK)
		return err;
	atspi_node_free(client->last_tree);
	client->last_tree = tree;
	return ATSPI_OK;
}

atspi_err_t atspi_client_get_node(struct atspi_client *client, const char *app, const char *id)
{
	struct atspi_node *found;
	atspi_err_t err;

	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;
	if (id == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	if (client->last_tree == NULL) {
		err = atspi_client_get_tree(client, app);
		if (err != ATSPI_OK)
			return err;
	}
	found = atspi_node_find_by_id(client->last_tree, id);
	return found != NULL ? ATSPI_OK : ATSPI_ERR_NOT_FOUND;
}

atspi_err_t atspi_client_perform_action(struct atspi_client *client, const char *app,
					const char *id, const char *action)
{
	struct atspi_node *found;
	atspi_err_t err;

	if (client == NULL || client->dbus == NULL)
		return ATSPI_ERR_UNAVAILABLE;
	if (id == NULL || action == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	if (client->last_tree == NULL) {
		err = atspi_client_get_tree(client, app);
		if (err != ATSPI_OK)
			return err;
	}
	found = atspi_node_find_by_id(client->last_tree, id);
	if (found == NULL || found->bus_name == NULL || found->path == NULL)
		return ATSPI_ERR_NOT_FOUND;
	return atspi_client_do_action(client, found->bus_name, found->path, action);
}

atspi_err_t atspi_client_snapshot(struct atspi_client *client, const char *app)
{
	return atspi_client_get_tree(client, app);
}

int atspi_is_available(void)
{
	char addr[512];
	struct atspi_dbus_conn *conn = NULL;

	if (atspi_bus_address() != NULL)
		return 1;
	if (atspi_dbus_resolve_a11y_address(addr, sizeof(addr), 500) != ATSPI_OK)
		return 0;
	if (atspi_dbus_connect(addr, 500, &conn) != ATSPI_OK)
		return 0;
	atspi_dbus_close(conn);
	return 1;
}
