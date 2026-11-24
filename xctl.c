/* xctl - background input for X11 windows (raw protocol, no libX11).
 *
 * Injects synthetic events into a window via SendEvent without moving
 * the real pointer or input focus - same technique as
 * XSendEvent-based "background window" input.
 *
 * Commands:
 *   list                          list top-level windows
 *   type <win> <text...>          type text (GetKeyboardMapping lookup)
 *   key|press|release <win> <key> keycode number, keysym name, or char
 *   click <win> <x> <y> [btn]     button click at window coords
 *   move <win> <x> <y>            motion + enter at coords
 *   scroll <win> <x> <y> <dx> <dy>  wheel scroll at window coords
 *
 * <win>: window id (0x.. or decimal) or case-insensitive substring of
 *        WM_CLASS/WM_NAME.
 *
 * usage: xctl [-d DISPLAY] <command> [args...]
 */

#define _GNU_SOURCE

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int xfd;
static uint16_t xseq;
static uint8_t rbuf[65536]; /* last server reply/event */
static uint32_t rroot;      /* root window id */
static uint8_t min_kc, max_kc;
static uint8_t kpk;         /* keysyms per keycode (0 = no server map) */
static uint32_t *keymap;    /* [max-min+1][kpk] keysyms */
static uint8_t shift_kc = 50; /* keycode for Shift_L (evdev 42 + 8) */

static void wr(const void *b, size_t n)
{
	if (write(xfd, b, n) != (ssize_t)n) {
		perror("write");
		exit(1);
	}
	xseq++;
}

static void put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static uint16_t get16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* Read one server message into rbuf. Returns type (1=reply, 0=error,
 * else event). For replies, rbuf[2..3] carries the reply seq. */
static int read_msg(void)
{
	uint8_t h[8];
	ssize_t n = read(xfd, h, 8);
	if (n < 8)
		return -1;
	uint32_t extra = 0;
	if (h[0] == 1)
		extra = get32(h + 4) * 4;
	memcpy(rbuf, h, 8);
	size_t need = 32 + extra - 8;
	uint8_t *p = rbuf + 8;
	while (need > 0) {
		n = read(xfd, p, need);
		if (n <= 0)
			return -1;
		p += n;
		need -= n;
	}
	return h[0];
}

/* Read messages until a reply arrives; returns rbuf (body at +32). */
static const uint8_t *read_reply(void)
{
	for (;;) {
		int t = read_msg();
		if (t < 0)
			exit(1);
		if (t == 1)
			return rbuf;
		if (t == 0) {
			fprintf(stderr,
				"xctl: X error %d seq=%d (major %d minor %d)\n",
				rbuf[1], get16(rbuf + 2), rbuf[10],
				get16(rbuf + 8));
			return NULL;
		}
	}
}

static uint32_t intern_atom(const char *name)
{
	uint8_t req[128] = {0};
	uint16_t nl = strlen(name);
	req[0] = 16;
	put16(req + 2, 2 + ((nl + 3) >> 2));
	put16(req + 4, nl);
	memcpy(req + 8, name, nl);
	wr(req, (2 + ((nl + 3) >> 2)) * 4);
	const uint8_t *r = read_reply();
	return r ? get32(r + 8) : 0;
}

/* GetProperty(win, prop): returns malloc'd value + length, or NULL. */
static uint8_t *get_prop(uint32_t win, uint32_t prop, uint32_t *len)
{
	uint8_t req[24] = {0};
	req[0] = 20;
	put16(req + 2, 6);
	put32(req + 4, win);
	put32(req + 8, prop);
	put32(req + 12, 0);        /* any type */
	put32(req + 16, 0);        /* offset */
	put32(req + 20, 64);       /* length in u32 */
	wr(req, 24);
	const uint8_t *r = read_reply();
	if (!r || r[1] == 0) /* format 0 = no such property */
		return NULL;
	uint32_t n = get32(r + 16); /* bytes after offset, in value units */
	uint32_t blen = r[1] == 8 ? n : r[1] == 16 ? n * 2 : n * 4;
	uint8_t *v = malloc(blen + 1);
	memcpy(v, r + 32, blen);
	v[blen] = 0;
	*len = blen;
	return v;
}

