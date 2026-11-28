#define _GNU_SOURCE

#include "dbus_proxy.h"
#include "dbus_wire.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define PORTAL_NAME "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define FC_IFACE "org.freedesktop.portal.FileChooser"
#define REQ_IFACE "org.freedesktop.portal.Request"
#define IMPL_FC_IFACE "org.freedesktop.impl.portal.FileChooser"
#define OWNER_MATCH "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.freedesktop.portal.Desktop'"

#define RX_CHUNK 65536
#define SASL_LINE_MAX 8192
#define RX_LIMIT (66u * 1024u * 1024u)
#define FIFO_MAX 1024
#define SCM_MAX_FDS 253
#define PRIV_TIMEOUT_MS 3000
#define PRIV_RETRY_MS 20

enum { PRIV_OFF, PRIV_WAITBUS, PRIV_AUTH, PRIV_HELLO, PRIV_READY, PRIV_FAILED };

struct dbus_chunk {
	struct dbus_chunk *next;
	size_t off, len;
	int *fds;
	int nfds, fd_sent;
	uint8_t data[];
};

struct picker_entry {
	struct picker_entry *next;
	int is_cancel;
	size_t nuris;
	char **uris;
};

struct pending_req {
	struct pending_req *next;
	struct dbus_client *client;
	char req_path[700];
	char sender[256];
	uint32_t serial;
	int sent;
	uint8_t *call;
	size_t call_len;
};

struct dbus_client {
	struct dbus_client *next;
	int cfd, ufd;
	int u_connecting;
	int dead;
	int cfd_eof, ufd_eof;

	uint8_t *crx;
	size_t crx_len, crx_cap;
	uint8_t *urx;
	size_t urx_len, urx_cap;

	int c_nul, c_sasl_done, sasl_saw_ok, u_sasl_done;
	unsigned sasl_pending;

	int *cfifo;
	size_t cfifo_n, cfifo_cap;
	int *ufifo;
	size_t ufifo_n, ufifo_cap;

	struct dbus_chunk *cq_h, *cq_t;
	struct dbus_chunk *uq_h, *uq_t;

	char unique_name[256];
	uint32_t hello_serial, gno_serial;
	uint32_t synth_serial;
};

struct dbus_proxy {
	int listen_fd;
	char listen_path[128];
	char address[192];
	char up_path[256];
	int up_abstract;
	char wayland_display[256];
	int verbose;

	int watch_fd;
	int watch_connecting;
	int watch_bin;
	uint8_t *wrx;
	size_t wrx_len, wrx_cap;
	uint8_t *wtx;
	size_t wtx_len, wtx_cap;
	char portal_owner[256];

	struct dbus_client *clients;

	struct picker_entry *pk_h, *pk_t;
	unsigned token_seq;

	char priv_dir[192];
	char priv_bus[224];
	char priv_impl[256];
	int priv_dir_made;
	pid_t priv_pid;
	int priv_fd;
	int priv_connecting;
	uint8_t *prx;
	size_t prx_len, prx_cap;
	uint8_t *ptx;
	size_t ptx_len, ptx_cap;
	int priv_state;
	int priv_ready;
	long priv_start_ms;
	uint32_t priv_serial;
	uint32_t priv_hello_serial;
	struct pending_req *reqs;
};

static long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void cstr(char *d, size_t cap, const char *s)
{
	size_t n;
	if (!cap)
		return;
	if (!s)
		s = "";
	n = strlen(s);
	if (n >= cap)
		n = cap - 1;
	memcpy(d, s, n);
	d[n] = 0;
}

static int bufput(uint8_t **b, size_t *len, size_t *cap, const void *d, size_t n)
{
	if (*len + n > *cap) {
		size_t nc = *cap ? *cap : 4096;
		void *p;
		while (nc < *len + n)
			nc *= 2;
		p = realloc(*b, nc);
		if (!p)
			return -1;
		*b = p;
		*cap = nc;
	}
	memcpy(*b + *len, d, n);
	*len += n;
	return 0;
}

static void pjoin(char *out, size_t cap, const char *dir, const char *leaf)
{
	size_t n = strlen(dir), m;
	if (n > cap - 1)
		n = cap - 1;
	memcpy(out, dir, n);
	if (n < cap - 1)
		out[n++] = '/';
	m = strlen(leaf);
	if (m > cap - 1 - n)
		m = cap - 1 - n;
	memcpy(out + n, leaf, m);
	out[n + m] = 0;
}

static ssize_t find_crlf(const uint8_t *b, size_t pos, size_t len)
{
	size_t i;
	for (i = pos; i + 1 < len; i++)
		if (b[i] == '\r' && b[i + 1] == '\n')
			return (ssize_t)i;
	return -1;
}

static struct dbus_chunk *chunk_new(const void *d, size_t len, int *fds, int nfds)
{
	struct dbus_chunk *c = malloc(sizeof(*c) + len);
	if (!c) {
		int i;
		for (i = 0; i < nfds; i++)
			close(fds[i]);
		free(fds);
		return NULL;
	}
	c->next = NULL;
	c->off = 0;
	c->len = len;
	c->fds = fds;
	c->nfds = nfds;
	c->fd_sent = 0;
	memcpy(c->data, d, len);
	return c;
}

static void chunk_free(struct dbus_chunk *c)
{
	int i;
	for (i = 0; i < c->nfds; i++)
		close(c->fds[i]);
	free(c->fds);
	free(c);
}

static void enqueue(struct dbus_chunk **h, struct dbus_chunk **t,
		    struct dbus_chunk *c)
{
	if (!c)
		return;
	if (*t)
		(*t)->next = c;
	else
		*h = c;
	*t = c;
}

static int send_queue(int fd, struct dbus_chunk **h, struct dbus_chunk **t)
{
	while (*h) {
		struct dbus_chunk *c = *h;
		struct msghdr m;
		struct iovec io;
		char ctl[CMSG_SPACE(SCM_MAX_FDS * sizeof(int))];
		ssize_t r;

		memset(&m, 0, sizeof(m));
		io.iov_base = c->data + c->off;
		io.iov_len = c->len - c->off;
		m.msg_iov = &io;
		m.msg_iovlen = 1;
		if (c->fd_sent < c->nfds) {
			struct cmsghdr *cm;
			int batch = c->nfds - c->fd_sent;
			if (batch > SCM_MAX_FDS)
				batch = SCM_MAX_FDS;
			m.msg_control = ctl;
			m.msg_controllen = CMSG_SPACE((size_t)batch * sizeof(int));
			cm = CMSG_FIRSTHDR(&m);
			cm->cmsg_level = SOL_SOCKET;
			cm->cmsg_type = SCM_RIGHTS;
			cm->cmsg_len = CMSG_LEN((size_t)batch * sizeof(int));
			memcpy(CMSG_DATA(cm), c->fds + c->fd_sent,
			       (size_t)batch * sizeof(int));
		}
		r = sendmsg(fd, &m, MSG_DONTWAIT | MSG_NOSIGNAL);
		if (r < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return 0;
			return -1;
		}
		if (c->fd_sent < c->nfds) {
			c->fd_sent = c->nfds;
			free(c->fds);
			c->fds = NULL;
			c->nfds = 0;
			c->fd_sent = 0;
		}
		c->off += (size_t)r;
		if (c->off == c->len) {
			*h = c->next;
			if (!*h)
				*t = NULL;
			chunk_free(c);
		}
	}
	return 0;
}

static int tx_drain(int fd, uint8_t **b, size_t *len, size_t *cap)
{
	size_t off = 0;
	(void)cap;
	while (off < *len) {
		ssize_t r = send(fd, *b + off, *len - off,
				 MSG_NOSIGNAL | MSG_DONTWAIT);
		if (r < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			return -1;
		}
		if (!r)
			break;
		off += (size_t)r;
	}
	if (off) {
		memmove(*b, *b + off, *len - off);
		*len -= off;
	}
	return 0;
}

