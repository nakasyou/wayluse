/* X11 protocol dumper for wayluse (-x mode).
 *
 * Parses the X11 byte stream like the Wayland one: client setup,
 * server setup reply, then framed requests / replies / events / errors.
 * Core request/event/error names are table-driven; extension opcodes,
 * events and errors are learned dynamically from QueryExtension
 * replies (like xtrace does). fds (DRI3 etc.) are counted and noted.
 */

#define _GNU_SOURCE

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { DIR_REQ = 0, DIR_EV = 1 };

/* ---------- name tables ---------- */

static const char *const req_names[128] = {
	[1]="CreateWindow",[2]="ChangeWindowAttributes",[3]="GetWindowAttributes",
	[4]="DestroyWindow",[5]="DestroySubwindows",[6]="ChangeSaveSet",
	[7]="ReparentWindow",[8]="MapWindow",[9]="MapSubwindows",
	[10]="UnmapWindow",[11]="UnmapSubwindows",[12]="ConfigureWindow",
	[13]="CirculateWindow",[14]="GetGeometry",[15]="QueryTree",
	[16]="InternAtom",[17]="GetAtomName",[18]="ChangeProperty",
	[19]="DeleteProperty",[20]="GetProperty",[21]="ListProperties",
	[22]="SetSelectionOwner",[23]="GetSelectionOwner",[24]="ConvertSelection",
	[25]="SendEvent",[26]="GrabPointer",[27]="UngrabPointer",
	[28]="GrabButton",[29]="UngrabButton",[30]="ChangeActivePointerGrab",
	[31]="GrabKeyboard",[32]="UngrabKeyboard",[33]="GrabKey",
	[34]="UngrabKey",[35]="AllowEvents",[36]="GrabServer",
	[37]="UngrabServer",[38]="QueryPointer",[39]="GetMotionEvents",
	[40]="TranslateCoords",[41]="WarpPointer",[42]="SetInputFocus",
	[43]="GetInputFocus",[44]="QueryKeymap",[45]="OpenFont",
	[46]="CloseFont",[47]="QueryFont",[48]="QueryTextExtents",
	[49]="ListFonts",[50]="ListFontsWithInfo",[51]="SetFontPath",
	[52]="GetFontPath",[53]="CreatePixmap",[54]="FreePixmap",
	[55]="CreateGC",[56]="ChangeGC",[57]="CopyGC",[58]="SetDashes",
	[59]="SetClipRectangles",[60]="FreeGC",[61]="ClearArea",
	[62]="CopyArea",[63]="CopyPlane",[64]="PolyPoint",[65]="PolyLine",
	[66]="PolySegment",[67]="PolyRectangle",[68]="PolyArc",
	[69]="FillPoly",[70]="PolyFillRectangle",[71]="PolyFillArc",
	[72]="PutImage",[73]="GetImage",[74]="PolyText8",[75]="PolyText16",
	[76]="ImageText8",[77]="ImageText16",[78]="CreateColormap",
	[79]="FreeColormap",[80]="CopyColormapAndFree",[81]="InstallColormap",
	[82]="UninstallColormap",[83]="ListInstalledColormaps",
	[84]="AllocColor",[85]="AllocNamedColor",[86]="AllocColorCells",
	[87]="AllocColorPlanes",[88]="FreeColors",[89]="StoreColors",
	[90]="StoreNamedColor",[91]="QueryColors",[92]="LookupColor",
	[93]="CreateCursor",[94]="CreateGlyphCursor",[95]="FreeCursor",
	[96]="RecolorCursor",[97]="QueryBestSize",[98]="QueryExtension",
	[99]="ListExtensions",[100]="ChangeKeyboardMapping",
	[101]="GetKeyboardMapping",[102]="ChangeKeyboardControl",
	[103]="GetKeyboardControl",[104]="Bell",[105]="ChangePointerControl",
	[106]="GetPointerControl",[107]="SetScreenSaver",[108]="GetScreenSaver",
	[109]="ChangeHosts",[110]="ListHosts",[111]="SetAccessControl",
	[112]="SetCloseDownMode",[113]="KillClient",[114]="RotateProperties",
	[115]="ForceScreenSaver",[116]="SetPointerMapping",
	[117]="GetPointerMapping",[118]="SetModifierMapping",
	[119]="GetModifierMapping",[127]="NoOperation",
};

