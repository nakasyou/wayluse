#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "../atspi_bus.h"
#include "../atspi_client.h"
#include "../atspi_convert.h"

struct tbuf {
	uint8_t *data;
	size_t len, cap;
};

static void tb_put(struct tbuf *b, const void *p, size_t n)
{
	if (b->len + n > b->cap) {
		size_t nc = b->cap ? b->cap * 2u : 256u;
		while (nc < b->len + n)
			nc *= 2u;
		b->data = realloc(b->data, nc);
		b->cap = nc;
	}
	memcpy(b->data + b->len, p, n);
	b->len += n;
}
static void tb_u8(struct tbuf *b, uint8_t v) { tb_put(b, &v, 1); }
static void tb_pad(struct tbuf *b, size_t a)
{
	while (b->len & (a - 1u))
		tb_u8(b, 0);
}
static void tb_u32(struct tbuf *b, uint32_t v)
{
	uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
	tb_pad(b, 4);
	tb_put(b, t, 4);
}
static void tb_i32(struct tbuf *b, int32_t v) { tb_u32(b, (uint32_t)v); }
static void tb_f64(struct tbuf *b, double v)
{
	uint64_t u = 0;
	size_t i;
	uint8_t t[8];
	memcpy(&u, &v, 8);
	for (i = 0; i < 8; i++)
		t[i] = (uint8_t)(u >> (8 * i));
	tb_pad(b, 8);
	tb_put(b, t, 8);
}
static void tb_str(struct tbuf *b, const char *s)
{
	uint32_t n = (uint32_t)strlen(s);
	tb_u32(b, n);
	tb_put(b, s, n + 1u);
}
static void tb_sig(struct tbuf *b, const char *s)
{
	uint8_t n = (uint8_t)strlen(s);
	tb_u8(b, n);
	tb_put(b, s, n + 1u);
}
static void tb_patch32(struct tbuf *b, size_t at, uint32_t v)
{
	b->data[at + 0] = (uint8_t)v;
	b->data[at + 1] = (uint8_t)(v >> 8);
	b->data[at + 2] = (uint8_t)(v >> 16);
	b->data[at + 3] = (uint8_t)(v >> 24);
}
static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}
static void rd_str(const uint8_t *p, size_t end, size_t *pos, char *out, size_t cap)
{
	uint32_t len;
	*pos = (*pos + 3u) & ~(size_t)3u;
	assert(*pos + 4u <= end);
	len = rd32(p + *pos);
	*pos += 4u;
	assert(*pos + len + 1u <= end);
	if (len >= cap)
		len = (uint32_t)(cap - 1u);
	memcpy(out, p + *pos, len);
	out[len] = '\0';
	*pos += rd32(p + *pos - 4u) + 1u;
}
static void rd_sig(const uint8_t *p, size_t end, size_t *pos, char *out, size_t cap)
{
	uint8_t len;
	assert(*pos + 1u <= end);
	len = p[(*pos)++];
	assert(*pos + len + 1u <= end);
	if (len >= cap)
		len = (uint8_t)(cap - 1u);
	memcpy(out, p + *pos, len);
	out[len] = '\0';
	*pos += p[*pos - 1] + 1u;
}

static size_t reply_begin(struct tbuf *b, uint32_t reply_serial, const char *sig)
{
	memset(b, 0, sizeof(*b));
	tb_u8(b, 'l');
	tb_u8(b, 2); /* METHOD_RETURN */
	tb_u8(b, 0);
	tb_u8(b, 1);
	tb_u32(b, 0);
	tb_u32(b, 100u + reply_serial);
	tb_u32(b, 0);
	tb_pad(b, 8);
	tb_u8(b, 5);
	tb_sig(b, "u");
	tb_u32(b, reply_serial);
	if (sig && sig[0]) {
		tb_pad(b, 8);
		tb_u8(b, 8);
		tb_sig(b, "g");
		tb_sig(b, sig);
	}
	tb_patch32(b, 12, (uint32_t)(b->len - 16u));
	tb_pad(b, 8);
	return b->len;
}

static void send_reply(int fd, struct tbuf *b, size_t body_off)
{
	size_t off = 0;
	tb_patch32(b, 4, (uint32_t)(b->len - body_off));
	while (off < b->len) {
		ssize_t n = send(fd, b->data + off, b->len - off, 0);
		assert(n > 0);
		off += (size_t)n;
	}
	free(b->data);
}