static int side_read(int fd, uint8_t **rx, size_t *rx_len, size_t *rx_cap,
		     int **fifo, size_t *fifo_n, size_t *fifo_cap, int *eof)
{
	for (;;) {
		uint8_t tmp[RX_CHUNK];
		char ctl[CMSG_SPACE(SCM_MAX_FDS * sizeof(int))];
		struct iovec io;
		struct msghdr m;
		struct cmsghdr *cm;
		ssize_t r;

		memset(&m, 0, sizeof(m));
		io.iov_base = tmp;
		io.iov_len = sizeof(tmp);
		m.msg_iov = &io;
		m.msg_iovlen = 1;
		m.msg_control = ctl;
		m.msg_controllen = sizeof(ctl);
		r = recvmsg(fd, &m, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
		if (r < 0) {
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return 0;
			return -1;
		}
		if (!r) {
			*eof = 1;
			return 0;
		}
		if (bufput(rx, rx_len, rx_cap, tmp, (size_t)r))
			return -1;
		if (*rx_len > RX_LIMIT)
			return -1;
		for (cm = CMSG_FIRSTHDR(&m); cm; cm = CMSG_NXTHDR(&m, cm)) {
			size_t cnt, i;
			const int *fds;
			if (cm->cmsg_level != SOL_SOCKET ||
			    cm->cmsg_type != SCM_RIGHTS)
				continue;
			cnt = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
			fds = (const int *)CMSG_DATA(cm);
			if (*fifo_n + cnt > FIFO_MAX)
				return -1;
			if (*fifo_n + cnt > *fifo_cap) {
				size_t nc = *fifo_cap ? *fifo_cap : 8;
				int *p;
				while (nc < *fifo_n + cnt)
					nc *= 2;
				p = realloc(*fifo, nc * sizeof(int));
				if (!p) {
					for (i = 0; i < cnt; i++)
						close(fds[i]);
					return -1;
				}
				*fifo = p;
				*fifo_cap = nc;
			}
			memcpy(*fifo + *fifo_n, fds, cnt * sizeof(int));
			*fifo_n += cnt;
		}
	}
}

static int *fifo_take(int **f, size_t *n, size_t nf)
{
	int *out = NULL;
	if (nf > *n)
		return NULL;
	if (nf) {
		out = malloc(nf * sizeof(int));
		if (!out)
			return NULL;
		memcpy(out, *f, nf * sizeof(int));
		memmove(*f, *f + nf, (*n - nf) * sizeof(int));
		*n -= nf;
	}
	return out;
}

static int unix_addr(struct sockaddr_un *un, const char *path, int abstract,
		     socklen_t *len)
{
	size_t n = strlen(path);
	memset(un, 0, sizeof(*un));
	un->sun_family = AF_UNIX;
	if (abstract) {
		if (n + 1 > sizeof(un->sun_path))
			return -1;
		un->sun_path[0] = '\0';
		memcpy(un->sun_path + 1, path, n);
		*len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
	} else {
		if (n + 1 > sizeof(un->sun_path))
			return -1;
		memcpy(un->sun_path, path, n + 1);
		*len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + n + 1);
	}
	return 0;
}

static int connect_unix(const char *path, int abstract, int *connecting)
{
	struct sockaddr_un un;
	socklen_t len;
	int fd, r;

	*connecting = 0;
	if (unix_addr(&un, path, abstract, &len))
		return -1;
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0)
		return -1;
	r = connect(fd, (struct sockaddr *)&un, len);
	if (r < 0 && errno != EINPROGRESS) {
		close(fd);
		return -1;
	}
	*connecting = r < 0;
	return fd;
}

static int check_connected(int fd)
{
	int e = 0;
	socklen_t l = sizeof(e);
	if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l) || e)
		return -1;
	return 0;
}

static void sasl_preamble(uint8_t **b, size_t *len, size_t *cap)
{
	static const char hx[] = "0123456789abcdef";
	char uid[16], hex[40], line[256];
	size_t i, n;

	snprintf(uid, sizeof(uid), "%u", (unsigned)geteuid());
	n = strlen(uid);
	for (i = 0; i < n; i++) {
		hex[i * 2] = hx[(unsigned char)uid[i] >> 4];
		hex[i * 2 + 1] = hx[(unsigned char)uid[i] & 15];
	}
	hex[n * 2] = 0;
	bufput(b, len, cap, "\0", 1);
	snprintf(line, sizeof(line), "AUTH EXTERNAL %s\r\nBEGIN\r\n", hex);
	bufput(b, len, cap, line, strlen(line));
}

static void check_sasl(struct dbus_client *c)
{
	if (!c->u_sasl_done && c->c_sasl_done && c->sasl_saw_ok &&
	    !c->sasl_pending)
		c->u_sasl_done = 1;
}

static const char *portal_sender(struct dbus_proxy *p, const char *dest,
				 char *buf, size_t cap)
{
	if (p->portal_owner[0])
		return p->portal_owner;
	if (dest && dest[0] == ':') {
		cstr(buf, cap, dest);
		return buf;
	}
	return PORTAL_NAME;
}

static int is_portal_dest(const struct dbus_proxy *p, const char *dest)
{
	return !strcmp(dest, PORTAL_NAME) ||
	       (p->portal_owner[0] && !strcmp(dest, p->portal_owner));
}

static struct pending_req *req_find(struct dbus_proxy *p,
				    struct dbus_client *c, const char *path)
{
	struct pending_req *r;
	for (r = p->reqs; r; r = r->next)
		if (r->client == c && !strcmp(r->req_path, path))
			return r;
	return NULL;
}

static struct pending_req *req_by_serial(struct dbus_proxy *p, uint32_t serial)
{
	struct pending_req *r;
	for (r = p->reqs; r; r = r->next)
		if (r->serial == serial)
			return r;
	return NULL;
}

static void req_remove(struct dbus_proxy *p, struct pending_req *r)
{
	struct pending_req **pp = &p->reqs;
	while (*pp) {
		if (*pp == r) {
			*pp = r->next;
			free(r->call);
			free(r);
			return;
		}
		pp = &(*pp)->next;
	}
}

static void picker_free(struct picker_entry *e)
{
	size_t i;
	for (i = 0; i < e->nuris; i++)
		free(e->uris[i]);
	free(e->uris);
	free(e);
}

static struct picker_entry *picker_pop(struct dbus_proxy *p)
{
	struct picker_entry *e = p->pk_h;
	if (!e)
		return NULL;
	p->pk_h = e->next;
	if (!p->pk_h)
		p->pk_t = NULL;
	e->next = NULL;
	return e;
}

static void client_send(struct dbus_client *c, const void *d, size_t len)
{
	enqueue(&c->cq_h, &c->cq_t, chunk_new(d, len, NULL, 0));
}

static void client_send_buf(struct dbus_client *c, struct dbus_buf *b)
{
	if (!b->error && b->len)
		client_send(c, b->data, b->len);
}

static void priv_queue(struct dbus_proxy *p, const void *d, size_t len)
{
	if (!bufput(&p->ptx, &p->ptx_len, &p->ptx_cap, d, len) &&
	    p->priv_fd >= 0 && !p->priv_connecting)
		tx_drain(p->priv_fd, &p->ptx, &p->ptx_len, &p->ptx_cap);
}

static void req_fail(struct dbus_proxy *p, struct pending_req *r)
{
	struct dbus_client *c = r->client;
	if (c) {
		struct dbus_buf b;
		dbus_buf_init(&b);
		if (!dbus_build_request_response_uris(
			    &b, 0x70000000u + ++c->synth_serial,
			    c->unique_name[0] ? c->unique_name : NULL,
			    r->sender, r->req_path, 2, NULL, 0))
			client_send_buf(c, &b);
		dbus_buf_free(&b);
	}
	req_remove(p, r);
}

static void priv_fail(struct dbus_proxy *p)
{
	if (p->priv_fd >= 0) {
		close(p->priv_fd);
		p->priv_fd = -1;
	}
	p->priv_connecting = 0;
	p->priv_state = PRIV_FAILED;
	p->priv_ready = 0;
	if (p->priv_pid > 0) {
		kill(-p->priv_pid, SIGTERM);
		kill(p->priv_pid, SIGTERM);
	}
	while (p->reqs)
		req_fail(p, p->reqs);
}

static void priv_flush(struct dbus_proxy *p)
{
	struct pending_req *r;
	for (r = p->reqs; r; r = r->next) {
		if (r->sent)
			continue;
		if (!bufput(&p->ptx, &p->ptx_len, &p->ptx_cap, r->call,
			    r->call_len))
			r->sent = 1;
	}
	if (p->priv_fd >= 0 && !p->priv_connecting)
		tx_drain(p->priv_fd, &p->ptx, &p->ptx_len, &p->ptx_cap);
}