static uint32_t a_net_wm_name, a_wm_name, a_wm_class, a_utf8;

struct xwin {
	uint32_t id;
	char *cls, *name;
};

static uint32_t *win_ids;
static int nwin_ids;

/* QueryTree(win) -> child window ids, or -1 on error. */
static int query_tree(uint32_t win, uint32_t **out)
{
	uint8_t req[8] = {0};
	req[0] = 15;
	put16(req + 2, 2);
	put32(req + 4, win);
	wr(req, 8);
	const uint8_t *r = read_reply();
	if (!r)
		return -1;
	int n = get16(r + 16);
	uint32_t *ids = malloc((n ? n : 1) * 4);
	for (int i = 0; i < n; i++)
		ids[i] = get32(r + 32 + i * 4);
	*out = ids;
	return n;
}

/* Enumerate top-level windows: _NET_CLIENT_LIST (EWMH) first,
 * QueryTree as fallback. Returns count, or -1 if the server has
 * neither (e.g. xwayland-satellite, which lacks both). */
static int enum_windows(void)
{
	uint32_t a_cl = intern_atom("_NET_CLIENT_LIST");
	uint32_t nl = 0;
	uint8_t *ids = a_cl ? get_prop(rroot, a_cl, &nl) : NULL;
	if (ids && nl >= 4) {
		nwin_ids = nl / 4;
		win_ids = (uint32_t *)ids;
		return nwin_ids;
	}
	free(ids);
	nwin_ids = query_tree(rroot, &win_ids);
	if (nwin_ids < 0)
		return -1;
	return nwin_ids;
}

static int list_windows(struct xwin **out)
{
	int nc = enum_windows();
	if (nc < 0)
		return -1;
	struct xwin *w = calloc(nc ? nc : 1, sizeof(*w));
	for (int i = 0; i < nc; i++) {
		uint32_t id = win_ids[i];
		w[i].id = id;
		uint32_t nl = 0;
		uint8_t *v = get_prop(id, a_wm_class, &nl);
		if (v) {
			w[i].cls = (char *)v;
			if (nl && v[nl - 1] == 0)
				v[nl - 1] = ' ';
		}
		v = get_prop(id, a_net_wm_name, &nl);
		if (!v)
			v = get_prop(id, a_wm_name, &nl);
		w[i].name = (char *)v;
	}
	*out = w;
	return nc;
}

/* Builtin US-layout char -> evdev keycode + shift flag. Used when the
 * server provides no keyboard mapping (e.g. xwayland-satellite) and as
 * the fallback for unmapped chars. X keycode = evdev + 8. */
static int char_keycode(char c, int *shift)
{
	static const char lo[] =
		"abcdefghijklmnopqrstuvwxyz1234567890-=[]\\;',./`";
	static const int lo_code[] = {
		30,48,46,32,18,33,34,35,23,36,37,38,50,49,24,25,16,19,
		31,20,22,47,17,45,21,44, 2,3,4,5,6,7,8,9,10,11,12,13,
		26,27,43,39,40,51,52,53,41,
	};
	static const char hi[] = "!@#$%^&*()_+{}|:\"<>?~";
	static const int hi_code[] = {
		2,3,4,5,6,7,8,9,10,11,12,13,26,27,43,39,40,51,52,53,41,
	};
	if (c == ' ') { *shift = 0; return 57 + 8; }
	if (c == '\n' || c == '\r') { *shift = 0; return 28 + 8; }
	if (c == '\t') { *shift = 0; return 15 + 8; }
	const char *p;
	if ((p = strchr(lo, c))) {
		*shift = 0;
		return lo_code[p - lo] + 8;
	}
	if (c >= 'A' && c <= 'Z') {
		*shift = 1;
		return lo_code[c - 'A'] + 8;
	}
	if ((p = strchr(hi, c))) {
		*shift = 1;
		return hi_code[p - hi] + 8;
	}
	return -1;
}