struct mock_state {
	int listen_fd;
	char a11y_addr[256];
	int is_session;
	int did_click;
	int grabbed_focus;
	double last_slider;
	char last_text[128];
};

static int read_exact(int fd, uint8_t *buf, size_t n)
{
	size_t off = 0;
	while (off < n) {
		ssize_t r = recv(fd, buf + off, n - off, 0);
		if (r <= 0)
			return -1;
		off += (size_t)r;
	}
	return 0;
}

static void handle_conn(int fd, struct mock_state *st)
{
	uint8_t nul;
	char line[256];
	size_t lpos = 0;

	if (recv(fd, &nul, 1, 0) != 1)
		goto done;
	for (;;) {
		char ch;
		ssize_t r = recv(fd, &ch, 1, 0);
		if (r <= 0)
			goto done;
		if (lpos + 1u < sizeof(line))
			line[lpos++] = ch;
		if (lpos >= 2u && line[lpos - 2u] == '\r' && line[lpos - 1u] == '\n') {
			line[lpos] = '\0';
			if (strncmp(line, "AUTH ", 5) == 0) {
				const char *ok = "OK deadbeef\r\n";
				assert(send(fd, ok, strlen(ok), 0) > 0);
			} else if (strcmp(line, "BEGIN\r\n") == 0) {
				break;
			}
			lpos = 0;
		}
	}

	for (;;) {
		uint8_t hdr16[16], *pkt;
		uint32_t body_len, fields_len, serial;
		size_t body_off, total, pos = 16;
		char path[128] = "", iface[128] = "", member[128] = "", sig[64] = "";
		struct tbuf rep;
		size_t roff;

		if (read_exact(fd, hdr16, 16) < 0)
			break;
		body_len = rd32(hdr16 + 4);
		serial = rd32(hdr16 + 8);
		fields_len = rd32(hdr16 + 12);
		body_off = (16u + fields_len + 7u) & ~(size_t)7u;
		total = body_off + body_len;
		pkt = malloc(total);
		memcpy(pkt, hdr16, 16);
		if (total > 16u && read_exact(fd, pkt + 16, total - 16u) < 0) {
			free(pkt);
			break;
		}
		while (pos < 16u + fields_len) {
			uint8_t code;
			char fsig[16], dummy[256];
			pos = (pos + 7u) & ~(size_t)7u;
			if (pos >= 16u + fields_len)
				break;
			code = pkt[pos++];
			rd_sig(pkt, 16u + fields_len, &pos, fsig, sizeof(fsig));
			if (code == 1)
				rd_str(pkt, 16u + fields_len, &pos, path, sizeof(path));
			else if (code == 2)
				rd_str(pkt, 16u + fields_len, &pos, iface, sizeof(iface));
			else if (code == 3)
				rd_str(pkt, 16u + fields_len, &pos, member, sizeof(member));
			else if (code == 8)
				rd_sig(pkt, 16u + fields_len, &pos, sig, sizeof(sig));
			else if (fsig[0] == 'u') {
				pos = (pos + 3u) & ~(size_t)3u;
				pos += 4u;
			} else
				rd_str(pkt, 16u + fields_len, &pos, dummy, sizeof(dummy));
		}

		if (strcmp(member, "Hello") == 0) {
			roff = reply_begin(&rep, serial, "s");
			tb_str(&rep, ":1.1");
			send_reply(fd, &rep, roff);
		} else if (st->is_session && strcmp(member, "GetAddress") == 0) {
			roff = reply_begin(&rep, serial, "s");
			tb_str(&rep, st->a11y_addr);
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "GetConnectionUnixProcessID") == 0) {
			roff = reply_begin(&rep, serial, "u");
			tb_u32(&rep, 4242u);
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "GetChildren") == 0) {
			size_t arr_at, start;
			roff = reply_begin(&rep, serial, "a(so)");
			tb_pad(&rep, 4);
			arr_at = rep.len;
			tb_u32(&rep, 0);
			tb_pad(&rep, 8);
			start = rep.len;
			if (strcmp(path, ATSPI_ROOT_PATH) == 0) {
				tb_pad(&rep, 8);
				tb_str(&rep, ":1.55");
				tb_str(&rep, "/app");
			} else if (strcmp(path, "/app") == 0) {
				tb_pad(&rep, 8);
				tb_str(&rep, ":1.55");
				tb_str(&rep, "/win");
			} else if (strcmp(path, "/win") == 0) {
				tb_pad(&rep, 8);
				tb_str(&rep, ":1.55");
				tb_str(&rep, "/btn");
				tb_pad(&rep, 8);
				tb_str(&rep, ":1.55");
				tb_str(&rep, "/entry");
				tb_pad(&rep, 8);
				tb_str(&rep, ":1.55");
				tb_str(&rep, "/slider");
				tb_pad(&rep, 8);
				tb_str(&rep, ":1.55");
				tb_str(&rep, "/web");
				tb_pad(&rep, 8);
				tb_str(&rep, ":1.55");
				tb_str(&rep, ATSPI_NULL_PATH);
			} else if (strcmp(path, "/web") == 0) {
				tb_pad(&rep, 8);
				tb_str(&rep, ":1.55");
				tb_str(&rep, "/web/should_be_pruned");
			}
			tb_patch32(&rep, arr_at, (uint32_t)(rep.len - start));
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "GetInterfaces") == 0) {
			size_t arr_at, start;
			roff = reply_begin(&rep, serial, "as");
			arr_at = rep.len;
			tb_u32(&rep, 0);
			start = rep.len;
			tb_str(&rep, ATSPI_IFACE_ACCESSIBLE);
			tb_str(&rep, ATSPI_IFACE_COMPONENT);
			if (strcmp(path, "/btn") == 0)
				tb_str(&rep, ATSPI_IFACE_ACTION);
			else if (strcmp(path, "/entry") == 0) {
				tb_str(&rep, ATSPI_IFACE_TEXT);
				tb_str(&rep, ATSPI_IFACE_EDITABLE_TEXT);
			} else if (strcmp(path, "/slider") == 0) {
				tb_str(&rep, ATSPI_IFACE_VALUE);
			}
			tb_patch32(&rep, arr_at, (uint32_t)(rep.len - start));
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "GetRoleName") == 0) {
			roff = reply_begin(&rep, serial, "s");
			if (strcmp(path, "/app") == 0)
				tb_str(&rep, "application");
			else if (strcmp(path, "/win") == 0)
				tb_str(&rep, "frame");
			else if (strcmp(path, "/btn") == 0)
				tb_str(&rep, "push button");
			else if (strcmp(path, "/entry") == 0)
				tb_str(&rep, "entry");
			else if (strcmp(path, "/slider") == 0)
				tb_str(&rep, "slider");
			else if (strcmp(path, "/web") == 0)
				tb_str(&rep, "document web");
			else
				tb_str(&rep, "panel");
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "GetState") == 0) {
			uint32_t low = (1u << ATSPI_STATE_ENABLED) | (1u << ATSPI_STATE_VISIBLE) |
				       (1u << ATSPI_STATE_SHOWING);
			if (strcmp(path, "/entry") == 0)
				low |= (1u << ATSPI_STATE_EDITABLE) | (1u << ATSPI_STATE_FOCUSABLE);
			roff = reply_begin(&rep, serial, "au");
			tb_u32(&rep, 8);
			tb_u32(&rep, low);
			tb_u32(&rep, 0);
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "Get") == 0) {
			size_t bpos = body_off;
			char piface[128], prop[128];
			rd_str(pkt, total, &bpos, piface, sizeof(piface));
			rd_str(pkt, total, &bpos, prop, sizeof(prop));
			if (strcmp(prop, "Name") == 0) {
				roff = reply_begin(&rep, serial, "v");
				tb_sig(&rep, "s");
				if (strcmp(path, "/app") == 0)
					tb_str(&rep, "Chromium");
				else if (strcmp(path, "/win") == 0)
					tb_str(&rep, "Example Window");
				else if (strcmp(path, "/btn") == 0)
					tb_str(&rep, "Reload");
				else if (strcmp(path, "/entry") == 0)
					tb_str(&rep, "Address bar");
				else if (strcmp(path, "/slider") == 0)
					tb_str(&rep, "Zoom");
				else if (strcmp(path, "/web") == 0)
					tb_str(&rep, "Example Page");
				else
					tb_str(&rep, "Node");
				send_reply(fd, &rep, roff);
			} else if (strcmp(prop, "CurrentValue") == 0) {
				roff = reply_begin(&rep, serial, "v");
				tb_sig(&rep, "d");
				tb_f64(&rep, st->last_slider);
				send_reply(fd, &rep, roff);
			} else if (strcmp(prop, "CharacterCount") == 0) {
				roff = reply_begin(&rep, serial, "v");
				tb_sig(&rep, "i");
				tb_i32(&rep, (int32_t)strlen(st->last_text));
				send_reply(fd, &rep, roff);
			} else {
				roff = reply_begin(&rep, serial, "v");
				tb_sig(&rep, "s");
				tb_str(&rep, "");
				send_reply(fd, &rep, roff);
			}
		} else if (strcmp(member, "Set") == 0) {
			size_t bpos = body_off;
			char piface[128], prop[128], vsig[16];
			uint64_t bits;
			double dv = 0.0;
			rd_str(pkt, total, &bpos, piface, sizeof(piface));
			rd_str(pkt, total, &bpos, prop, sizeof(prop));
			rd_sig(pkt, total, &bpos, vsig, sizeof(vsig));
			bpos = (bpos + 7u) & ~(size_t)7u;
			bits = (uint64_t)rd32(pkt + bpos) |
			       ((uint64_t)rd32(pkt + bpos + 4u) << 32);
			memcpy(&dv, &bits, 8);
			st->last_slider = dv;
			roff = reply_begin(&rep, serial, NULL);
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "GetExtents") == 0) {
			roff = reply_begin(&rep, serial, "(iiii)");
			tb_pad(&rep, 8);
			if (strcmp(path, "/btn") == 0) {
				tb_i32(&rep, 10);
				tb_i32(&rep, 20);
				tb_i32(&rep, 40);
				tb_i32(&rep, 30);
			} else {
				tb_i32(&rep, 0);
				tb_i32(&rep, 0);
				tb_i32(&rep, 800);
				tb_i32(&rep, 600);
			}
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "GetActions") == 0) {
			size_t arr_at, start;
			roff = reply_begin(&rep, serial, "a(sss)");
			tb_pad(&rep, 4);
			arr_at = rep.len;
			tb_u32(&rep, 0);
			tb_pad(&rep, 8);
			start = rep.len;
			if (strcmp(path, "/btn") == 0) {
				tb_pad(&rep, 8);
				tb_str(&rep, "press");
				tb_str(&rep, "Press button");
				tb_str(&rep, "");
			}
			tb_patch32(&rep, arr_at, (uint32_t)(rep.len - start));
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "DoAction") == 0) {
			st->did_click = 1;
			roff = reply_begin(&rep, serial, "b");
			tb_u32(&rep, 1);
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "GetText") == 0) {
			roff = reply_begin(&rep, serial, "s");
			tb_str(&rep, st->last_text);
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "SetTextContents") == 0) {
			size_t bpos = body_off;
			rd_str(pkt, total, &bpos, st->last_text, sizeof(st->last_text));
			roff = reply_begin(&rep, serial, "b");
			tb_u32(&rep, 1);
			send_reply(fd, &rep, roff);
		} else if (strcmp(member, "GrabFocus") == 0) {
			st->grabbed_focus = 1;
			roff = reply_begin(&rep, serial, "b");
			tb_u32(&rep, 1);
			send_reply(fd, &rep, roff);
		}
		free(pkt);
	}