static const char *const ev_names[] = {
	[2]="KeyPress",[3]="KeyRelease",[4]="ButtonPress",[5]="ButtonRelease",
	[6]="MotionNotify",[7]="EnterNotify",[8]="LeaveNotify",[9]="FocusIn",
	[10]="FocusOut",[11]="KeymapNotify",[12]="Expose",[13]="GraphicsExpose",
	[14]="NoExpose",[15]="VisibilityNotify",[16]="CreateNotify",
	[17]="DestroyNotify",[18]="UnmapNotify",[19]="MapNotify",
	[20]="MapRequest",[21]="ReparentNotify",[22]="ConfigureNotify",
	[23]="ConfigureRequest",[24]="GravityNotify",[25]="ResizeRequest",
	[26]="CirculateNotify",[27]="CirculateRequest",[28]="PropertyNotify",
	[29]="SelectionClear",[30]="SelectionRequest",[31]="SelectionNotify",
	[32]="ColormapNotify",[33]="ClientMessage",[34]="MappingNotify",
	[35]="GenericEvent",
};

static const char *const err_names[] = {
	[1]="Request",[2]="Value",[3]="Window",[4]="Pixmap",[5]="Atom",
	[6]="Cursor",[7]="Font",[8]="Match",[9]="Drawable",[10]="Access",
	[11]="Alloc",[12]="Colormap",[13]="GContext",[14]="IDChoice",
	[15]="Name",[16]="Length",[17]="Implementation",
};

/* ---------- state ---------- */

struct pbuf {
	uint8_t *data;
	size_t len, cap;
	int phase;              /* 0 = setup, 1 = stream */
	size_t need;            /* bytes needed to finish current unit */
	int pending_fds;
};

struct pending {            /* client requests awaiting reply */
	uint16_t seq;
	uint8_t op, ext;        /* ext = extension table index or 0xff */
	char qname[40];         /* QueryExtension name being queried */
};

#define NPEND 256

struct ext {
	uint8_t major, fev, ferr;
	char name[40];
	bool qe_pending;        /* its QueryExtension reply not yet seen */
};

struct x11_state {
	int conn_id;
	uint8_t order;          /* 'l' or 'B' */
	uint16_t seq;           /* client request sequence counter */
	struct pbuf pb[2];
	struct pending pend[NPEND];
	int ph, pt;             /* ring head/tail */
	struct ext exts[32];
	int next;
};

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

static uint16_t rd16(struct x11_state *st, const uint8_t *p)
{
	return st->order == 'l' ? p[0] | p[1] << 8 : p[0] << 8 | p[1];
}

