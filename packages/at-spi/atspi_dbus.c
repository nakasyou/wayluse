#define _POSIX_C_SOURCE 200809L

#include "atspi_dbus.h"
#include "atspi_bus.h"

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define WIRE_LIMIT (16u * 1024u * 1024u)
#define RX_CHUNK 16384u

struct atspi_dbus_conn {
	int fd;
	uint32_t next_serial;
	int timeout_ms;
	uint8_t *rx;
	size_t rx_len;
	size_t rx_cap;
};

struct wire_buf {
	uint8_t *data;
	size_t len;
	size_t cap;
	int error;
};

struct wire_hdr {
	char endian;
	uint8_t type;
	uint32_t serial;
	uint32_t reply_serial;
	uint32_t body_off;
	uint32_t body_len;
	size_t total_len;
	char signature[256];
	char error_name[256];
};

struct wire_reader {
	const uint8_t *p;
	size_t pos;
	size_t end;
	char endian;
};

static void wb_init(struct wire_buf *b)
{
	memset(b, 0, sizeof(*b));
}

static void wb_free(struct wire_buf *b)
{
	free(b->data);
	memset(b, 0, sizeof(*b));
}

static int wb_reserve(struct wire_buf *b, size_t n)
{
	size_t nc;
	void *p;

	if (b->error || n > WIRE_LIMIT - b->len) {
		b->error = 1;
		return -1;
	}
	if (b->len + n <= b->cap)
		return 0;
	nc = b->cap ? b->cap : 256u;
	while (nc < b->len + n)
		nc *= 2u;
	p = realloc(b->data, nc);
	if (p == NULL) {
		b->error = 1;
		return -1;
	}
	b->data = p;
	b->cap = nc;
	return 0;
}

static void wb_bytes(struct wire_buf *b, const void *p, size_t n)
{
	if (n > 0 && wb_reserve(b, n) == 0) {
		memcpy(b->data + b->len, p, n);
		b->len += n;
	}
}

static void wb_u8(struct wire_buf *b, uint8_t v)
{
	wb_bytes(b, &v, 1u);
}

static void wb_pad(struct wire_buf *b, size_t align)
{
	while (!b->error && (b->len & (align - 1u)) != 0u)
		wb_u8(b, 0u);
}

static void wb_u32(struct wire_buf *b, uint32_t v)
{
	uint8_t tmp[4];

	wb_pad(b, 4u);
	tmp[0] = (uint8_t)(v & 0xffu);
	tmp[1] = (uint8_t)((v >> 8) & 0xffu);
	tmp[2] = (uint8_t)((v >> 16) & 0xffu);
	tmp[3] = (uint8_t)((v >> 24) & 0xffu);
	wb_bytes(b, tmp, 4u);
}

static void wb_i32(struct wire_buf *b, int32_t v)
{
	wb_u32(b, (uint32_t)v);
}

static void wb_f64(struct wire_buf *b, double v)
{
	uint64_t u = 0;
	uint8_t tmp[8];
	size_t i;

	memcpy(&u, &v, sizeof(u));
	wb_pad(b, 8u);
	for (i = 0; i < 8u; i++)
		tmp[i] = (uint8_t)((u >> (8u * i)) & 0xffu);
	wb_bytes(b, tmp, 8u);
}

static void wb_str(struct wire_buf *b, const char *s)
{
	size_t n;

	if (s == NULL) {
		b->error = 1;
		return;
	}
	n = strlen(s);
	wb_u32(b, (uint32_t)n);
	wb_bytes(b, s, n + 1u);
}

static void wb_sig(struct wire_buf *b, const char *s)
{
	size_t n;

	if (s == NULL || (n = strlen(s)) > 255u) {
		b->error = 1;
		return;
	}
	wb_u8(b, (uint8_t)n);
	wb_bytes(b, s, n + 1u);
}

static void wb_patch32(struct wire_buf *b, size_t at, uint32_t v)
{
	if (at + 4u > b->len) {
		b->error = 1;
		return;
	}
	b->data[at + 0] = (uint8_t)(v & 0xffu);
	b->data[at + 1] = (uint8_t)((v >> 8) & 0xffu);
	b->data[at + 2] = (uint8_t)((v >> 16) & 0xffu);
	b->data[at + 3] = (uint8_t)((v >> 24) & 0xffu);
}

static void wb_field_str(struct wire_buf *b, uint8_t code, char type, const char *val)
{
	char sig[2];

	if (val == NULL || val[0] == '\0')
		return;
	sig[0] = type;
	sig[1] = '\0';
	wb_pad(b, 8u);
	wb_u8(b, code);
	wb_sig(b, sig);
	if (type == 'g')
		wb_sig(b, val);
	else
		wb_str(b, val);
}

static void wb_begin_call(struct wire_buf *b, uint32_t serial, const char *dest, const char *path,
			  const char *iface, const char *member, const char *sig)
{
	wb_init(b);
	wb_u8(b, 'l');
	wb_u8(b, 1u); /* METHOD_CALL */
	wb_u8(b, 0u);
	wb_u8(b, 1u); /* D-Bus protocol v1 */
	wb_u32(b, 0u); /* body_len placeholder */
	wb_u32(b, serial);
	wb_u32(b, 0u); /* header fields len placeholder */
	wb_field_str(b, 1u, 'o', path);
	wb_field_str(b, 2u, 's', iface);
	wb_field_str(b, 3u, 's', member);
	wb_field_str(b, 6u, 's', dest);
	if (sig != NULL && sig[0] != '\0')
		wb_field_str(b, 8u, 'g', sig);
	wb_patch32(b, 12u, (uint32_t)(b->len - 16u));
	wb_pad(b, 8u);
}

static int wb_finish(struct wire_buf *b, size_t body_off)
{
	if (b->error || b->len < body_off)
		return -1;
	wb_patch32(b, 4u, (uint32_t)(b->len - body_off));
	return b->error ? -1 : 0;
}

static uint32_t rd32_raw(const uint8_t *p, char endian)
{
	if (endian == 'l') {
		return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
		       ((uint32_t)p[3] << 24);
	}
	return ((uint32_t)p[3]) | ((uint32_t)p[2] << 8) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[0] << 24);
}