static void setup_mapping(void)
{
	uint8_t req[8] = {0};
	req[0] = 101; /* GetKeyboardMapping */
	req[1] = min_kc;
	put16(req + 2, 2);
	req[4] = (uint8_t)(max_kc - min_kc + 1);
	wr(req, 8);
	const uint8_t *r = read_reply();
	if (!r)
		return;
	kpk = r[1];
	int n = max_kc - min_kc + 1;
	if (!kpk || get32(r + 4) * 4 < (uint32_t)(n * kpk * 4)) {
		/* server gave no mapping data (e.g. satellite) */
		kpk = 0;
		return;
	}
	keymap = malloc(n * kpk * 4);
	memcpy(keymap, r + 32, n * kpk * 4);
	for (int k = 0; k < n; k++)
		for (int j = 0; j < kpk; j++)
			if (keymap[k * kpk + j] == 0xffe1) { /* Shift_L */
				shift_kc = min_kc + k;
				return;
			}
}

/* Find keycode + shift flag for a keysym via the server map.
 * Returns -1 if unmapped or no map available. */
static int keysym_to_keycode(uint32_t sym, int *shift)
{
	if (!kpk)
		return -1;
	int n = max_kc - min_kc + 1;
	for (int k = 0; k < n; k++) {
		for (int j = 0; j < kpk; j++) {
			if (keymap[k * kpk + j] != sym)
				continue;
			/* odd columns are shift-level on 2-col layouts */
			*shift = (j & 1) && kpk >= 2;
			return min_kc + k;
		}
	}
	return -1;
}

/* Build a 32-byte key/button/enter event and SendEvent it to win.
 * `state` is the modifier mask reported in the event (clients use it
 * for keysym translation, e.g. ShiftMask for uppercase). */
static void send_ev(uint32_t win, uint8_t type, uint8_t detail,
		    uint32_t mask, int16_t x, int16_t y, uint16_t state)
{
	uint8_t req[44] = {0};
	req[0] = 25; /* SendEvent */
	put16(req + 2, 11);
	put32(req + 4, win);
	put32(req + 8, mask);
	uint8_t *ev = req + 12;
	ev[0] = type;
	ev[1] = detail;
	put32(ev + 8, rroot);  /* root */
	put32(ev + 12, win);   /* event window */
	put16(ev + 24, x);     /* event_x */
	put16(ev + 26, y);     /* event_y */
	put16(ev + 20, x);     /* root_x (approx; offscreen-safe) */
	put16(ev + 22, y);
	put16(ev + 28, state); /* modifier state before the event */
	if (type == 7 || type == 8) /* enter/leave: mode=Normal */
		ev[30] = 0;
	else if (type == 2 || type == 3 || type == 4 || type == 5)
		ev[30] = 1; /* same_screen */
	wr(req, 44);
}

#define EV_KEYPRESS   2
#define EV_KEYRELEASE 3
#define EV_BTNPRESS   4
#define EV_BTNRELEASE 5
#define EV_ENTER      7
#define EV_LEAVE      8

#define MASK_KEYPRESS   0x0001
#define MASK_KEYRELEASE 0x0002
#define MASK_BTNPRESS   0x0004
#define MASK_BTNRELEASE 0x0008
#define MASK_ENTER      0x0010
#define MASK_LEAVE      0x0020

static void key_stroke(uint32_t win, uint8_t kc, int down, int up,
		       uint16_t state)
{
	if (down)
		send_ev(win, EV_KEYPRESS, kc, MASK_KEYPRESS, 0, 0, state);
	if (up)
		send_ev(win, EV_KEYRELEASE, kc, MASK_KEYRELEASE, 0, 0,
			state);
}