static void priv_handshake(struct dbus_proxy *p)
{
	struct dbus_buf b;
	sasl_preamble(&p->ptx, &p->ptx_len, &p->ptx_cap);
	dbus_buf_init(&b);
	p->priv_hello_serial = ++p->priv_serial;
	if (!dbus_build_hello(&b, p->priv_hello_serial))
		bufput(&p->ptx, &p->ptx_len, &p->ptx_cap, b.data, b.len);
	dbus_buf_free(&b);
	p->priv_state = PRIV_AUTH;
	tx_drain(p->priv_fd, &p->ptx, &p->ptx_len, &p->ptx_cap);
}

static void priv_process(struct dbus_proxy *p)
{
	size_t pos = 0;
	while (pos < p->prx_len && p->priv_state != PRIV_FAILED) {
		if (p->priv_state == PRIV_AUTH) {
			ssize_t e = find_crlf(p->prx, pos, p->prx_len);
			size_t ll;
			if (e < 0)
				break;
			ll = (size_t)e + 2 - pos;
			if (ll >= 3 && !memcmp(p->prx + pos, "OK ", 3))
				p->priv_state = PRIV_HELLO;
			else if (ll >= 5 && (!memcmp(p->prx + pos, "ERROR", 5) ||
					     !memcmp(p->prx + pos, "REJEC", 5))) {
				priv_fail(p);
				return;
			}
			pos += ll;
			continue;
		}
		if (p->priv_state != PRIV_HELLO && p->priv_state != PRIV_READY)
			break;
		{
			size_t total;
			int r = dbus_msg_peek_len(p->prx + pos,
						  p->prx_len - pos, &total);
			struct dbus_hdr h;
			struct pending_req *req;
			if (r <= 0) {
				if (r < 0)
					priv_fail(p);
				break;
			}
			if (dbus_msg_parse_header(p->prx + pos, total, &h)) {
				priv_fail(p);
				return;
			}
			if (h.type == 2 && h.reply_serial == p->priv_hello_serial) {
				p->priv_state = PRIV_READY;
				p->priv_ready = 1;
				priv_flush(p);
			} else if (h.type == 3 &&
				   h.reply_serial == p->priv_hello_serial) {
				priv_fail(p);
				return;
			} else if (h.type == 2 &&
				   (req = req_by_serial(p, h.reply_serial))) {
				struct dbus_client *c = req->client;
				if (c) {
					struct dbus_buf b;
					dbus_buf_init(&b);
					if (dbus_build_request_response_from_impl(
						    &b, 0x70000000u +
							    ++c->synth_serial,
						    c->unique_name[0]
							    ? c->unique_name
							    : NULL,
						    req->sender, req->req_path,
						    p->prx + pos, total, &h))
						if (dbus_build_request_response_uris(
							    &b,
							    0x70000000u +
								    ++c->synth_serial,
							    c->unique_name[0]
								    ? c->unique_name
								    : NULL,
							    req->sender,
							    req->req_path, 2,
							    NULL, 0))
							b.error = 1;
					client_send_buf(c, &b);
					dbus_buf_free(&b);
				}
				req_remove(p, req);
			} else if (h.type == 3 &&
				   (req = req_by_serial(p, h.reply_serial))) {
				req_fail(p, req);
			}
			pos += total;
		}
	}
	if (pos) {
		memmove(p->prx, p->prx + pos, p->prx_len - pos);
		p->prx_len -= pos;
	}
}

static int file_exists(const char *path)
{
	struct stat st;
	return !stat(path, &st) && S_ISREG(st.st_mode);
}

static int split_dirs(const char *val, const char *deff, const char *suffix,
		      char (*out)[PATH_MAX], int max)
{
	int n = 0;
	if (!val || !*val)
		val = deff;
	if (!val)
		return 0;
	while (*val && n < max) {
		const char *c = strchr(val, ':');
		size_t len = c ? (size_t)(c - val) : strlen(val);
		if (len)
			snprintf(out[n++], PATH_MAX, "%.*s%s", (int)len, val,
				 suffix);
		val = c ? c + 1 : val + len;
	}
	return n;
}

static int portal_dirs(char (*out)[PATH_MAX], int max)
{
	int n = 0;
	const char *e = getenv("XDG_DATA_HOME");
	if (e && *e)
		snprintf(out[n++], PATH_MAX, "%s/xdg-desktop-portal/portals", e);
	else {
		e = getenv("HOME");
		if (e && *e)
			snprintf(out[n++], PATH_MAX,
				 "%s/.local/share/xdg-desktop-portal/portals",
				 e);
	}
	n += split_dirs(getenv("XDG_DATA_DIRS"), "/usr/local/share:/usr/share",
			"/xdg-desktop-portal/portals", out + n, max - n);
	return n;
}

static int service_dirs(char (*out)[PATH_MAX], int max)
{
	int n = 0;
	const char *e = getenv("XDG_DATA_HOME");
	if (e && *e)
		snprintf(out[n++], PATH_MAX, "%s/dbus-1/services", e);
	else {
		e = getenv("HOME");
		if (e && *e)
			snprintf(out[n++], PATH_MAX,
				 "%s/.local/share/dbus-1/services", e);
	}
	n += split_dirs(getenv("XDG_DATA_DIRS"), "/usr/local/share:/usr/share",
			"/dbus-1/services", out + n, max - n);
	return n;
}

static void copy_services(const char *srcdir, const char *dstdir)
{
	DIR *d = opendir(srcdir);
	struct dirent *de;
	char sp[PATH_MAX], dp[PATH_MAX], line[4096];
	if (!d)
		return;
	while ((de = readdir(d))) {
		const char *nm = de->d_name;
		size_t l = strlen(nm);
		int ok;
		FILE *in, *o;
		if (l <= 8 || strcmp(nm + l - 8, ".service"))
			continue;
		ok = !strncmp(nm, "org.freedesktop.impl.portal.desktop.", 36) ||
		     !strcmp(nm, "org.gnome.Nautilus.service");
		if (!ok)
			continue;
		pjoin(dp, sizeof(dp), dstdir, nm);
		if (file_exists(dp))
			continue;
		pjoin(sp, sizeof(sp), srcdir, nm);
		in = fopen(sp, "r");
		if (!in)
			continue;
		o = fopen(dp, "w");
		if (!o) {
			fclose(in);
			continue;
		}
		while (fgets(line, sizeof(line), in))
			if (strncmp(line, "SystemdService=", 15))
				fputs(line, o);
		fclose(in);
		fclose(o);
	}
	closedir(d);
}

static int find_portals_conf(char *out, size_t cap)
{
	char dirs[32][PATH_MAX], desk[512], buf[PATH_MAX];
	int nd = 0, i;
	const char *e = getenv("XDG_CONFIG_HOME");

	if (e && *e)
		snprintf(dirs[nd++], PATH_MAX, "%s/xdg-desktop-portal", e);
	else {
		e = getenv("HOME");
		if (e && *e)
			snprintf(dirs[nd++], PATH_MAX,
				 "%s/.config/xdg-desktop-portal", e);
	}
	nd += split_dirs(getenv("XDG_CONFIG_DIRS"), "/etc/xdg",
			 "/xdg-desktop-portal", dirs + nd, 32 - nd);
	nd += split_dirs(getenv("XDG_DATA_DIRS"), "/usr/local/share:/usr/share",
			 "/xdg-desktop-portal", dirs + nd, 32 - nd);
	desk[0] = 0;
	e = getenv("XDG_CURRENT_DESKTOP");
	if (e && *e) {
		size_t k;
		for (k = 0; e[k] && k < sizeof(desk) - 1; k++)
			desk[k] = (char)tolower((unsigned char)e[k]);
		desk[k] = 0;
	}
	for (i = 0; i < nd; i++) {
		const char *d = desk;
		while (*d) {
			const char *c = strchr(d, ':');
			size_t len = c ? (size_t)(c - d) : strlen(d);
			if (len) {
				char leaf[300];
				if (len > 200)
					len = 200;
				snprintf(leaf, sizeof(leaf),
					 "%.*s-portals.conf", (int)len, d);
				pjoin(buf, sizeof(buf), dirs[i], leaf);
				if (file_exists(buf)) {
					cstr(out, cap, buf);
					return 0;
				}
			}
			d = c ? c + 1 : d + len;
		}
		pjoin(buf, sizeof(buf), dirs[i], "portals.conf");
		if (file_exists(buf)) {
			cstr(out, cap, buf);
			return 0;
		}
	}
	return -1;
}