static int peek_msg_len(const uint8_t *p, size_t n, size_t *out_total)
{
	size_t hdr_fields, body_off, body_len;

	if (n < 16u)
		return 0;
	if (p[0] != 'l' && p[0] != 'B')
		return -1;
	if (p[3] != 1u)
		return -1;
	hdr_fields = rd32_raw(p + 12, (char)p[0]);
	if (hdr_fields > WIRE_LIMIT - 16u)
		return -1;
	body_off = (16u + hdr_fields + 7u) & ~(size_t)7u;
	body_len = rd32_raw(p + 4, (char)p[0]);
	if (body_len > WIRE_LIMIT - body_off)
		return -1;
	*out_total = body_off + body_len;
	return n < *out_total ? 0 : 1;
}

static int wr_align(struct wire_reader *r, size_t align)
{
	size_t next = (r->pos + align - 1u) & ~(align - 1u);

	if (next < r->pos || next > r->end)
		return -1;
	r->pos = next;
	return 0;
}

static int wr_take(struct wire_reader *r, size_t n, const uint8_t **out)
{
	if (n > r->end - r->pos)
		return -1;
	*out = r->p + r->pos;
	r->pos += n;
	return 0;
}

static int wr_u8(struct wire_reader *r, uint8_t *out)
{
	const uint8_t *p;

	if (wr_take(r, 1u, &p) != 0)
		return -1;
	*out = p[0];
	return 0;
}

static int wr_u16(struct wire_reader *r, uint16_t *out)
{
	const uint8_t *p;

	if (wr_align(r, 2u) != 0 || wr_take(r, 2u, &p) != 0)
		return -1;
	*out = r->endian == 'l' ? (uint16_t)(p[0] | (p[1] << 8))
				: (uint16_t)(p[1] | (p[0] << 8));
	return 0;
}

static int wr_u32(struct wire_reader *r, uint32_t *out)
{
	const uint8_t *p;

	if (wr_align(r, 4u) != 0 || wr_take(r, 4u, &p) != 0)
		return -1;
	*out = rd32_raw(p, r->endian);
	return 0;
}

static int wr_i32(struct wire_reader *r, int32_t *out)
{
	uint32_t u = 0;

	if (wr_u32(r, &u) != 0)
		return -1;
	*out = (int32_t)u;
	return 0;
}

static int wr_u64(struct wire_reader *r, uint64_t *out)
{
	const uint8_t *p;
	uint64_t v = 0;
	size_t i;

	if (wr_align(r, 8u) != 0 || wr_take(r, 8u, &p) != 0)
		return -1;
	for (i = 0; i < 8u; i++)
		v |= (uint64_t)p[r->endian == 'l' ? i : 7u - i] << (8u * i);
	*out = v;
	return 0;
}

static int wr_f64(struct wire_reader *r, double *out)
{
	uint64_t u = 0;

	if (wr_u64(r, &u) != 0)
		return -1;
	memcpy(out, &u, sizeof(*out));
	return 0;
}

static int wr_str_raw(struct wire_reader *r, int is_sig, const char **out_s, size_t *out_n)
{
	uint32_t len32 = 0;
	uint8_t len8 = 0;
	size_t len;
	const uint8_t *p;

	if (is_sig) {
		if (wr_u8(r, &len8) != 0)
			return -1;
		len = len8;
	} else {
		if (wr_u32(r, &len32) != 0)
			return -1;
		len = len32;
	}
	if (len + 1u > r->end - r->pos || wr_take(r, len + 1u, &p) != 0 || p[len] != '\0')
		return -1;
	*out_s = (const char *)p;
	*out_n = len;
	return 0;
}

static int wr_str_dup(struct wire_reader *r, char **out)
{
	const char *s = NULL;
	size_t n = 0;

	if (wr_str_raw(r, 0, &s, &n) != 0)
		return -1;
	*out = malloc(n + 1u);
	if (*out == NULL)
		return -1;
	memcpy(*out, s, n + 1u);
	return 0;
}

static int wr_str_copy(struct wire_reader *r, int is_sig, char *out, size_t cap)
{
	const char *s = NULL;
	size_t n = 0;

	if (wr_str_raw(r, is_sig, &s, &n) != 0 || n >= cap)
		return -1;
	memcpy(out, s, n + 1u);
	return 0;
}

static size_t sig_align(char c)
{
	switch (c) {
	case 'y':
	case 'g':
	case 'v':
		return 1u;
	case 'n':
	case 'q':
		return 2u;
	case 'x':
	case 't':
	case 'd':
	case '(':
	case '{':
		return 8u;
	default:
		return 4u;
	}
}

static const char *sig_end(const char *s, unsigned depth)
{
	const char *p;

	if (depth > 32u || s == NULL || *s == '\0')
		return NULL;
	switch (*s++) {
	case 'y':
	case 'b':
	case 'n':
	case 'q':
	case 'i':
	case 'u':
	case 'x':
	case 't':
	case 'd':
	case 'h':
	case 's':
	case 'o':
	case 'g':
	case 'v':
		return s;
	case 'a':
		return sig_end(s, depth + 1u);
	case '(':
	case '{': {
		char stop = s[-1] == '(' ? ')' : '}';
		int count = 0;
		while (*s != '\0' && *s != stop) {
			p = sig_end(s, depth + 1u);
			if (p == NULL)
				return NULL;
			s = p;
			count++;
		}
		return (*s == stop && count > 0) ? s + 1 : NULL;
	}
	default:
		return NULL;
	}
}