/* Emit |delta|/15 (min 1) button press+release pairs for one scroll
 * axis: the wheel "clicks" X clients count. neg/pos_btn map the delta
 * sign to button numbers (4/5 vertical, 6/7 horizontal). */
static void scroll_axis(uint32_t win, int x, int y, int delta,
			uint8_t neg_btn, uint8_t pos_btn)
{
	if (!delta)
		return;
	uint8_t btn = delta > 0 ? pos_btn : neg_btn;
	int n = abs(delta) / 15;
	if (n < 1)
		n = 1;
	for (int k = 0; k < n; k++) {
		send_ev(win, EV_BTNPRESS, btn, MASK_BTNPRESS, x, y, 0);
		send_ev(win, EV_BTNRELEASE, btn, MASK_BTNRELEASE,
			x, y, 0);
	}
}

static uint32_t resolve_win(const char *sel)
{
	if (isdigit((unsigned char)sel[0]) ||
	    (sel[0] == '0' && sel[1] == 'x'))
		return (uint32_t)strtoul(sel, NULL, 0);
	struct xwin *w;
	int n = list_windows(&w);
	for (int i = 0; i < n; i++) {
		if ((w[i].cls && strcasestr(w[i].cls, sel)) ||
		    (w[i].name && strcasestr(w[i].name, sel)))
			return w[i].id;
	}
	fprintf(stderr, "xctl: no window matching '%s'\n", sel);
	exit(1);
}

/* Resolve a key argument to an X keycode + shift flag.
 * Accepts: numeric keycode, single char (US layout), or a key name.
 * Names use the server map when present, else builtin evdev+8. */
static int resolve_key(const char *s, uint8_t *kc, int *sh)
{
	if (isdigit((unsigned char)s[0])) {
		*kc = (uint8_t)atoi(s);
		*sh = 0;
		return 0;
	}
	if (strlen(s) == 1) {
		int k = char_keycode(s[0], sh);
		if (k < 0)
			return -1;
		*kc = k;
		return 0;
	}
	static const struct { const char *n; uint32_t sym; int ev; } names[] = {
		{ "return", 0xff0d, 28 }, { "enter", 0xff0d, 28 },
		{ "escape", 0xff1b, 1 }, { "esc", 0xff1b, 1 },
		{ "tab", 0xff09, 15 }, { "space", 0x20, 57 },
		{ "backspace", 0xff08, 14 }, { "delete", 0xffff, 111 },
		{ "insert", 0xff63, 110 }, { "home", 0xff50, 102 },
		{ "end", 0xff57, 107 }, { "prior", 0xff55, 104 },
		{ "pgup", 0xff55, 104 }, { "next", 0xff56, 109 },
		{ "pgdn", 0xff56, 109 }, { "left", 0xff51, 105 },
		{ "right", 0xff53, 106 }, { "up", 0xff52, 103 },
		{ "down", 0xff54, 108 }, { "shift", 0xffe1, 42 },
		{ "control", 0xffe3, 29 }, { "ctrl", 0xffe3, 29 },
		{ "alt", 0xffe9, 56 }, { "super", 0xffeb, 125 },
		{ "f1", 0xffbe, 59 }, { "f2", 0xffbf, 60 },
		{ "f3", 0xffc0, 61 }, { "f4", 0xffc1, 62 },
		{ "f5", 0xffc2, 63 }, { "f6", 0xffc3, 64 },
		{ "f7", 0xffc4, 65 }, { "f8", 0xffc5, 66 },
		{ "f9", 0xffc6, 67 }, { "f10", 0xffc7, 68 },
		{ "f11", 0xffc8, 87 }, { "f12", 0xffc9, 88 },
		{ NULL, 0, 0 },
	};
	for (int i = 0; names[i].n; i++) {
		if (!strcasecmp(s, names[i].n)) {
			if (kpk) {
				int k = keysym_to_keycode(names[i].sym, sh);
				if (k >= 0) {
					*kc = k;
					return 0;
				}
			}
			*kc = names[i].ev + 8;
			*sh = 0;
			return 0;
		}
	}
	return -1;
}