static void trim(char **s, size_t *len)
{
	while (*len && isspace((unsigned char)(*s)[0])) {
		(*s)++;
		(*len)--;
	}
	while (*len && isspace((unsigned char)(*s)[*len - 1]))
		(*len)--;
}

static int parse_preferred(const char *path, char (*names)[128], int max)
{
	FILE *f = fopen(path, "r");
	char line[1024], fc_val[1024] = "", def_val[1024] = "";
	int inpref = 0, n = 0;
	const char *val;

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		char *s = line, *eq;
		while (isspace((unsigned char)*s))
			s++;
		if (*s == '[') {
			inpref = !strncmp(s, "[preferred]", 11);
			continue;
		}
		if (!inpref)
			continue;
		eq = strchr(s, '=');
		if (!eq)
			continue;
		*eq = 0;
		{
			char *k = s, *v = eq + 1;
			size_t kl = strlen(k), vl = strlen(v);
			trim(&k, &kl);
			k[kl] = 0;
			trim(&v, &vl);
			v[vl] = 0;
			if (!strcmp(k, "org.freedesktop.impl.portal.FileChooser"))
				cstr(fc_val, sizeof(fc_val), v);
			else if (!strcmp(k, "default"))
				cstr(def_val, sizeof(def_val), v);
		}
	}
	fclose(f);
	val = fc_val[0] ? fc_val : def_val;
	while (*val && n < max) {
		const char *c = strchr(val, ';');
		char *s = (char *)val;
		size_t len = c ? (size_t)(c - val) : strlen(val);
		trim(&s, &len);
		if (len && len < 128) {
			memcpy(names[n], s, len);
			names[n][len] = 0;
			n++;
		}
		val = c ? c + 1 : val + strlen(val);
	}
	return n;
}

static int token_has(const char *list, const char *tok)
{
	size_t tl = strlen(tok);
	while (*list) {
		const char *c = strchr(list, ';');
		char *s = (char *)list;
		size_t len = c ? (size_t)(c - list) : strlen(list);
		trim(&s, &len);
		if (len == tl && !memcmp(s, tok, tl))
			return 1;
		list = c ? c + 1 : list + strlen(list);
	}
	return 0;
}

static int portal_parse(const char *path, char *dbus_name, size_t cap,
			int *has_fc)
{
	FILE *f = fopen(path, "r");
	char line[1024];
	*has_fc = 0;
	dbus_name[0] = 0;
	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "DBusName=", 9)) {
			char *v = line + 9;
			size_t l = strlen(v);
			trim(&v, &l);
			v[l] = 0;
			cstr(dbus_name, cap, v);
		} else if (!strncmp(line, "Interfaces=", 11)) {
			char *v = line + 11;
			size_t l = strlen(v);
			trim(&v, &l);
			v[l] = 0;
			if (token_has(v, IMPL_FC_IFACE))
				*has_fc = 1;
		}
	}
	fclose(f);
	return dbus_name[0] ? 0 : -1;
}

static int service_present(const char *services_dir, const char *dbus_name)
{
	char leaf[300], sp[PATH_MAX];
	snprintf(leaf, sizeof(leaf), "%.280s.service", dbus_name);
	pjoin(sp, sizeof(sp), services_dir, leaf);
	return file_exists(sp);
}

static int try_named_portal(struct dbus_proxy *p, const char *services_dir,
			    const char *name)
{
	char dirs[24][PATH_MAX], pf[PATH_MAX], dn[256], leaf[300];
	int nd = portal_dirs(dirs, 24), i, has_fc;
	snprintf(leaf, sizeof(leaf), "%.280s.portal", name);
	for (i = 0; i < nd; i++) {
		pjoin(pf, sizeof(pf), dirs[i], leaf);
		if (!file_exists(pf))
			continue;
		if (portal_parse(pf, dn, sizeof(dn), &has_fc) || !has_fc)
			return 0;
		if (!service_present(services_dir, dn))
			return 0;
		cstr(p->priv_impl, sizeof(p->priv_impl), dn);
		return 1;
	}
	return 0;
}

struct cand {
	char name[128];
	char dbus[256];
};

static int cand_cmp(const void *a, const void *b)
{
	return strcmp(((const struct cand *)a)->name,
		      ((const struct cand *)b)->name);
}

static int collect_portals(const char *services_dir, struct cand *out, int max)
{
	char dirs[24][PATH_MAX], seen[64][128];
	int nd = portal_dirs(dirs, 24), n = 0, nseen = 0, i;

	for (i = 0; i < nd && n < max; i++) {
		DIR *d = opendir(dirs[i]);
		struct dirent *de;
		if (!d)
			continue;
		while ((de = readdir(d)) && n < max) {
			const char *nm = de->d_name;
			size_t l = strlen(nm), bl;
			char pf[PATH_MAX], dn[256], base[128];
			int has_fc, j, dup = 0;
			if (l <= 7 || strcmp(nm + l - 7, ".portal"))
				continue;
			bl = l - 7;
			if (bl >= sizeof(base))
				continue;
			memcpy(base, nm, bl);
			base[bl] = 0;
			for (j = 0; j < nseen; j++)
				if (!strcmp(seen[j], base))
					dup = 1;
			if (dup)
				continue;
			if (nseen < 64)
				cstr(seen[nseen++], 128, base);
			pjoin(pf, sizeof(pf), dirs[i], nm);
			if (portal_parse(pf, dn, sizeof(dn), &has_fc) || !has_fc)
				continue;
			if (!service_present(services_dir, dn))
				continue;
			cstr(out[n].name, sizeof(out[n].name), base);
			cstr(out[n].dbus, sizeof(out[n].dbus), dn);
			n++;
		}
		closedir(d);
	}
	qsort(out, (size_t)n, sizeof(*out), cand_cmp);
	return n;
}

static int pick_portal(struct dbus_proxy *p, const char *services_dir,
		       const char *const *pref)
{
	struct cand c[64];
	int n = collect_portals(services_dir, c, 64), i, j;
	if (pref)
		for (j = 0; pref[j]; j++)
			for (i = 0; i < n; i++)
				if (!strcmp(c[i].name, pref[j])) {
					cstr(p->priv_impl, sizeof(p->priv_impl),
					     c[i].dbus);
					return 1;
				}
	if (n) {
		cstr(p->priv_impl, sizeof(p->priv_impl), c[0].dbus);
		return 1;
	}
	return 0;
}

static int resolve_impl(struct dbus_proxy *p, const char *services_dir)
{
	char conf[PATH_MAX], names[32][128];
	int nn = 0, i;
	static const char *const pref[] = { "gnome", "kde", "gtk", NULL };

	if (!find_portals_conf(conf, sizeof(conf)))
		nn = parse_preferred(conf, names, 32);
	for (i = 0; i < nn; i++) {
		if (!strcmp(names[i], "none"))
			continue;
		if (!strcmp(names[i], "*")) {
			if (pick_portal(p, services_dir, NULL))
				return 0;
			continue;
		}
		if (try_named_portal(p, services_dir, names[i]))
			return 0;
	}
	return pick_portal(p, services_dir, pref) ? 0 : -1;
}

static int write_session_conf(const char *dir)
{
	char cf[PATH_MAX];
	FILE *f;
	snprintf(cf, sizeof(cf), "%s/session.conf", dir);
	f = fopen(cf, "w");
	if (!f)
		return -1;
	fprintf(f,
		"<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus "
		"Configuration 1.0//EN\" "
		"\"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
		"<busconfig>\n"
		"  <type>session</type>\n"
		"  <listen>unix:path=%s/bus</listen>\n"
		"  <servicedir>%s/services</servicedir>\n"
		"  <policy context=\"default\">\n"
		"    <allow send_destination=\"*\" eavesdrop=\"true\"/>\n"
		"    <allow eavesdrop=\"true\"/>\n"
		"    <allow own=\"*\"/>\n"
		"  </policy>\n"
		"</busconfig>\n",
		dir, dir);
	return fclose(f);
}