static int wr_skip_value(struct wire_reader *r, const char *s, const char **next, unsigned depth)
{
	char c;
	const char *e;
	const char *p;
	uint8_t u8v;
	uint16_t u16v;
	uint32_t u32v;
	uint64_t u64v;
	const char *raw;
	size_t n, stop;
	char vsig[256];

	if (depth > 32u || s == NULL || *s == '\0')
		return -1;
	c = *s++;
	switch (c) {
	case 'y':
		if (wr_u8(r, &u8v) != 0)
			return -1;
		break;
	case 'n':
	case 'q':
		if (wr_u16(r, &u16v) != 0)
			return -1;
		break;
	case 'b':
	case 'i':
	case 'u':
	case 'h':
		if (wr_u32(r, &u32v) != 0)
			return -1;
		break;
	case 'x':
	case 't':
	case 'd':
		if (wr_u64(r, &u64v) != 0)
			return -1;
		break;
	case 's':
	case 'o':
	case 'g':
		if (wr_str_raw(r, c == 'g', &raw, &n) != 0)
			return -1;
		break;
	case 'v':
		if (wr_str_copy(r, 1, vsig, sizeof(vsig)) != 0 || vsig[0] == '\0')
			return -1;
		e = sig_end(vsig, 0u);
		if (e == NULL || *e != '\0')
			return -1;
		if (wr_skip_value(r, vsig, &p, depth + 1u) != 0 || *p != '\0')
			return -1;
		break;
	case 'a':
		e = sig_end(s, depth + 1u);
		if (e == NULL || wr_u32(r, &u32v) != 0 || wr_align(r, sig_align(*s)) != 0 ||
		    u32v > r->end - r->pos)
			return -1;
		stop = r->pos + (size_t)u32v;
		while (r->pos < stop) {
			size_t before = r->pos;
			if (wr_skip_value(r, s, &p, depth + 1u) != 0 || p != e || r->pos <= before)
				return -1;
		}
		s = e;
		break;
	case '(':
	case '{': {
		char stop_ch = c == '(' ? ')' : '}';
		if (wr_align(r, 8u) != 0)
			return -1;
		while (*s != '\0' && *s != stop_ch) {
			if (wr_skip_value(r, s, &p, depth + 1u) != 0)
				return -1;
			s = p;
		}
		if (*s != stop_ch)
			return -1;
		s++;
		break;
	}
	default:
		return -1;
	}
	*next = s;
	return 0;
}

static int parse_hdr(const uint8_t *p, size_t n, struct wire_hdr *h)
{
	size_t total = 0, fields_end;
	struct wire_reader r;
	uint8_t code = 0;
	char fsig[256];
	const char *q;

	if (peek_msg_len(p, n, &total) != 1 || h == NULL)
		return -1;
	memset(h, 0, sizeof(*h));
	h->endian = (char)p[0];
	h->type = p[1];
	h->serial = rd32_raw(p + 8, h->endian);
	h->body_len = rd32_raw(p + 4, h->endian);
	h->total_len = total;
	fields_end = 16u + (size_t)rd32_raw(p + 12, h->endian);
	h->body_off = (uint32_t)((fields_end + 7u) & ~(size_t)7u);

	r.p = p;
	r.pos = 16u;
	r.end = fields_end;
	r.endian = h->endian;

	while (r.pos < fields_end) {
		if (wr_align(&r, 8u) != 0 || r.pos >= fields_end || wr_u8(&r, &code) != 0 ||
		    wr_str_copy(&r, 1, fsig, sizeof(fsig)) != 0 || fsig[0] == '\0')
			return -1;
		if (code == 4u && strcmp(fsig, "s") == 0) {
			if (wr_str_copy(&r, 0, h->error_name, sizeof(h->error_name)) != 0)
				return -1;
		} else if (code == 5u && strcmp(fsig, "u") == 0) {
			if (wr_u32(&r, &h->reply_serial) != 0)
				return -1;
		} else if (code == 8u && strcmp(fsig, "g") == 0) {
			if (wr_str_copy(&r, 1, h->signature, sizeof(h->signature)) != 0)
				return -1;
		} else {
			if (wr_skip_value(&r, fsig, &q, 0u) != 0 || *q != '\0')
				return -1;
		}
	}
	return 0;
}

static int hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

int atspi_dbus_parse_unix_addr(const char *addr, char *out, size_t cap, int *abstract)
{
	const char *p, *end, *q;

	if (addr == NULL || out == NULL || cap == 0 || abstract == NULL)
		return -1;
	for (p = addr; *p != '\0'; p = *end ? end + 1 : end) {
		end = strchr(p, ';');
		if (end == NULL)
			end = p + strlen(p);
		if ((size_t)(end - p) < 5u || memcmp(p, "unix:", 5u) != 0)
			continue;
		for (q = p + 5; q < end;) {
			const char *eq = memchr(q, '=', (size_t)(end - q));
			const char *stop;
			int is_abs;
			size_t i = 0;

			if (eq == NULL)
				break;
			stop = memchr(eq + 1, ',', (size_t)(end - eq - 1));
			if (stop == NULL)
				stop = end;
			is_abs = (eq - q == 8 && memcmp(q, "abstract", 8u) == 0);
			if (is_abs || (eq - q == 4 && memcmp(q, "path", 4u) == 0)) {
				const char *x = eq + 1;
				if (x == stop)
					return -1;
				while (x < stop) {
					unsigned char c = (unsigned char)*x++;
					if (c == '%') {
						int hi, lo;
						if (stop - x < 2 || (hi = hexval(x[0])) < 0 ||
						    (lo = hexval(x[1])) < 0)
							return -1;
						c = (unsigned char)(hi * 16 + lo);
						x += 2;
						if (c == '\0')
							return -1;
					}
					if (i + 1u >= cap)
						return -1;
					out[i++] = (char)c;
				}
				out[i] = '\0';
				*abstract = is_abs;
				return 0;
			}
			q = stop < end ? stop + 1 : end;
		}
	}
	return -1;
}

static int poll_fd(int fd, short events, int timeout_ms)
{
	struct pollfd pfd;

	pfd.fd = fd;
	pfd.events = events;
	pfd.revents = 0;
	for (;;) {
		int rc = poll(&pfd, 1, timeout_ms);
		if (rc < 0 && errno == EINTR)
			continue;
		if (rc == 0) {
			errno = ETIMEDOUT;
			return -1;
		}
		if (rc < 0)
			return -1;
		return 0;
	}
}

static int write_all_fd(int fd, const uint8_t *buf, size_t len, int timeout_ms)
{
	size_t off = 0;

	while (off < len) {
		ssize_t n;
		if (poll_fd(fd, POLLOUT, timeout_ms) < 0)
			return -1;
		n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0) {
			errno = EPIPE;
			return -1;
		}
		off += (size_t)n;
	}
	return 0;
}