static uint32_t rd32(struct x11_state *st, const uint8_t *p)
{
	return st->order == 'l'
		? p[0] | p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24
		: p[0] << 24 | p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void *xrealloc(void *p, size_t n)
{
	void *r = realloc(p, n);
	if (!r) { perror("realloc"); exit(1); }
	return r;
}

static void push_pend(struct x11_state *st, uint8_t op, uint8_t ext,
		      const char *qn)
{
	struct pending *p = &st->pend[st->pt];
	p->seq = st->seq;
	p->op = op;
	p->ext = ext;
	p->qname[0] = 0;
	if (qn)
		snprintf(p->qname, sizeof(p->qname), "%s", qn);
	st->pt = (st->pt + 1) % NPEND;
	if (st->pt == st->ph)
		st->ph = (st->ph + 1) % NPEND;
}

static struct pending *find_pend(struct x11_state *st, uint16_t seq)
{
	int i = st->ph;
	while (i != st->pt) {
		if (st->pend[i].seq == seq)
			return &st->pend[i];
		i = (i + 1) % NPEND;
	}
	return NULL;
}

static struct ext *ext_by_major(struct x11_state *st, uint8_t major)
{
	for (int i = 0; i < st->next; i++)
		if (st->exts[i].major == major)
			return &st->exts[i];
	return NULL;
}



static void prefix(struct x11_state *st, int dir)
{
	printf("[%10.3f] [c%d] %s", now_ms(), st->conn_id,
	       dir == DIR_EV ? " -> " : "    ");
}

static void note_fds(struct pbuf *pb)
{
	if (pb->pending_fds) {
		printf(" +%dfd", pb->pending_fds);
		pb->pending_fds = 0;
	}
}

/* ---------- setup phase ---------- */

static size_t setup_req(struct x11_state *st, struct pbuf *pb)
{
	if (pb->len < 12)
		return 0;
	st->order = pb->data[0];
	uint16_t an = rd16(st, pb->data + 8), ad = rd16(st, pb->data + 10);
	size_t total = 12 + ((an + 3) & ~3u) + ((ad + 3) & ~3u);
	if (pb->len < total)
		return 0;
	prefix(st, DIR_REQ);
	printf("Setup proto=%u.%u auth-name=\"%.*s\" auth-data=%uB\n",
	       rd16(st, pb->data + 2), rd16(st, pb->data + 4),
	       an, (char *)pb->data + 12, ad);
	return total;
}

static size_t setup_ev(struct x11_state *st, struct pbuf *pb)
{
	if (pb->len < 8)
		return 0;
	size_t total = 8 + (size_t)rd16(st, pb->data + 6) * 4;
	if (pb->len < total)
		return 0;
	uint8_t status = pb->data[0];
	prefix(st, DIR_EV);
	if (status == 1) {
		uint16_t vl = rd16(st, pb->data + 8 + 12);
		printf("Setup success proto=%u.%u vendor=\"%.*s\"\n",
		       rd16(st, pb->data + 2), rd16(st, pb->data + 4),
		       vl, (char *)pb->data + 8 + 32);
	} else {
		uint16_t rl = rd16(st, pb->data + 2);
		printf("Setup %s \"%.*s\"\n",
		       status == 0 ? "failed" : "auth-required",
		       rl, (char *)pb->data + 8);
	}
	return total;
}

/* ---------- stream decode ---------- */

static void dump_req(struct x11_state *st, struct pbuf *pb,
		     const uint8_t *b, uint32_t len)
{
	uint8_t op = b[0], aux = b[1];
	prefix(st, DIR_REQ);
	st->seq++;

	struct ext *e = ext_by_major(st, op);
	const char *name = e ? e->name : (req_names[op] ? req_names[op] : NULL);
	uint8_t exti = e ? (uint8_t)(e - st->exts) : 0xff;

	if (op == 98 && len >= 8) { /* QueryExtension */
		uint16_t nl = rd16(st, b + 4);
		char qn[40] = "?";
		if ((size_t)nl <= len - 8) {
			snprintf(qn, sizeof(qn), "%.*s", nl, b + 8);
			printf("QueryExtension(\"%s\")\n", qn);
		} else {
			printf("QueryExtension(?)\n");
		}
		push_pend(st, op, 0xfe, qn); /* mark for ext registration */
	} else if (name) {
		printf("%s", name);
		if (e)
			printf(".%u", aux);
		printf(" len=%u", len);
		note_fds(pb);
		printf("\n");
		push_pend(st, op, exti, NULL);
	} else {
		printf("req op=%u aux=%u len=%u", op, aux, len);
		note_fds(pb);
		printf(" [");
		for (uint32_t i = 4; i + 4 <= len && i < 36; i += 4)
			printf("%s%08x", i > 4 ? " " : "", rd32(st, b + i));
		printf("%s]\n", len > 36 ? "..." : "");
		push_pend(st, op, exti, NULL);
	}
}

static void dump_ev(struct x11_state *st, struct pbuf *pb,
		    const uint8_t *b, uint32_t len)
{
	uint8_t t = b[0] & 0x7f;
	prefix(st, DIR_EV);

	if (t == 1) { /* reply */
		uint16_t seq = rd16(st, b + 2);
		struct pending *p = find_pend(st, seq);
		const char *rn = "?";
		if (p) {
			struct ext *e = p->ext != 0xff && p->ext != 0xfe
				? &st->exts[p->ext] : NULL;
			rn = e ? e->name : req_names[p->op];
			if (!rn)
				rn = "req";
		}
		printf("%s reply seq=%u len=%u", rn, seq, len);
		note_fds(pb);
		/* QueryExtension reply: register extension */
		if (p && p->ext == 0xfe && len >= 32 && st->next < 32 && b[8]) {
			struct ext *e = &st->exts[st->next++];
			e->major = b[9];
			e->fev = b[10];
			e->ferr = b[11];
			snprintf(e->name, sizeof(e->name), "%s",
				 p->qname[0] ? p->qname : "ext");
		}
		if (p && p->op == 99 /* ListExtensions */ && len > 32) {
			/* u8 count @1 already printed; names list after 32B
			 * header: each = u8 len + bytes */
			const uint8_t *q = b + 32, *end = b + len;
			uint8_t n = b[1];
			printf(" [");
			for (int i = 0; i < n && q < end; i++) {
				uint8_t l = *q++;
				printf("%s%.*s", i ? ", " : "", (int)l, q);
				q += l;
			}
			printf("]");
		}
		printf("\n");
	} else if (t == 0) { /* error */
		uint8_t code = b[1];
		uint16_t seq = rd16(st, b + 2);
		const char *en = NULL;
		struct ext *e = NULL;
		if (code < sizeof(err_names) / sizeof(err_names[0]))
			en = err_names[code];
		if (!en) {
			for (int i = 0; i < st->next; i++)
				if (st->exts[i].ferr &&
				    code >= st->exts[i].ferr &&
				    (!e || st->exts[i].ferr > e->ferr))
					e = &st->exts[i];
			en = e ? e->name : "Error";
		}
		printf("Error %s.%u seq=%u\n", en ? en : "?", code, seq);
	} else { /* event */
		const char *en = NULL;
		struct ext *e = NULL;
		if (t < sizeof(ev_names) / sizeof(ev_names[0]))
			en = ev_names[t];
		if (!en) {
			for (int i = 0; i < st->next; i++)
				if (st->exts[i].fev && t >= st->exts[i].fev &&
				    (!e || st->exts[i].fev > e->fev))
					e = &st->exts[i];
			if (e)
				en = e->name;
		}
		uint16_t seq = rd16(st, b + 2);
		if (t == 35 && len >= 12) /* GenericEvent: ext major in b[1] */
			if ((e = ext_by_major(st, b[1])))
				en = e->name;
		if (e)
			printf("%s.ev%u seq=%u\n", en, t - e->fev, seq);
		else
			printf("%s seq=%u\n", en ? en : "Event", seq);
	}
}

/* parse one unit; returns bytes consumed or 0 if incomplete */
static size_t parse_unit(struct x11_state *st, int dir)
{
	struct pbuf *pb = &st->pb[dir];

	if (pb->phase == 0) {
		size_t n = dir == DIR_REQ ? setup_req(st, pb)
					  : setup_ev(st, pb);
		if (n) {
			pb->phase = 1;
			return n;
		}
		return 0;
	}

	if (dir == DIR_REQ) {
		if (pb->len < 4)
			return 0;
		uint16_t l = rd16(st, pb->data + 2);
		size_t total;
		if (l == 0) { /* BigRequests extended length */
			if (pb->len < 8)
				return 0;
			total = (size_t)rd32(st, pb->data + 4) * 4;
		} else {
			total = (size_t)l * 4;
		}
		if (total < 4 || pb->len < total)
			return 0;
		dump_req(st, pb, pb->data, (uint32_t)total);
		return total;
	}

	/* events direction */
	uint8_t t = pb->data[0] & 0x7f;
	size_t total = 32;
	if (t == 1) {
		if (pb->len < 8)
			return 0;
		total = 32 + (size_t)rd32(st, pb->data + 4) * 4;
	}
	if (t == 35) { /* GenericEvent carries its own length too */
		if (pb->len < 8)
			return 0;
		uint32_t el = rd32(st, pb->data + 4);
		total = 32 + (size_t)el * 4;
	}
	if (pb->len < total)
		return 0;
	dump_ev(st, pb, pb->data, (uint32_t)total);
	return total;
}

struct x11_state *x11_new(int conn_id)
{
	struct x11_state *st = calloc(1, sizeof(*st));
	if (!st) {
		perror("calloc");
		exit(1);
	}
	st->conn_id = conn_id;
	st->order = 'l';
	st->ph = st->pt = 0;
	return st;
}

void x11_free(struct x11_state *st)
{
	if (!st)
		return;
	for (int d = 0; d < 2; d++)
		free(st->pb[d].data);
	free(st);
}

void x11_feed(struct x11_state *st, int dir, const uint8_t *data,
	      size_t len, const int *fds, int nfds)
{
	(void)fds;
	struct pbuf *pb = &st->pb[dir];

	if (pb->len + len > pb->cap) {
		pb->cap = (pb->cap + len) * 2 + 4096;
		pb->data = xrealloc(pb->data, pb->cap);
	}
	memcpy(pb->data + pb->len, data, len);
	pb->len += len;
	pb->pending_fds += nfds;

	for (;;) {
		size_t n = parse_unit(st, dir);
		if (!n)
			break;
		pb->len -= n;
		memmove(pb->data, pb->data + n, pb->len);
	}
	fflush(stdout);
}