static int priv_ensure_started(struct dbus_proxy *p)
{
	static unsigned counter;
	char dir[192], sd[224], busaddr[300], cf[PATH_MAX];
	pid_t pid;

	if (p->priv_state == PRIV_WAITBUS || p->priv_state == PRIV_AUTH ||
	    p->priv_state == PRIV_HELLO || p->priv_state == PRIV_READY)
		return 0;
	if (p->priv_state == PRIV_FAILED)
		return -1;

	snprintf(dir, sizeof(dir), "%s.portal.d", p->listen_path);
	if (strlen(dir) + 4 >= sizeof(((struct sockaddr_un *)0)->sun_path))
		snprintf(dir, sizeof(dir), "/tmp/wayluse-portal-%d-%u",
			 (int)getpid(), ++counter);
	snprintf(sd, sizeof(sd), "%s/services", dir);
	snprintf(cf, sizeof(cf), "%s/session.conf", dir);
	snprintf(busaddr, sizeof(busaddr), "unix:path=%s/bus", dir);

	if (mkdir(dir, 0700) && errno != EEXIST)
		goto fail;
	if (mkdir(sd, 0700) && errno != EEXIST)
		goto fail;
	cstr(p->priv_dir, sizeof(p->priv_dir), dir);
	snprintf(p->priv_bus, sizeof(p->priv_bus), "%s/bus", dir);
	p->priv_dir_made = 1;
	{
		char sdirs[24][PATH_MAX];
		int nd = service_dirs(sdirs, 24), i;
		for (i = 0; i < nd; i++)
			copy_services(sdirs[i], sd);
	}
	if (resolve_impl(p, sd))
		goto fail;
	if (write_session_conf(dir))
		goto fail;

	pid = fork();
	if (pid < 0)
		goto fail;
	if (!pid) {
		int dn;
		setpgid(0, 0);
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		if (getppid() == 1)
			_exit(1);
		dn = open("/dev/null", O_RDWR);
		if (dn >= 0) {
			dup2(dn, 0);
			dup2(dn, 1);
			if (!p->verbose)
				dup2(dn, 2);
			if (dn > 2)
				close(dn);
		}
		setenv("DBUS_SESSION_BUS_ADDRESS", busaddr, 1);
		if (p->wayland_display[0])
			setenv("WAYLAND_DISPLAY", p->wayland_display, 1);
		unsetenv("DISPLAY");
		unsetenv("XAUTHORITY");
		execlp("dbus-daemon", "dbus-daemon", "--config-file", cf,
		       "--nofork", (char *)NULL);
		_exit(127);
	}
	p->priv_pid = pid;
	p->priv_state = PRIV_WAITBUS;
	p->priv_start_ms = now_ms();
	return 0;
fail:
	p->priv_state = PRIV_FAILED;
	return -1;
}

static void priv_tick(struct dbus_proxy *p, long now)
{
	if (p->priv_state != PRIV_WAITBUS)
		return;
	if (now - p->priv_start_ms > PRIV_TIMEOUT_MS) {
		priv_fail(p);
		return;
	}
	if (p->priv_fd < 0 && !access(p->priv_bus, F_OK)) {
		int conn;
		p->priv_fd = connect_unix(p->priv_bus, 0, &conn);
		if (p->priv_fd >= 0) {
			p->priv_connecting = conn;
			if (!conn)
				priv_handshake(p);
		}
	}
}

static void handle_fc(struct dbus_proxy *p, struct dbus_client *c,
		      const struct dbus_hdr *h, const uint8_t *msg, size_t total,
		      int *mfds, int nfds)
{
	struct dbus_fc_call fc;
	struct dbus_buf b;
	char seg[320], tok[280], req_path[700], sbuf[256];
	const char *sender, *dest;
	struct picker_entry *e;
	size_t i;
	int ok = 0;

	for (i = 0; i < (size_t)nfds; i++)
		close(mfds[i]);
	free(mfds);

	memset(&fc, 0, sizeof(fc));
	dbus_parse_filechooser_call(msg, total, h, &fc);

	if (dbus_unique_to_request_segment(
		    c->unique_name[0] ? c->unique_name : NULL, seg, sizeof(seg)))
		strcpy(seg, "1_0");
	if (fc.has_handle_token && fc.handle_token[0]) {
		ok = 1;
		for (i = 0; fc.handle_token[i]; i++)
			if (!isalnum((unsigned char)fc.handle_token[i]) &&
			    fc.handle_token[i] != '_')
				ok = 0;
		if (ok)
			cstr(tok, sizeof(tok), fc.handle_token);
	}
	if (!ok)
		snprintf(tok, sizeof(tok), "wayluse_%u", ++p->token_seq);
	snprintf(req_path, sizeof(req_path), "%s/request/%s/%s", PORTAL_PATH,
		 seg, tok);
	sender = portal_sender(p, h->dest, sbuf, sizeof(sbuf));
	dest = c->unique_name[0] ? c->unique_name : NULL;

	dbus_buf_init(&b);
	if (!dbus_build_method_return_objpath(&b, 0x70000000u + ++c->synth_serial,
					      h->serial, dest, sender, req_path))
		client_send_buf(c, &b);

	e = picker_pop(p);
	if (e) {
		if (!dbus_build_request_response_uris(
			    &b, 0x70000000u + ++c->synth_serial, dest, sender,
			    req_path, e->is_cancel ? 1 : 0,
			    (const char *const *)e->uris, e->nuris))
			client_send_buf(c, &b);
		picker_free(e);
	} else if (priv_ensure_started(p)) {
		if (!dbus_build_request_response_uris(
			    &b, 0x70000000u + ++c->synth_serial, dest, sender,
			    req_path, 2, NULL, 0))
			client_send_buf(c, &b);
	} else {
		struct dbus_buf call;
		struct pending_req *r;
		uint32_t ps = ++p->priv_serial;
		dbus_buf_init(&call);
		if (!dbus_build_impl_filechooser_call(&call, ps, p->priv_impl,
						      h->member, req_path, "",
						      msg, total, h) &&
		    (r = calloc(1, sizeof(*r)))) {
			r->client = c;
			cstr(r->req_path, sizeof(r->req_path), req_path);
			cstr(r->sender, sizeof(r->sender), sender);
			r->serial = ps;
			r->call = call.data;
			r->call_len = call.len;
			call.data = NULL;
			call.len = call.cap = 0;
			r->next = p->reqs;
			p->reqs = r;
			if (p->priv_ready) {
				priv_queue(p, r->call, r->call_len);
				r->sent = 1;
			}
		} else {
			if (!dbus_build_request_response_uris(
				    &b, 0x70000000u + ++c->synth_serial, dest,
				    sender, req_path, 2, NULL, 0))
				client_send_buf(c, &b);
		}
		dbus_buf_free(&call);
	}
	dbus_buf_free(&b);
}

static int handle_close(struct dbus_proxy *p, struct dbus_client *c,
			const struct dbus_hdr *h)
{
	struct pending_req *r = req_find(p, c, h->path);
	struct dbus_buf b;
	char sbuf[256];
	const char *sender;

	if (!r)
		return 0;
	sender = portal_sender(p, h->dest, sbuf, sizeof(sbuf));
	dbus_buf_init(&b);
	if (!dbus_build_method_return_empty(&b, 0x70000000u + ++c->synth_serial,
					    h->serial,
					    c->unique_name[0] ? c->unique_name
							      : NULL,
					    sender))
		client_send_buf(c, &b);
	if (r->sent && p->priv_ready &&
	    !dbus_build_impl_request_close(&b, ++p->priv_serial, p->priv_impl,
					   r->req_path))
		priv_queue(p, b.data, b.len);
	r->client = NULL;
	if (!r->sent)
		req_remove(p, r);
	dbus_buf_free(&b);
	return 1;
}