static int read_more(struct atspi_dbus_conn *conn)
{
	uint8_t tmp[RX_CHUNK];
	ssize_t n;

	if (poll_fd(conn->fd, POLLIN, conn->timeout_ms) < 0)
		return errno == ETIMEDOUT ? -2 : -1;
	n = recv(conn->fd, tmp, sizeof(tmp), 0);
	if (n <= 0)
		return -1;
	if (conn->rx_len + (size_t)n > conn->rx_cap) {
		size_t nc = conn->rx_cap ? conn->rx_cap : 32768u;
		void *p;
		while (nc < conn->rx_len + (size_t)n)
			nc *= 2u;
		if (nc > WIRE_LIMIT + 65536u)
			return -1;
		p = realloc(conn->rx, nc);
		if (p == NULL)
			return -1;
		conn->rx = p;
		conn->rx_cap = nc;
	}
	memcpy(conn->rx + conn->rx_len, tmp, (size_t)n);
	conn->rx_len += (size_t)n;
	return 0;
}

static int read_sasl_line(struct atspi_dbus_conn *conn, char *out, size_t cap)
{
	for (;;) {
		size_t i;
		int r;
		for (i = 0; i + 1u < conn->rx_len; i++) {
			if (conn->rx[i] == '\r' && conn->rx[i + 1u] == '\n') {
				size_t ll = i;
				if (ll >= cap)
					ll = cap - 1u;
				memcpy(out, conn->rx, ll);
				out[ll] = '\0';
				memmove(conn->rx, conn->rx + i + 2u, conn->rx_len - (i + 2u));
				conn->rx_len -= i + 2u;
				return 0;
			}
		}
		r = read_more(conn);
		if (r < 0)
			return r;
	}
}

static atspi_err_t do_sasl(struct atspi_dbus_conn *conn)
{
	static const char hx[] = "0123456789abcdef";
	char uid[32], hex[64], req[160], line[512];
	size_t i, n;
	int r;

	snprintf(uid, sizeof(uid), "%u", (unsigned)geteuid());
	n = strlen(uid);
	for (i = 0; i < n && i * 2u + 2u < sizeof(hex); i++) {
		hex[i * 2u] = hx[(unsigned char)uid[i] >> 4];
		hex[i * 2u + 1u] = hx[(unsigned char)uid[i] & 15u];
	}
	hex[i * 2u] = '\0';

	if (write_all_fd(conn->fd, (const uint8_t *)"\0", 1u, conn->timeout_ms) < 0)
		return ATSPI_ERR_UNAVAILABLE;
	snprintf(req, sizeof(req), "AUTH EXTERNAL %s\r\n", hex);
	if (write_all_fd(conn->fd, (const uint8_t *)req, strlen(req), conn->timeout_ms) < 0)
		return ATSPI_ERR_UNAVAILABLE;
	r = read_sasl_line(conn, line, sizeof(line));
	if (r == -2)
		return ATSPI_ERR_TIMEOUT;
	if (r < 0)
		return ATSPI_ERR_UNAVAILABLE;
	if (strncmp(line, "OK ", 3u) != 0 && strcmp(line, "OK") != 0) {
		const char *anon = "AUTH ANONYMOUS\r\n";
		if (write_all_fd(conn->fd, (const uint8_t *)anon, strlen(anon), conn->timeout_ms) < 0)
			return ATSPI_ERR_UNAVAILABLE;
		r = read_sasl_line(conn, line, sizeof(line));
		if (r == -2)
			return ATSPI_ERR_TIMEOUT;
		if (r < 0 || (strncmp(line, "OK ", 3u) != 0 && strcmp(line, "OK") != 0))
			return ATSPI_ERR_UNAVAILABLE;
	}
	if (write_all_fd(conn->fd, (const uint8_t *)"BEGIN\r\n", 7u, conn->timeout_ms) < 0)
		return ATSPI_ERR_UNAVAILABLE;
	return ATSPI_OK;
}

static atspi_err_t dbus_exchange(struct atspi_dbus_conn *conn, const struct wire_buf *msg,
				 uint32_t expected_serial, uint8_t **out_pkt,
				 struct wire_hdr *out_hdr)
{
	if (conn == NULL || conn->fd < 0 || msg == NULL || msg->error)
		return ATSPI_ERR_INVALID_INPUT;
	if (write_all_fd(conn->fd, msg->data, msg->len, conn->timeout_ms) < 0)
		return errno == ETIMEDOUT ? ATSPI_ERR_TIMEOUT : ATSPI_ERR_UNAVAILABLE;

	for (;;) {
		size_t total = 0;
		int pk = peek_msg_len(conn->rx, conn->rx_len, &total);
		if (pk < 0)
			return ATSPI_ERR_ACTION_FAILED;
		if (pk == 0) {
			int r = read_more(conn);
			if (r == -2)
				return ATSPI_ERR_TIMEOUT;
			if (r < 0)
				return ATSPI_ERR_UNAVAILABLE;
			continue;
		}
		if (parse_hdr(conn->rx, total, out_hdr) != 0)
			return ATSPI_ERR_ACTION_FAILED;
		if ((out_hdr->type == 2u || out_hdr->type == 3u) &&
		    out_hdr->reply_serial == expected_serial) {
			uint8_t *pkt = malloc(total);
			if (pkt == NULL)
				return ATSPI_ERR_NOMEM;
			memcpy(pkt, conn->rx, total);
			memmove(conn->rx, conn->rx + total, conn->rx_len - total);
			conn->rx_len -= total;
			if (out_hdr->type == 3u) {
				free(pkt);
				if (strcmp(out_hdr->error_name,
					   "org.freedesktop.DBus.Error.ServiceUnknown") == 0 ||
				    strcmp(out_hdr->error_name,
					   "org.freedesktop.DBus.Error.NameHasNoOwner") == 0 ||
				    strcmp(out_hdr->error_name,
					   "org.freedesktop.DBus.Error.UnknownObject") == 0)
					return ATSPI_ERR_NOT_FOUND;
				return ATSPI_ERR_ACTION_FAILED;
			}
			*out_pkt = pkt;
			return ATSPI_OK;
		}
		memmove(conn->rx, conn->rx + total, conn->rx_len - total);
		conn->rx_len -= total;
	}
}