done:
	close(fd);
}

static void *server_thread(void *arg)
{
	struct mock_state *st = arg;
	for (;;) {
		int cfd = accept(st->listen_fd, NULL, NULL);
		if (cfd < 0)
			break;
		handle_conn(cfd, st);
	}
	return NULL;
}

static int bind_unix(const char *path)
{
	struct sockaddr_un un;
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	assert(fd >= 0);
	unlink(path);
	memset(&un, 0, sizeof(un));
	un.sun_family = AF_UNIX;
	strcpy(un.sun_path, path);
	assert(bind(fd, (struct sockaddr *)&un, sizeof(un)) == 0);
	assert(listen(fd, 8) == 0);
	return fd;
}

int main(void)
{
	char sess_sock[96], a11y_sock[96], sess_addr[128];
	struct mock_state sess_st, a11y_st;
	pthread_t t_sess, t_a11y;
	struct atspi_client *client;
	struct atspi_app_list apps;
	struct atspi_node *root = NULL;
	struct atspi_walk_opts opts = { 256, 16, 1 };
	struct atspi_rect rect;

	snprintf(sess_sock, sizeof(sess_sock), "/tmp/atspi-test-sess-%d.sock", (int)getpid());
	snprintf(a11y_sock, sizeof(a11y_sock), "/tmp/atspi-test-a11y-%d.sock", (int)getpid());
	snprintf(sess_addr, sizeof(sess_addr), "unix:path=%s", sess_sock);

	memset(&sess_st, 0, sizeof(sess_st));
	memset(&a11y_st, 0, sizeof(a11y_st));
	snprintf(a11y_st.a11y_addr, sizeof(a11y_st.a11y_addr), "unix:path=%s", a11y_sock);
	snprintf(sess_st.a11y_addr, sizeof(sess_st.a11y_addr), "%s", a11y_st.a11y_addr);
	a11y_st.last_slider = 1.0;
	strcpy(a11y_st.last_text, "https://initial.test");

	sess_st.is_session = 1;
	sess_st.listen_fd = bind_unix(sess_sock);
	a11y_st.is_session = 0;
	a11y_st.listen_fd = bind_unix(a11y_sock);

	assert(pthread_create(&t_sess, NULL, server_thread, &sess_st) == 0);
	assert(pthread_create(&t_a11y, NULL, server_thread, &a11y_st) == 0);

	/* Test session-bus discovery via org.a11y.Bus.GetAddress (AT_SPI_BUS_ADDRESS unset). */
	unsetenv("AT_SPI_BUS_ADDRESS");
	setenv("DBUS_SESSION_BUS_ADDRESS", sess_addr, 1);

	assert(atspi_is_available() == 1);
	client = atspi_client_new();
	assert(client != NULL);
	assert(strcmp(atspi_client_backend(client), "dbus") == 0);

	assert(atspi_client_list_apps(client, &apps) == ATSPI_OK);
	assert(apps.count == 1);
	assert(apps.apps[0].pid == 4242u);
	assert(strcmp(apps.apps[0].name, "Chromium") == 0);
	atspi_app_list_free(&apps);

	assert(atspi_client_snapshot_window(client, 4242u, "chromium", "Example Window", &opts,
					    &root) == ATSPI_OK);
	assert(root != NULL);
	assert(root->nchildren == 4); /* null sentinel skipped */
	assert(strcmp(root->children[0]->name, "Reload") == 0);
	assert(root->children[0]->has_bounds && root->children[0]->bounds.x == 10 &&
	       root->children[0]->bounds.width == 40);
	assert(root->children[1]->value &&
	       strcmp(root->children[1]->value, "https://initial.test") == 0);
	assert(root->children[3]->role == ATSPI_ROLE_DOCUMENT_WEB);
	assert(root->children[3]->nchildren == 0); /* pruned at document_web */

	assert(atspi_client_do_action(client, ":1.55", "/btn", "click") == ATSPI_OK);
	assert(a11y_st.did_click == 1);

	assert(atspi_client_set_text(client, ":1.55", "/entry", "https://example.org") == ATSPI_OK);
	assert(strcmp(a11y_st.last_text, "https://example.org") == 0);

	assert(atspi_client_set_value(client, ":1.55", "/slider", 1.5) == ATSPI_OK);
	assert(a11y_st.last_slider == 1.5);

	assert(atspi_client_grab_focus(client, ":1.55", "/entry") == ATSPI_OK);
	assert(a11y_st.grabbed_focus == 1);

	assert(atspi_client_get_extents(client, ":1.55", "/btn", &rect) == ATSPI_OK);
	assert(rect.x == 10 && rect.y == 20 && rect.width == 40 && rect.height == 30);

	atspi_node_free(root);
	atspi_client_free(client);
	shutdown(sess_st.listen_fd, SHUT_RDWR);
	shutdown(a11y_st.listen_fd, SHUT_RDWR);
	close(sess_st.listen_fd);
	close(a11y_st.listen_fd);
	pthread_join(t_sess, NULL);
	pthread_join(t_a11y, NULL);
	unlink(sess_sock);
	unlink(a11y_sock);
	printf("atspi dbus roundtrip ok\n");
	return 0;
}