static void process_crx(struct dbus_proxy *p, struct dbus_client *c)
{
	size_t pos = 0;

	if (!c->c_sasl_done) {
		if (!c->c_nul && c->crx_len > 0) {
			if (c->crx[0] == '\0')
				pos = 1;
			c->c_nul = 1;
		}
		while (pos < c->crx_len && !c->c_sasl_done) {
			ssize_t e = find_crlf(c->crx, pos, c->crx_len);
			size_t ll;
			if (e < 0) {
				if (c->crx_len - pos > SASL_LINE_MAX)
					c->dead = 1;
				break;
			}
			ll = (size_t)e + 2 - pos;
			if (ll == sizeof("BEGIN\r\n") - 1 &&
			    !memcmp(c->crx + pos, "BEGIN\r\n", ll))
				c->c_sasl_done = 1;
			else
				c->sasl_pending++;
			pos += ll;
			check_sasl(c);
		}
		if (c->dead)
			return;
		if (pos)
			enqueue(&c->uq_h, &c->uq_t,
				chunk_new(c->crx, pos, NULL, 0));
	}
	while (c->c_sasl_done && pos < c->crx_len && !c->dead) {
		size_t total;
		int r = dbus_msg_peek_len(c->crx + pos, c->crx_len - pos, &total);
		struct dbus_hdr h;
		int *mfds, nf;
		if (r <= 0) {
			if (r < 0)
				c->dead = 1;
			break;
		}
		if (dbus_msg_parse_header(c->crx + pos, total, &h)) {
			c->dead = 1;
			break;
		}
		if (h.unix_fds > c->cfifo_n) {
			if (c->cfd_eof)
				c->dead = 1;
			break;
		}
		nf = (int)h.unix_fds;
		mfds = fifo_take(&c->cfifo, &c->cfifo_n, (size_t)nf);
		if (h.type == 1 && is_portal_dest(p, h.dest) &&
		    !strcmp(h.path, PORTAL_PATH) &&
		    !strcmp(h.iface, FC_IFACE) &&
		    (!strcmp(h.member, "OpenFile") ||
		     !strcmp(h.member, "SaveFile") ||
		     !strcmp(h.member, "SaveFiles"))) {
			handle_fc(p, c, &h, c->crx + pos, total, mfds, nf);
		} else if (h.type == 1 && is_portal_dest(p, h.dest) &&
			   !strcmp(h.iface, REQ_IFACE) &&
			   !strcmp(h.member, "Close") &&
			   req_find(p, c, h.path)) {
			handle_close(p, c, &h);
			for (int i = 0; i < nf; i++)
				close(mfds[i]);
			free(mfds);
		} else {
			if (h.type == 1 &&
			    !strcmp(h.iface, "org.freedesktop.DBus")) {
				if (!strcmp(h.member, "Hello"))
					c->hello_serial = h.serial;
				else if (!strcmp(h.member, "GetNameOwner")) {
					char nm[256];
					if (!dbus_parse_single_string(
						    c->crx + pos, total, &h, nm,
						    sizeof(nm)) &&
					    !strcmp(nm, PORTAL_NAME))
						c->gno_serial = h.serial;
					else
						c->gno_serial = 0;
				}
			}
			enqueue(&c->uq_h, &c->uq_t,
				chunk_new(c->crx + pos, total, mfds, nf));
		}
		pos += total;
	}
	if (pos) {
		memmove(c->crx, c->crx + pos, c->crx_len - pos);
		c->crx_len -= pos;
	}
}

static void process_urx(struct dbus_proxy *p, struct dbus_client *c)
{
	size_t pos = 0;

	if (!c->u_sasl_done) {
		while (pos < c->urx_len && !c->u_sasl_done) {
			ssize_t e = find_crlf(c->urx, pos, c->urx_len);
			size_t ll;
			if (e < 0) {
				if (c->urx_len - pos > SASL_LINE_MAX)
					c->dead = 1;
				break;
			}
			ll = (size_t)e + 2 - pos;
			if (ll >= 3 && !memcmp(c->urx + pos, "OK ", 3))
				c->sasl_saw_ok = 1;
			if (c->sasl_pending)
				c->sasl_pending--;
			pos += ll;
			check_sasl(c);
		}
		if (c->dead)
			return;
		if (pos)
			enqueue(&c->cq_h, &c->cq_t,
				chunk_new(c->urx, pos, NULL, 0));
	}
	while (c->u_sasl_done && pos < c->urx_len && !c->dead) {
		size_t total;
		int r = dbus_msg_peek_len(c->urx + pos, c->urx_len - pos, &total);
		struct dbus_hdr h;
		int *mfds, nf;
		if (r <= 0) {
			if (r < 0)
				c->dead = 1;
			break;
		}
		if (dbus_msg_parse_header(c->urx + pos, total, &h)) {
			c->dead = 1;
			break;
		}
		if (h.unix_fds > c->ufifo_n) {
			if (c->ufd_eof)
				c->dead = 1;
			break;
		}
		nf = (int)h.unix_fds;
		mfds = fifo_take(&c->ufifo, &c->ufifo_n, (size_t)nf);
		if (h.type == 2 && h.reply_serial && c->hello_serial &&
		    h.reply_serial == c->hello_serial) {
			char nm[256];
			if (!dbus_parse_single_string(c->urx + pos, total, &h,
						      nm, sizeof(nm)))
				cstr(c->unique_name, sizeof(c->unique_name), nm);
		} else if (h.type == 2 && h.reply_serial && c->gno_serial &&
			   h.reply_serial == c->gno_serial) {
			char nm[256];
			if (!dbus_parse_single_string(c->urx + pos, total, &h,
						      nm, sizeof(nm)))
				cstr(p->portal_owner, sizeof(p->portal_owner),
				     nm);
		}
		enqueue(&c->cq_h, &c->cq_t,
			chunk_new(c->urx + pos, total, mfds, nf));
		pos += total;
	}
	if (pos) {
		memmove(c->urx, c->urx + pos, c->urx_len - pos);
		c->urx_len -= pos;
	}
}

static void client_destroy(struct dbus_proxy *p, struct dbus_client *c)
{
	struct pending_req *r, *rn;
	struct dbus_buf b;
	size_t i;
	struct dbus_chunk *ch;

	for (r = p->reqs; r; r = rn) {
		rn = r->next;
		if (r->client != c)
			continue;
		if (r->sent && p->priv_ready) {
			dbus_buf_init(&b);
			if (!dbus_build_impl_request_close(
				    &b, ++p->priv_serial, p->priv_impl,
				    r->req_path))
				priv_queue(p, b.data, b.len);
			dbus_buf_free(&b);
		}
		r->client = NULL;
		if (!r->sent)
			req_remove(p, r);
	}
	if (c->cfd >= 0)
		close(c->cfd);
	if (c->ufd >= 0)
		close(c->ufd);
	free(c->crx);
	free(c->urx);
	for (i = 0; i < c->cfifo_n; i++)
		close(c->cfifo[i]);
	for (i = 0; i < c->ufifo_n; i++)
		close(c->ufifo[i]);
	free(c->cfifo);
	free(c->ufifo);
	while ((ch = c->cq_h)) {
		c->cq_h = ch->next;
		chunk_free(ch);
	}
	while ((ch = c->uq_h)) {
		c->uq_h = ch->next;
		chunk_free(ch);
	}
	free(c);
}

static void sweep_dead(struct dbus_proxy *p)
{
	struct dbus_client **pp = &p->clients, *c;
	while ((c = *pp)) {
		if (c->dead) {
			*pp = c->next;
			client_destroy(p, c);
		} else {
			pp = &c->next;
		}
	}
}

static void accept_clients(struct dbus_proxy *p)
{
	for (;;) {
		int fd = accept4(p->listen_fd, NULL, NULL,
				 SOCK_CLOEXEC | SOCK_NONBLOCK);
		int ufd, conn;
		struct dbus_client *c, **pp;
		if (fd < 0)
			break;
		ufd = connect_unix(p->up_path, p->up_abstract, &conn);
		if (ufd < 0) {
			close(fd);
			continue;
		}
		c = calloc(1, sizeof(*c));
		if (!c) {
			close(fd);
			close(ufd);
			continue;
		}
		c->cfd = fd;
		c->ufd = ufd;
		c->u_connecting = conn;
		for (pp = &p->clients; *pp; pp = &(*pp)->next)
			;
		*pp = c;
	}
}