int main(int argc, char **argv)
{
	const char *disp = getenv("DISPLAY");
	int i = 1;
	if (i + 1 < argc && !strcmp(argv[i], "-d")) {
		disp = argv[i + 1];
		i += 2;
	}
	if (!disp || !*disp)
		disp = ":0";
	if (i >= argc) {
		fprintf(stderr,
			"usage: xctl [-d DISPLAY] <command> [args...]\n"
			"  list                          list windows\n"
			"  type <win> <text...>          type text\n"
			"  key|press|release <win> <key> key (code/name/char)\n"
			"  click <win> <x> <y> [btn]     button click\n"
			"  move <win> <x> <y>            pointer move\n"
			"  scroll <win> <x> <y> <dx> <dy>  wheel scroll\n"
			"<win>: window id or class/name substring\n");
		return 2;
	}

	char path[64];
	const char *d = disp;
	if (*d == ':')
		d++;
	snprintf(path, sizeof(path), "/tmp/.X11-unix/X%d", atoi(d));
	xfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	strcpy(sa.sun_path, path);
	if (connect(xfd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		perror(path);
		return 1;
	}

	/* setup handshake */
	uint8_t setup[12] = { 'l', 0, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	wr(setup, 12);
	uint8_t h[8];
	if (read(xfd, h, 8) < 8 || h[0] != 1) {
		fprintf(stderr, "xctl: X setup failed\n");
		return 1;
	}
	uint32_t elen = get16(h + 6) * 4;
	uint8_t *sb = malloc(elen + 8);
	memcpy(sb, h, 8);
	if (read(xfd, sb + 8, elen) != (ssize_t)elen)
		return 1;
	uint8_t *body = sb + 8;
	uint16_t vl = get16(body + 16);
	uint8_t nfmt = body[21];
	min_kc = body[26];
	max_kc = body[27];
	uint8_t *screen = body + 32 + ((vl + 3) & ~3u) + 8 * nfmt;
	if (getenv("XCTL_DEBUG"))
		fprintf(stderr, "min_kc=%d max_kc=%d nfmt=%d vl=%d root=0x%x\n",
			min_kc, max_kc, nfmt, vl, get32(screen));
	rroot = get32(screen);
	free(sb);

	a_net_wm_name = intern_atom("_NET_WM_NAME");
	a_wm_name = intern_atom("WM_NAME");
	a_wm_class = intern_atom("WM_CLASS");
	a_utf8 = intern_atom("UTF8_STRING");
	setup_mapping();

	const char *cmd = argv[i];
	if (!strcmp(cmd, "list")) {
		struct xwin *w;
		int n = list_windows(&w);
		if (n < 0) {
			fprintf(stderr,
				"xctl: cannot enumerate windows "
				"(no _NET_CLIENT_LIST, QueryTree rejected)\n");
			return 1;
		}
		for (int j = 0; j < n; j++)
			printf("0x%08x  %-20s  %s\n", w[j].id,
			       w[j].cls ? w[j].cls : "-",
			       w[j].name ? w[j].name : "-");
		return 0;
	}

	if (i + 1 >= argc) {
		fprintf(stderr, "xctl: %s needs a window\n", cmd);
		return 2;
	}
	uint32_t win = resolve_win(argv[i + 1]);

	if (!strcmp(cmd, "tree")) {
		uint32_t *ids;
		int n = query_tree(win, &ids);
		for (int j = 0; j < n; j++) {
			uint32_t nl = 0;
			uint8_t *v = get_prop(ids[j], a_wm_class, &nl);
			printf("0x%08x  %s\n", ids[j], v ? (char *)v : "-");
			free(v);
		}
		return 0;
	}

	if (!strcmp(cmd, "type")) {
		char text[1024] = "";
		for (int j = i + 2; j < argc; j++) {
			strncat(text, argv[j],
				sizeof(text) - strlen(text) - 2);
			if (j + 1 < argc)
				strncat(text, " ",
					sizeof(text) - strlen(text) - 1);
		}
		send_ev(win, EV_ENTER, 0, MASK_ENTER, 0, 0, 0);
		for (char *p = text; *p; p++) {
			int sh;
			int kc = keysym_to_keycode((uint8_t)*p, &sh);
			if (kc < 0)
				kc = char_keycode(*p, &sh);
			if (kc < 0)
				continue;
			if (sh && shift_kc) {
				key_stroke(win, shift_kc, 1, 0, 0);
				key_stroke(win, kc, 1, 1, 1);
				key_stroke(win, shift_kc, 0, 1, 1);
			} else {
				key_stroke(win, kc, 1, 1, 0);
			}
		}
		send_ev(win, EV_LEAVE, 3, MASK_LEAVE, 0, 0, 0);
		return 0;
	}

	if (!strcmp(cmd, "key") || !strcmp(cmd, "press") ||
	    !strcmp(cmd, "release")) {
		if (i + 2 >= argc) {
			fprintf(stderr, "xctl: %s needs a key\n", cmd);
			return 2;
		}
		uint8_t kc = 0;
		int sh = 0;
		if (resolve_key(argv[i + 2], &kc, &sh) < 0) {
			fprintf(stderr, "xctl: unknown key '%s'\n",
				argv[i + 2]);
			return 2;
		}
		send_ev(win, EV_ENTER, 0, MASK_ENTER, 0, 0, 0);
		if (sh && shift_kc)
			key_stroke(win, shift_kc, 1, 0, 0);
		key_stroke(win, kc, strcmp(cmd, "release"),
			   strcmp(cmd, "press"), sh ? 1 : 0);
		if (sh && shift_kc)
			key_stroke(win, shift_kc, 0, 1, 1);
		send_ev(win, EV_LEAVE, 3, MASK_LEAVE, 0, 0, 0);
		return 0;
	}

	if (!strcmp(cmd, "click") || !strcmp(cmd, "move")) {
		if (i + 3 >= argc) {
			fprintf(stderr, "xctl: %s needs x y\n", cmd);
			return 2;
		}
		int x = atoi(argv[i + 2]), y = atoi(argv[i + 3]);
		send_ev(win, EV_ENTER, 0, MASK_ENTER, x, y, 0);
		send_ev(win, 6, 0, 0x0040 /*MotionNotify*/, x, y, 0);
		if (!strcmp(cmd, "click")) {
			uint8_t btn = 1;
			if (i + 4 < argc) {
				const char *b = argv[i + 4];
				if (!strcasecmp(b, "right")) btn = 3;
				else if (!strcasecmp(b, "middle")) btn = 2;
				else btn = atoi(b);
			}
			send_ev(win, EV_BTNPRESS, btn, MASK_BTNPRESS, x, y, 0);
			send_ev(win, EV_BTNRELEASE, btn, MASK_BTNRELEASE,
				x, y, 0);
		}
		send_ev(win, EV_LEAVE, 3, MASK_LEAVE, x, y, 0);
		return 0;
	}

	if (!strcmp(cmd, "scroll")) {
		if (i + 5 >= argc) {
			fprintf(stderr, "xctl: %s needs x y dx dy\n", cmd);
			return 2;
		}
		int x = atoi(argv[i + 2]), y = atoi(argv[i + 3]);
		int dx = atoi(argv[i + 4]), dy = atoi(argv[i + 5]);
		send_ev(win, EV_ENTER, 0, MASK_ENTER, x, y, 0);
		scroll_axis(win, x, y, dy, 4, 5);
		scroll_axis(win, x, y, dx, 6, 7);
		send_ev(win, EV_LEAVE, 3, MASK_LEAVE, x, y, 0);
		return 0;
	}

	fprintf(stderr, "xctl: unknown command '%s'\n", cmd);
	return 2;
}