static atspi_err_t simple_call(struct atspi_dbus_conn *conn, const char *dest, const char *path,
			       const char *iface, const char *member, uint8_t **out_pkt,
			       struct wire_hdr *out_hdr)
{
	struct wire_buf b;
	uint32_t serial;
	size_t off;
	atspi_err_t err;

	serial = ++conn->next_serial;
	wb_begin_call(&b, serial, dest, path, iface, member, NULL);
	off = b.len;
	if (wb_finish(&b, off) != 0) {
		wb_free(&b);
		return ATSPI_ERR_NOMEM;
	}
	err = dbus_exchange(conn, &b, serial, out_pkt, out_hdr);
	wb_free(&b);
	return err;
}

atspi_err_t atspi_dbus_connect(const char *addr, int timeout_ms, struct atspi_dbus_conn **out)
{
	char sock_path[512];
	int abstract = 0;
	struct sockaddr_un un;
	socklen_t ulen;
	size_t plen;
	int fd;
	struct atspi_dbus_conn *conn;
	atspi_err_t err;
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;

	if (addr == NULL || addr[0] == '\0' || out == NULL)
		return ATSPI_ERR_UNAVAILABLE;
	*out = NULL;
	if (atspi_dbus_parse_unix_addr(addr, sock_path, sizeof(sock_path), &abstract) != 0)
		return ATSPI_ERR_UNAVAILABLE;

	memset(&un, 0, sizeof(un));
	un.sun_family = AF_UNIX;
	plen = strlen(sock_path);
	if (abstract) {
		if (plen + 1u > sizeof(un.sun_path))
			return ATSPI_ERR_INVALID_INPUT;
		un.sun_path[0] = '\0';
		memcpy(un.sun_path + 1, sock_path, plen);
		ulen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + plen);
	} else {
		if (plen + 1u > sizeof(un.sun_path))
			return ATSPI_ERR_INVALID_INPUT;
		memcpy(un.sun_path, sock_path, plen + 1u);
		ulen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + plen + 1u);
	}

	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return ATSPI_ERR_UNAVAILABLE;
	if (connect(fd, (struct sockaddr *)&un, ulen) < 0) {
		close(fd);
		return ATSPI_ERR_UNAVAILABLE;
	}

	conn = calloc(1, sizeof(*conn));
	if (conn == NULL) {
		close(fd);
		return ATSPI_ERR_NOMEM;
	}
	conn->fd = fd;
	conn->timeout_ms = timeout_ms > 0 ? timeout_ms : 3000;
	conn->next_serial = 0;

	err = do_sasl(conn);
	if (err != ATSPI_OK) {
		atspi_dbus_close(conn);
		return err;
	}
	err = simple_call(conn, "org.freedesktop.DBus", "/org/freedesktop/DBus",
			  "org.freedesktop.DBus", "Hello", &pkt, &hdr);
	free(pkt);
	if (err != ATSPI_OK) {
		atspi_dbus_close(conn);
		return err;
	}
	*out = conn;
	return ATSPI_OK;
}

void atspi_dbus_close(struct atspi_dbus_conn *conn)
{
	if (conn == NULL)
		return;
	if (conn->fd >= 0)
		close(conn->fd);
	free(conn->rx);
	free(conn);
}