static void watch_close(struct dbus_proxy *p)
{
	if (p->watch_fd >= 0)
		close(p->watch_fd);
	p->watch_fd = -1;
	p->watch_connecting = 0;
	p->watch_bin = 0;
	free(p->wrx);
	free(p->wtx);
	p->wrx = NULL;
	p->wtx = NULL;
	p->wrx_len = p->wrx_cap = 0;
	p->wtx_len = p->wtx_cap = 0;
}

static void watch_process(struct dbus_proxy *p)
{
	size_t pos = 0;
	while (pos < p->wrx_len && p->watch_fd >= 0) {
		if (!p->watch_bin) {
			ssize_t e = find_crlf(p->wrx, pos, p->wrx_len);
			if (e < 0) {
				if (p->wrx_len - pos > SASL_LINE_MAX)
					watch_close(p);
				break;
			}
			if ((size_t)e - pos >= 3 &&
			    !memcmp(p->wrx + pos, "OK ", 3))
				p->watch_bin = 1;
			pos = (size_t)e + 2;
			continue;
		}
		{
			size_t total;
			int r = dbus_msg_peek_len(p->wrx + pos,
						  p->wrx_len - pos, &total);
			struct dbus_hdr h;
			if (r <= 0) {
				if (r < 0)
					watch_close(p);
				break;
			}
			if (dbus_msg_parse_header(p->wrx + pos, total, &h)) {
				watch_close(p);
				break;
			}
			if (h.type == 2 && h.reply_serial == 2) {
				char nm[256];
				if (!dbus_parse_single_string(p->wrx + pos,
							      total, &h, nm,
							      sizeof(nm)))
					cstr(p->portal_owner,
					     sizeof(p->portal_owner), nm);
			} else if (h.type == 4 &&
				   !strcmp(h.iface, "org.freedesktop.DBus") &&
				   !strcmp(h.member, "NameOwnerChanged")) {
				char a[300], b[300], cn[300];
				if (!dbus_parse_name_owner_changed(
					    p->wrx + pos, total, &h, a,
					    sizeof(a), b, sizeof(b), cn,
					    sizeof(cn)) &&
				    !strcmp(a, PORTAL_NAME))
					cstr(p->portal_owner,
					     sizeof(p->portal_owner), cn);
			}
			pos += total;
		}
	}
	if (pos) {
		memmove(p->wrx, p->wrx + pos, p->wrx_len - pos);
		p->wrx_len -= pos;
	}
}

static void watch_start(struct dbus_proxy *p)
{
	struct dbus_buf b;
	int conn;

	p->watch_fd = connect_unix(p->up_path, p->up_abstract, &conn);
	if (p->watch_fd < 0)
		return;
	p->watch_connecting = conn;
	sasl_preamble(&p->wtx, &p->wtx_len, &p->wtx_cap);
	dbus_buf_init(&b);
	if (!dbus_build_hello(&b, 1))
		bufput(&p->wtx, &p->wtx_len, &p->wtx_cap, b.data, b.len);
	if (!dbus_build_get_name_owner(&b, 2, PORTAL_NAME))
		bufput(&p->wtx, &p->wtx_len, &p->wtx_cap, b.data, b.len);
	if (!dbus_build_add_match(&b, 3, OWNER_MATCH))
		bufput(&p->wtx, &p->wtx_len, &p->wtx_cap, b.data, b.len);
	dbus_buf_free(&b);
}

static void handle_watch(struct dbus_proxy *p, const struct pollfd *f)
{
	short ev = f->revents;

	if (p->watch_connecting) {
		if (!(ev & (POLLOUT | POLLERR | POLLHUP | POLLNVAL)))
			return;
		if (check_connected(p->watch_fd)) {
			watch_close(p);
			return;
		}
		p->watch_connecting = 0;
	}
	if ((ev & POLLOUT) &&
	    tx_drain(p->watch_fd, &p->wtx, &p->wtx_len, &p->wtx_cap)) {
		watch_close(p);
		return;
	}
	if (ev & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
		int eof = 0, err = 0;
		for (;;) {
			uint8_t tmp[RX_CHUNK];
			ssize_t r = recv(p->watch_fd, tmp, sizeof(tmp), 0);
			if (r < 0) {
				if (errno != EAGAIN && errno != EWOULDBLOCK)
					err = 1;
				break;
			}
			if (!r) {
				eof = 1;
				break;
			}
			if (bufput(&p->wrx, &p->wrx_len, &p->wrx_cap, tmp,
				   (size_t)r)) {
				err = 1;
				break;
			}
		}
		if (eof || err) {
			watch_close(p);
			return;
		}
		watch_process(p);
	}
}

static void handle_priv(struct dbus_proxy *p, const struct pollfd *f)
{
	short ev = f->revents;

	if (p->priv_connecting) {
		if (!(ev & (POLLOUT | POLLERR | POLLHUP | POLLNVAL)))
			return;
		if (check_connected(p->priv_fd)) {
			close(p->priv_fd);
			p->priv_fd = -1;
			p->priv_connecting = 0;
			return;
		}
		p->priv_connecting = 0;
		priv_handshake(p);
	}
	if ((ev & POLLOUT) &&
	    tx_drain(p->priv_fd, &p->ptx, &p->ptx_len, &p->ptx_cap)) {
		priv_fail(p);
		return;
	}
	if (ev & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
		int eof = 0, err = 0;
		for (;;) {
			uint8_t tmp[RX_CHUNK];
			ssize_t r = recv(p->priv_fd, tmp, sizeof(tmp), 0);
			if (r < 0) {
				if (errno != EAGAIN && errno != EWOULDBLOCK)
					err = 1;
				break;
			}
			if (!r) {
				eof = 1;
				break;
			}
			if (bufput(&p->prx, &p->prx_len, &p->prx_cap, tmp,
				   (size_t)r)) {
				err = 1;
				break;
			}
		}
		if (eof || err)
			priv_fail(p);
		else
			priv_process(p);
	}
}

static void handle_client(struct dbus_proxy *p, struct dbus_client *c,
			  short crev, short urev)
{
	if (c->dead)
		return;
	if (crev & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
		if (side_read(c->cfd, &c->crx, &c->crx_len, &c->crx_cap,
			      &c->cfifo, &c->cfifo_n, &c->cfifo_cap,
			      &c->cfd_eof))
			c->dead = 1;
		else
			process_crx(p, c);
	}
	if (!c->dead && (urev & (POLLOUT | POLLERR | POLLHUP | POLLNVAL)) &&
	    c->u_connecting) {
		if (check_connected(c->ufd))
			c->dead = 1;
		else
			c->u_connecting = 0;
	}
	if (!c->dead && (urev & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
		if (side_read(c->ufd, &c->urx, &c->urx_len, &c->urx_cap,
			      &c->ufifo, &c->ufifo_n, &c->ufifo_cap,
			      &c->ufd_eof))
			c->dead = 1;
		else
			process_urx(p, c);
	}
	if (!c->dead) {
		if (!c->u_connecting && c->uq_h &&
		    send_queue(c->ufd, &c->uq_h, &c->uq_t))
			c->dead = 1;
		if (!c->dead && c->cq_h &&
		    send_queue(c->cfd, &c->cq_h, &c->cq_t))
			c->dead = 1;
	}
	if (c->cfd_eof || c->ufd_eof)
		c->dead = 1;
}

struct dbus_proxy *dbus_proxy_new(const char *listen_sock_path,
				  const char *upstream_addr,
				  const char *wayland_display, int verbose)
{
	struct dbus_proxy *p;
	struct sockaddr_un un;
	socklen_t len;
	char upath[256];
	int abstract;

	if (!listen_sock_path || !upstream_addr ||
	    dbus_parse_unix_addr(upstream_addr, upath, sizeof(upath), &abstract))
		return NULL;
	if (!abstract && !strcmp(upath, listen_sock_path))
		return NULL;
	if (strlen(listen_sock_path) + 1 > sizeof(un.sun_path))
		return NULL;

	p = calloc(1, sizeof(*p));
	if (!p)
		return NULL;
	p->listen_fd = -1;
	p->watch_fd = -1;
	p->priv_fd = -1;
	p->priv_pid = -1;
	p->priv_state = PRIV_OFF;
	cstr(p->listen_path, sizeof(p->listen_path), listen_sock_path);
	cstr(p->up_path, sizeof(p->up_path), upath);
	p->up_abstract = abstract;
	cstr(p->wayland_display, sizeof(p->wayland_display), wayland_display);
	p->verbose = verbose;

	p->listen_fd = socket(AF_UNIX,
			      SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (p->listen_fd < 0)
		goto fail;
	if (unix_addr(&un, listen_sock_path, 0, &len))
		goto fail;
	unlink(listen_sock_path);
	if (bind(p->listen_fd, (struct sockaddr *)&un, len))
		goto fail;
	chmod(listen_sock_path, 0600);
	if (listen(p->listen_fd, 32))
		goto fail;
	snprintf(p->address, sizeof(p->address), "unix:path=%s",
		 listen_sock_path);
	watch_start(p);
	return p;
fail:
	dbus_proxy_free(p);
	return NULL;
}

void dbus_proxy_free(struct dbus_proxy *p)
{
	int i;
	DIR *d;
	struct dirent *de;
	char path[PATH_MAX], sd[PATH_MAX];

	if (!p)
		return;
	if (p->priv_pid > 0) {
		kill(-p->priv_pid, SIGTERM);
		kill(p->priv_pid, SIGTERM);
		for (i = 0; i < 40; i++) {
			if (waitpid(p->priv_pid, NULL, WNOHANG) > 0)
				break;
			usleep(5000);
		}
		if (i == 40) {
			kill(-p->priv_pid, SIGKILL);
			kill(p->priv_pid, SIGKILL);
			waitpid(p->priv_pid, NULL, 0);
		}
	}
	if (p->listen_fd >= 0)
		close(p->listen_fd);
	if (p->listen_path[0])
		unlink(p->listen_path);
	watch_close(p);
	if (p->priv_fd >= 0)
		close(p->priv_fd);
	while (p->clients) {
		struct dbus_client *c = p->clients;
		p->clients = c->next;
		client_destroy(p, c);
	}
	while (p->reqs)
		req_remove(p, p->reqs);
	while (p->pk_h)
		picker_free(picker_pop(p));
	free(p->prx);
	free(p->ptx);
	if (p->priv_dir_made) {
		snprintf(sd, sizeof(sd), "%s/services", p->priv_dir);
		d = opendir(sd);
		if (d) {
			while ((de = readdir(d))) {
				if (!strcmp(de->d_name, ".") ||
				    !strcmp(de->d_name, ".."))
					continue;
				pjoin(path, sizeof(path), sd, de->d_name);
				unlink(path);
			}
			closedir(d);
		}
		rmdir(sd);
		d = opendir(p->priv_dir);
		if (d) {
			while ((de = readdir(d))) {
				if (!strcmp(de->d_name, ".") ||
				    !strcmp(de->d_name, ".."))
					continue;
				pjoin(path, sizeof(path), p->priv_dir,
				      de->d_name);
				unlink(path);
			}
			closedir(d);
		}
		rmdir(p->priv_dir);
	}
	free(p);
}

const char *dbus_proxy_address(const struct dbus_proxy *p)
{
	return p->address;
}

int dbus_proxy_poll_count(const struct dbus_proxy *p)
{
	const struct dbus_client *c;
	int n = 1 + (p->watch_fd >= 0) + (p->priv_fd >= 0);
	for (c = p->clients; c; c = c->next)
		n += 2;
	return n;
}

int dbus_proxy_poll_fill(struct dbus_proxy *p, struct pollfd *pfds,
			 int max_pfds, int *timeout_ms)
{
	struct dbus_client *c;
	int i = 0;

#define PFILL(pfd, pev)                                                      \
	do {                                                               \
		if (i >= max_pfds)                                         \
			return -1;                                         \
		pfds[i].fd = (pfd);                                        \
		pfds[i].events = (pev);                                    \
		pfds[i].revents = 0;                                       \
		i++;                                                       \
	} while (0)

	PFILL(p->listen_fd, POLLIN);
	if (p->watch_fd >= 0)
		PFILL(p->watch_fd,
		      POLLIN | ((p->watch_connecting || p->wtx_len) ? POLLOUT
								  : 0));
	if (p->priv_fd >= 0)
		PFILL(p->priv_fd,
		      POLLIN | ((p->priv_connecting || p->ptx_len) ? POLLOUT
								 : 0));
	for (c = p->clients; c; c = c->next) {
		PFILL(c->cfd, POLLIN | (c->cq_h ? POLLOUT : 0));
		PFILL(c->ufd,
		      POLLIN | ((c->u_connecting || c->uq_h) ? POLLOUT : 0));
	}
#undef PFILL
	if (timeout_ms && p->priv_state == PRIV_WAITBUS && p->priv_fd < 0 &&
	    (*timeout_ms < 0 || *timeout_ms > PRIV_RETRY_MS))
		*timeout_ms = PRIV_RETRY_MS;
	return i;
}

void dbus_proxy_poll_dispatch(struct dbus_proxy *p, const struct pollfd *pfds,
			      int n)
{
	struct dbus_client *c;
	int i = 0;
	long now = now_ms();

	if (!p || !pfds || n <= 0)
		return;
	priv_tick(p, now);
	if (i < n && (pfds[i].revents & POLLIN))
		accept_clients(p);
	i++;
	if (p->watch_fd >= 0 && i < n) {
		handle_watch(p, &pfds[i]);
		i++;
	}
	if (p->priv_fd >= 0 && i < n) {
		handle_priv(p, &pfds[i]);
		i++;
	}
	for (c = p->clients; c; c = c->next) {
		if (i + 2 > n)
			break;
		handle_client(p, c, pfds[i].revents, pfds[i + 1].revents);
		i += 2;
	}
	sweep_dead(p);
}

int dbus_proxy_reap_pid(struct dbus_proxy *p, pid_t pid)
{
	if (p->priv_pid <= 0 || pid != p->priv_pid)
		return 0;
	p->priv_pid = -1;
	if (p->priv_state != PRIV_READY)
		priv_fail(p);
	return 1;
}

int dbus_proxy_picker_next(struct dbus_proxy *p, const char *const *uris,
			   size_t nuris, int is_cancel)
{
	struct picker_entry *e;
	size_t i;

	e = calloc(1, sizeof(*e));
	if (!e)
		return -1;
	e->is_cancel = is_cancel;
	if (!is_cancel) {
		if (!nuris || !uris) {
			free(e);
			return -1;
		}
		e->uris = calloc(nuris, sizeof(char *));
		if (!e->uris) {
			free(e);
			return -1;
		}
		e->nuris = nuris;
		for (i = 0; i < nuris; i++) {
			char tmp[2048];
			if (dbus_path_to_file_uri(uris[i], tmp, sizeof(tmp)) ||
			    !(e->uris[i] = strdup(tmp))) {
				picker_free(e);
				return -1;
			}
		}
	}
	if (p->pk_t)
		p->pk_t->next = e;
	else
		p->pk_h = e;
	p->pk_t = e;
	return 0;
}

void dbus_proxy_picker_clear(struct dbus_proxy *p)
{
	while (p->pk_h)
		picker_free(picker_pop(p));
}

void dbus_proxy_picker_list(const struct dbus_proxy *p, char *out, size_t outlen)
{
	const struct picker_entry *e;
	size_t off = 0, j;
	int idx = 0;

	if (!outlen)
		return;
	out[0] = 0;
	for (e = p->pk_h; e; e = e->next, idx++) {
		int r;
		if (off + 1 >= outlen)
			break;
		if (e->is_cancel) {
			r = snprintf(out + off, outlen - off, "%d cancel\n",
				     idx);
			off += (size_t)r < outlen - off ? (size_t)r
							: outlen - off - 1;
			continue;
		}
		r = snprintf(out + off, outlen - off, "%d", idx);
		off += (size_t)r < outlen - off ? (size_t)r : outlen - off - 1;
		for (j = 0; j < e->nuris && off + 1 < outlen; j++) {
			r = snprintf(out + off, outlen - off, " %s",
				     e->uris[j]);
			off += (size_t)r < outlen - off ? (size_t)r
							: outlen - off - 1;
		}
		if (off + 1 < outlen) {
			out[off++] = '\n';
			out[off] = 0;
		}
	}
	if (off + 4 <= outlen)
		memcpy(out + off, "end\n", 4);
}