atspi_err_t atspi_dbus_resolve_a11y_address(char *out, size_t cap, int timeout_ms)
{
	const char *env_a11y = atspi_bus_address();
	const char *sess_env;
	char fallback_sess[512];
	struct atspi_dbus_conn *sess = NULL;
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	char *resolved = NULL;
	atspi_err_t err;

	if (out == NULL || cap == 0)
		return ATSPI_ERR_INVALID_INPUT;
	if (env_a11y != NULL) {
		if (strlen(env_a11y) >= cap)
			return ATSPI_ERR_INVALID_INPUT;
		strcpy(out, env_a11y);
		return ATSPI_OK;
	}

	sess_env = getenv("DBUS_SESSION_BUS_ADDRESS");
	if (sess_env == NULL || sess_env[0] == '\0') {
		const char *xdg = getenv("XDG_RUNTIME_DIR");
		if (xdg == NULL || xdg[0] == '\0')
			return ATSPI_ERR_UNAVAILABLE;
		snprintf(fallback_sess, sizeof(fallback_sess), "unix:path=%s/bus", xdg);
		sess_env = fallback_sess;
	}

	err = atspi_dbus_connect(sess_env, timeout_ms > 0 ? timeout_ms : 1500, &sess);
	if (err != ATSPI_OK)
		return err;

	err = simple_call(sess, ATSPI_BUS_NAME, ATSPI_BUS_PATH, ATSPI_BUS_IFACE, "GetAddress", &pkt,
			  &hdr);
	atspi_dbus_close(sess);
	if (err != ATSPI_OK)
		return err;

	if (strcmp(hdr.signature, "s") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	r.p = pkt;
	r.pos = hdr.body_off;
	r.end = hdr.body_off + hdr.body_len;
	r.endian = hdr.endian;
	if (wr_str_dup(&r, &resolved) != 0 || resolved == NULL || resolved[0] == '\0') {
		free(resolved);
		free(pkt);
		return ATSPI_ERR_UNAVAILABLE;
	}
	free(pkt);
	if (strlen(resolved) >= cap) {
		free(resolved);
		return ATSPI_ERR_INVALID_INPUT;
	}
	strcpy(out, resolved);
	free(resolved);
	return ATSPI_OK;
}

void atspi_dbus_ref_list_free(struct atspi_dbus_ref *refs, size_t count)
{
	size_t i;

	if (refs == NULL)
		return;
	for (i = 0; i < count; i++) {
		free(refs[i].bus_name);
		free(refs[i].path);
	}
	free(refs);
}

void atspi_dbus_str_list_free(char **strs, size_t count)
{
	size_t i;

	if (strs == NULL)
		return;
	for (i = 0; i < count; i++)
		free(strs[i]);
	free(strs);
}

static void mk_body_reader(const uint8_t *pkt, const struct wire_hdr *hdr, struct wire_reader *r)
{
	r->p = pkt;
	r->pos = hdr->body_off;
	r->end = hdr->body_off + hdr->body_len;
	r->endian = hdr->endian;
}

atspi_err_t atspi_dbus_call_get_pid(struct atspi_dbus_conn *conn, const char *bus_name,
				    uint32_t *out_pid)
{
	struct wire_buf b;
	uint32_t serial;
	size_t off;
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	atspi_err_t err;

	if (conn == NULL || bus_name == NULL || out_pid == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	serial = ++conn->next_serial;
	wb_begin_call(&b, serial, "org.freedesktop.DBus", "/org/freedesktop/DBus",
		      "org.freedesktop.DBus", "GetConnectionUnixProcessID", "s");
	off = b.len;
	wb_str(&b, bus_name);
	if (wb_finish(&b, off) != 0) {
		wb_free(&b);
		return ATSPI_ERR_NOMEM;
	}
	err = dbus_exchange(conn, &b, serial, &pkt, &hdr);
	wb_free(&b);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "u") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_u32(&r, out_pid) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_children(struct atspi_dbus_conn *conn, const char *dest,
					 const char *path, struct atspi_dbus_ref **out_refs,
					 size_t *out_count)
{
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	uint32_t arr_bytes = 0;
	size_t stop;
	struct atspi_dbus_ref *list = NULL;
	size_t n = 0, cap = 0;
	atspi_err_t err;

	if (out_refs == NULL || out_count == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	*out_refs = NULL;
	*out_count = 0;

	err = simple_call(conn, dest, path, ATSPI_IFACE_ACCESSIBLE, "GetChildren", &pkt, &hdr);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "a(so)") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_u32(&r, &arr_bytes) != 0 || wr_align(&r, 8u) != 0 || arr_bytes > r.end - r.pos) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	stop = r.pos + (size_t)arr_bytes;
	while (r.pos < stop) {
		char *bn = NULL, *op = NULL;
		if (wr_align(&r, 8u) != 0 || wr_str_dup(&r, &bn) != 0 || wr_str_dup(&r, &op) != 0) {
			free(bn);
			free(op);
			atspi_dbus_ref_list_free(list, n);
			free(pkt);
			return ATSPI_ERR_ACTION_FAILED;
		}
		if (n == cap) {
			size_t nc = cap == 0 ? 8u : cap * 2u;
			struct atspi_dbus_ref *next = realloc(list, nc * sizeof(*next));
			if (next == NULL) {
				free(bn);
				free(op);
				atspi_dbus_ref_list_free(list, n);
				free(pkt);
				return ATSPI_ERR_NOMEM;
			}
			list = next;
			cap = nc;
		}
		list[n].bus_name = bn;
		list[n].path = op;
		n++;
	}
	free(pkt);
	*out_refs = list;
	*out_count = n;
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_interfaces(struct atspi_dbus_conn *conn, const char *dest,
					   const char *path, char ***out_ifaces,
					   size_t *out_count)
{
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	uint32_t arr_bytes = 0;
	size_t stop;
	char **list = NULL;
	size_t n = 0, cap = 0;
	atspi_err_t err;

	if (out_ifaces == NULL || out_count == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	*out_ifaces = NULL;
	*out_count = 0;

	err = simple_call(conn, dest, path, ATSPI_IFACE_ACCESSIBLE, "GetInterfaces", &pkt, &hdr);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "as") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_u32(&r, &arr_bytes) != 0 || arr_bytes > r.end - r.pos) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	stop = r.pos + (size_t)arr_bytes;
	while (r.pos < stop) {
		char *s = NULL;
		if (wr_str_dup(&r, &s) != 0) {
			atspi_dbus_str_list_free(list, n);
			free(pkt);
			return ATSPI_ERR_ACTION_FAILED;
		}
		if (n == cap) {
			size_t nc = cap == 0 ? 8u : cap * 2u;
			char **next = realloc(list, nc * sizeof(*next));
			if (next == NULL) {
				free(s);
				atspi_dbus_str_list_free(list, n);
				free(pkt);
				return ATSPI_ERR_NOMEM;
			}
			list = next;
			cap = nc;
		}
		list[n++] = s;
	}
	free(pkt);
	*out_ifaces = list;
	*out_count = n;
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_role(struct atspi_dbus_conn *conn, const char *dest,
				     const char *path, uint32_t *out_role)
{
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	atspi_err_t err;

	if (out_role == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	err = simple_call(conn, dest, path, ATSPI_IFACE_ACCESSIBLE, "GetRole", &pkt, &hdr);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "u") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_u32(&r, out_role) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_role_name(struct atspi_dbus_conn *conn, const char *dest,
					  const char *path, char **out_name)
{
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	atspi_err_t err;

	if (out_name == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	*out_name = NULL;
	err = simple_call(conn, dest, path, ATSPI_IFACE_ACCESSIBLE, "GetRoleName", &pkt, &hdr);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "s") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_str_dup(&r, out_name) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_state(struct atspi_dbus_conn *conn, const char *dest,
				      const char *path, uint64_t *out_bits)
{
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	uint32_t arr_bytes = 0, w0 = 0, w1 = 0;
	size_t stop;
	atspi_err_t err;

	if (out_bits == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	*out_bits = 0;
	err = simple_call(conn, dest, path, ATSPI_IFACE_ACCESSIBLE, "GetState", &pkt, &hdr);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "au") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_u32(&r, &arr_bytes) != 0 || arr_bytes > r.end - r.pos) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	stop = r.pos + (size_t)arr_bytes;
	if (r.pos + 4u <= stop) {
		if (wr_u32(&r, &w0) != 0) {
			free(pkt);
			return ATSPI_ERR_ACTION_FAILED;
		}
	}
	if (r.pos + 4u <= stop) {
		if (wr_u32(&r, &w1) != 0) {
			free(pkt);
			return ATSPI_ERR_ACTION_FAILED;
		}
	}
	*out_bits = ((uint64_t)w0) | (((uint64_t)w1) << 32);
	free(pkt);
	return ATSPI_OK;
}

static atspi_err_t call_get_prop(struct atspi_dbus_conn *conn, const char *dest, const char *path,
				 const char *iface, const char *prop, uint8_t **out_pkt,
				 struct wire_hdr *out_hdr, struct wire_reader *out_r,
				 char *out_vsig, size_t vsig_cap)
{
	struct wire_buf b;
	uint32_t serial;
	size_t off;
	atspi_err_t err;

	if (conn == NULL || dest == NULL || path == NULL || iface == NULL || prop == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	serial = ++conn->next_serial;
	wb_begin_call(&b, serial, dest, path, "org.freedesktop.DBus.Properties", "Get", "ss");
	off = b.len;
	wb_str(&b, iface);
	wb_str(&b, prop);
	if (wb_finish(&b, off) != 0) {
		wb_free(&b);
		return ATSPI_ERR_NOMEM;
	}
	err = dbus_exchange(conn, &b, serial, out_pkt, out_hdr);
	wb_free(&b);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(out_hdr->signature, "v") != 0) {
		free(*out_pkt);
		*out_pkt = NULL;
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(*out_pkt, out_hdr, out_r);
	if (wr_str_copy(out_r, 1, out_vsig, vsig_cap) != 0) {
		free(*out_pkt);
		*out_pkt = NULL;
		return ATSPI_ERR_ACTION_FAILED;
	}
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_prop_string(struct atspi_dbus_conn *conn, const char *dest,
					    const char *path, const char *iface,
					    const char *prop, char **out_str)
{
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	char vsig[32];
	atspi_err_t err;

	if (out_str == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	*out_str = NULL;
	err = call_get_prop(conn, dest, path, iface, prop, &pkt, &hdr, &r, vsig, sizeof(vsig));
	if (err != ATSPI_OK)
		return err;
	if (strcmp(vsig, "s") != 0 || wr_str_dup(&r, out_str) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_prop_double(struct atspi_dbus_conn *conn, const char *dest,
					    const char *path, const char *iface,
					    const char *prop, double *out_val)
{
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	char vsig[32];
	atspi_err_t err;

	if (out_val == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	err = call_get_prop(conn, dest, path, iface, prop, &pkt, &hdr, &r, vsig, sizeof(vsig));
	if (err != ATSPI_OK)
		return err;
	if (strcmp(vsig, "d") == 0) {
		if (wr_f64(&r, out_val) != 0) {
			free(pkt);
			return ATSPI_ERR_ACTION_FAILED;
		}
	} else if (strcmp(vsig, "i") == 0) {
		int32_t iv = 0;
		if (wr_i32(&r, &iv) != 0) {
			free(pkt);
			return ATSPI_ERR_ACTION_FAILED;
		}
		*out_val = (double)iv;
	} else {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_prop_i32(struct atspi_dbus_conn *conn, const char *dest,
					 const char *path, const char *iface,
					 const char *prop, int32_t *out_val)
{
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	char vsig[32];
	atspi_err_t err;

	if (out_val == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	err = call_get_prop(conn, dest, path, iface, prop, &pkt, &hdr, &r, vsig, sizeof(vsig));
	if (err != ATSPI_OK)
		return err;
	if (strcmp(vsig, "i") != 0 || wr_i32(&r, out_val) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_set_prop_double(struct atspi_dbus_conn *conn, const char *dest,
					    const char *path, const char *iface,
					    const char *prop, double val)
{
	struct wire_buf b;
	uint32_t serial;
	size_t off;
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	atspi_err_t err;

	if (conn == NULL || dest == NULL || path == NULL || iface == NULL || prop == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	serial = ++conn->next_serial;
	wb_begin_call(&b, serial, dest, path, "org.freedesktop.DBus.Properties", "Set", "ssv");
	off = b.len;
	wb_str(&b, iface);
	wb_str(&b, prop);
	wb_sig(&b, "d");
	wb_f64(&b, val);
	if (wb_finish(&b, off) != 0) {
		wb_free(&b);
		return ATSPI_ERR_NOMEM;
	}
	err = dbus_exchange(conn, &b, serial, &pkt, &hdr);
	wb_free(&b);
	free(pkt);
	return err;
}

atspi_err_t atspi_dbus_call_get_extents(struct atspi_dbus_conn *conn, const char *dest,
					const char *path, uint32_t coord_type,
					struct atspi_rect *out_rect)
{
	struct wire_buf b;
	uint32_t serial;
	size_t off;
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	atspi_err_t err;

	if (conn == NULL || dest == NULL || path == NULL || out_rect == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	serial = ++conn->next_serial;
	wb_begin_call(&b, serial, dest, path, ATSPI_IFACE_COMPONENT, "GetExtents", "u");
	off = b.len;
	wb_u32(&b, coord_type);
	if (wb_finish(&b, off) != 0) {
		wb_free(&b);
		return ATSPI_ERR_NOMEM;
	}
	err = dbus_exchange(conn, &b, serial, &pkt, &hdr);
	wb_free(&b);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "(iiii)") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_align(&r, 8u) != 0 || wr_i32(&r, &out_rect->x) != 0 ||
	    wr_i32(&r, &out_rect->y) != 0 || wr_i32(&r, &out_rect->width) != 0 ||
	    wr_i32(&r, &out_rect->height) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_grab_focus(struct atspi_dbus_conn *conn, const char *dest,
				       const char *path, int *out_ok)
{
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	uint32_t ok_u = 0;
	atspi_err_t err;

	err = simple_call(conn, dest, path, ATSPI_IFACE_COMPONENT, "GrabFocus", &pkt, &hdr);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "b") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_u32(&r, &ok_u) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	if (out_ok != NULL)
		*out_ok = ok_u != 0u;
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_actions(struct atspi_dbus_conn *conn, const char *dest,
					const char *path, char ***out_names,
					size_t *out_count)
{
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	uint32_t arr_bytes = 0;
	size_t stop;
	char **list = NULL;
	size_t n = 0, cap = 0;
	atspi_err_t err;

	if (out_names == NULL || out_count == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	*out_names = NULL;
	*out_count = 0;

	err = simple_call(conn, dest, path, ATSPI_IFACE_ACTION, "GetActions", &pkt, &hdr);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "a(sss)") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_u32(&r, &arr_bytes) != 0 || wr_align(&r, 8u) != 0 || arr_bytes > r.end - r.pos) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	stop = r.pos + (size_t)arr_bytes;
	while (r.pos < stop) {
		char *nm = NULL;
		const char *skip_s = NULL;
		size_t skip_n = 0;
		if (wr_align(&r, 8u) != 0 || wr_str_dup(&r, &nm) != 0 ||
		    wr_str_raw(&r, 0, &skip_s, &skip_n) != 0 ||
		    wr_str_raw(&r, 0, &skip_s, &skip_n) != 0) {
			free(nm);
			atspi_dbus_str_list_free(list, n);
			free(pkt);
			return ATSPI_ERR_ACTION_FAILED;
		}
		if (n == cap) {
			size_t nc = cap == 0 ? 4u : cap * 2u;
			char **next = realloc(list, nc * sizeof(*next));
			if (next == NULL) {
				free(nm);
				atspi_dbus_str_list_free(list, n);
				free(pkt);
				return ATSPI_ERR_NOMEM;
			}
			list = next;
			cap = nc;
		}
		list[n++] = nm;
	}
	free(pkt);
	*out_names = list;
	*out_count = n;
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_action_name(struct atspi_dbus_conn *conn, const char *dest,
					    const char *path, int32_t index, char **out_name)
{
	struct wire_buf b;
	uint32_t serial;
	size_t off;
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	atspi_err_t err;

	if (conn == NULL || dest == NULL || path == NULL || out_name == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	*out_name = NULL;
	serial = ++conn->next_serial;
	wb_begin_call(&b, serial, dest, path, ATSPI_IFACE_ACTION, "GetName", "i");
	off = b.len;
	wb_i32(&b, index);
	if (wb_finish(&b, off) != 0) {
		wb_free(&b);
		return ATSPI_ERR_NOMEM;
	}
	err = dbus_exchange(conn, &b, serial, &pkt, &hdr);
	wb_free(&b);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "s") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_str_dup(&r, out_name) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_do_action(struct atspi_dbus_conn *conn, const char *dest,
				      const char *path, int32_t index, int *out_ok)
{
	struct wire_buf b;
	uint32_t serial, ok_u = 0;
	size_t off;
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	atspi_err_t err;

	if (conn == NULL || dest == NULL || path == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	serial = ++conn->next_serial;
	wb_begin_call(&b, serial, dest, path, ATSPI_IFACE_ACTION, "DoAction", "i");
	off = b.len;
	wb_i32(&b, index);
	if (wb_finish(&b, off) != 0) {
		wb_free(&b);
		return ATSPI_ERR_NOMEM;
	}
	err = dbus_exchange(conn, &b, serial, &pkt, &hdr);
	wb_free(&b);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "b") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_u32(&r, &ok_u) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	if (out_ok != NULL)
		*out_ok = ok_u != 0u;
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_get_text(struct atspi_dbus_conn *conn, const char *dest,
				     const char *path, int32_t start_offset, int32_t end_offset,
				     char **out_text)
{
	struct wire_buf b;
	uint32_t serial;
	size_t off;
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	atspi_err_t err;

	if (conn == NULL || dest == NULL || path == NULL || out_text == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	*out_text = NULL;
	serial = ++conn->next_serial;
	wb_begin_call(&b, serial, dest, path, ATSPI_IFACE_TEXT, "GetText", "ii");
	off = b.len;
	wb_i32(&b, start_offset);
	wb_i32(&b, end_offset);
	if (wb_finish(&b, off) != 0) {
		wb_free(&b);
		return ATSPI_ERR_NOMEM;
	}
	err = dbus_exchange(conn, &b, serial, &pkt, &hdr);
	wb_free(&b);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "s") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_str_dup(&r, out_text) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_set_text_contents(struct atspi_dbus_conn *conn, const char *dest,
					      const char *path, const char *text, int *out_ok)
{
	struct wire_buf b;
	uint32_t serial, ok_u = 0;
	size_t off;
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	atspi_err_t err;

	if (conn == NULL || dest == NULL || path == NULL || text == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	serial = ++conn->next_serial;
	wb_begin_call(&b, serial, dest, path, ATSPI_IFACE_EDITABLE_TEXT, "SetTextContents", "s");
	off = b.len;
	wb_str(&b, text);
	if (wb_finish(&b, off) != 0) {
		wb_free(&b);
		return ATSPI_ERR_NOMEM;
	}
	err = dbus_exchange(conn, &b, serial, &pkt, &hdr);
	wb_free(&b);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "b") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_u32(&r, &ok_u) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	if (out_ok != NULL)
		*out_ok = ok_u != 0u;
	return ATSPI_OK;
}

atspi_err_t atspi_dbus_call_select_child(struct atspi_dbus_conn *conn, const char *dest,
					 const char *path, int32_t child_index, int *out_ok)
{
	struct wire_buf b;
	uint32_t serial, ok_u = 0;
	size_t off;
	uint8_t *pkt = NULL;
	struct wire_hdr hdr;
	struct wire_reader r;
	atspi_err_t err;

	if (conn == NULL || dest == NULL || path == NULL)
		return ATSPI_ERR_INVALID_INPUT;
	serial = ++conn->next_serial;
	wb_begin_call(&b, serial, dest, path, ATSPI_IFACE_SELECTION, "SelectChild", "i");
	off = b.len;
	wb_i32(&b, child_index);
	if (wb_finish(&b, off) != 0) {
		wb_free(&b);
		return ATSPI_ERR_NOMEM;
	}
	err = dbus_exchange(conn, &b, serial, &pkt, &hdr);
	wb_free(&b);
	if (err != ATSPI_OK)
		return err;
	if (strcmp(hdr.signature, "b") != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	mk_body_reader(pkt, &hdr, &r);
	if (wr_u32(&r, &ok_u) != 0) {
		free(pkt);
		return ATSPI_ERR_ACTION_FAILED;
	}
	free(pkt);
	if (out_ok != NULL)
		*out_ok = ok_u != 0u;
	return ATSPI_OK;
}
