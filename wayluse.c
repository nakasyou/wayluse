/* wayluse - a transparent Wayland socket proxy
 *
 * Creates a new UNIX socket in $XDG_RUNTIME_DIR and relays all traffic
 * (including SCM_RIGHTS file descriptors, which Wayland uses for shm
 * pools, dma-bufs, keymaps, ...) to the real compositor socket.
 *
 *   wayluse &                         # creates $XDG_RUNTIME_DIR/wayluse
 *   WAYLAND_DISPLAY=wayluse foot      # foot connects through the proxy
 *   wayluse -- foot                   # spawn foot under the proxy directly
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "dump.h"
#include "x11dump.h"

#define CHUNK_SIZE      (16 * 1024)
#define MAX_FDS         253 /* SCM_MAX_FD */
#define MAX_QUEUE_BYTES (4 * 1024 * 1024)

static int verbose;
static int dump_enabled = 1;
static volatile sig_atomic_t stop_flag;
static volatile sig_atomic_t child_flag;

struct chunk {
	struct chunk *next;
	size_t off, len;
	int nfds;
	int fds[MAX_FDS];
	unsigned char data[CHUNK_SIZE];
};

struct queue {
	struct chunk *head, *tail;
	size_t bytes; /* unsent */
};

struct conn {
	int cfd, ufd;        /* client socket / upstream socket */
	bool c_eof, u_eof;   /* that side's read reached EOF */
	bool up_shut, cl_shut; /* shutdown(SHUT_WR) already sent */
	bool dead;
	int id;
	struct dump_state *ds;
	struct x11_state *xs;
	uint64_t bytes_up, bytes_down;
	struct queue to_up;  /* client -> upstream */
	struct queue to_cl;  /* upstream -> client */
	struct conn *next;
};

static void on_signal(int sig) { stop_flag = sig; }
static void on_sigchld(int sig) { (void)sig; child_flag = 1; }

static void die(const char *msg)
{
	fprintf(stderr, "wayluse: %s: %s\n", msg, strerror(errno));
	exit(1);
}

static void queue_push(struct queue *q, struct chunk *c)
{
	c->next = NULL;
	if (q->tail)
		q->tail->next = c;
	else
		q->head = c;
	q->tail = c;
	q->bytes += c->len;
}

static void queue_free(struct queue *q)
{
	struct chunk *c = q->head;
	while (c) {
		struct chunk *next = c->next;
		for (int i = 0; i < c->nfds; i++)
			close(c->fds[i]);
		free(c);
		c = next;
	}
	q->head = q->tail = NULL;
	q->bytes = 0;
}

/* Read one batch into a new chunk appended to q.
 * Returns 1 if more data may follow, 0 on orderly EOF, -1 on fatal error. */
static int pump_read(int fd, struct queue *q, struct conn *cn, int dir)
{
	struct chunk *c = calloc(1, sizeof(*c));
	if (!c)
		return -1;

	char control[CMSG_SPACE(MAX_FDS * sizeof(int))];
	struct iovec iov = { c->data, CHUNK_SIZE };
	struct msghdr msg = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = control,
		.msg_controllen = sizeof(control),
	};

	ssize_t n;
	do {
		n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
	} while (n < 0 && errno == EINTR);

	if (n > 0) {
		if (msg.msg_flags & MSG_CTRUNC) {
			/* dropped fds would desynchronise the fd queue */
			free(c);
			errno = EPROTO;
			return -1;
		}
		c->len = (size_t)n;
		for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg); cm;
		     cm = CMSG_NXTHDR(&msg, cm)) {
			if (cm->cmsg_level != SOL_SOCKET ||
			    cm->cmsg_type != SCM_RIGHTS)
				continue;
			int cnt = (int)((cm->cmsg_len - CMSG_LEN(0)) /
					sizeof(int));
			int *fds = (int *)CMSG_DATA(cm);
			for (int i = 0; i < cnt && c->nfds < MAX_FDS; i++)
				c->fds[c->nfds++] = fds[i];
		}
		queue_push(q, c);
		if (cn->ds)
			dump_feed(cn->ds, dir, c->data, c->len, c->fds, c->nfds);
		if (cn->xs)
			x11_feed(cn->xs, dir, c->data, c->len, c->fds, c->nfds);
		return 1;
	}

	free(c);
	if (n == 0 || errno == ECONNRESET)
		return 0;
	if (errno == EAGAIN || errno == EWOULDBLOCK)
		return 1;
	return -1;
}

/* Flush as much of q as possible to fd. Returns 0 or -1 on fatal error. */
static int pump_write(int fd, struct queue *q, uint64_t *total)
{
	while (q->head) {
		struct chunk *c = q->head;
		struct iovec iov = { c->data + c->off, c->len - c->off };
		char control[CMSG_SPACE(MAX_FDS * sizeof(int))];
		struct msghdr msg = {
			.msg_iov = &iov,
			.msg_iovlen = 1,
		};

		if (c->nfds > 0) {
			msg.msg_control = control;
			msg.msg_controllen =
				CMSG_SPACE(c->nfds * sizeof(int));
			struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
			cm->cmsg_level = SOL_SOCKET;
			cm->cmsg_type = SCM_RIGHTS;
			cm->cmsg_len = CMSG_LEN(c->nfds * sizeof(int));
			memcpy(CMSG_DATA(cm), c->fds, c->nfds * sizeof(int));
		}

		ssize_t n;
		do {
			n = sendmsg(fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
		} while (n < 0 && errno == EINTR);

		if (n > 0) {
			c->off += (size_t)n;
			q->bytes -= (size_t)n;
			*total += (size_t)n;
			/* SCM_RIGHTS travel with the first byte written;
			 * once n > 0 the fd batch has been handed over */
			for (int i = 0; i < c->nfds; i++)
				close(c->fds[i]);
			c->nfds = 0;
			if (c->off == c->len) {
				q->head = c->next;
				if (!q->head)
					q->tail = NULL;
				free(c);
				continue;
			}
			return 0; /* partial write, retry on next POLLOUT */
		}
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			return 0;
		return -1;
	}
	return 0;
}

/* Bind + listen on a UNIX socket. If abstract, path becomes the
 * Linux abstract name (leading NUL); else it's a filesystem path
 * which is unlinked first. Returns fd or -1. */
static int listen_unix(const char *path, bool abstract)
{
	int fd = socket(AF_UNIX,
			SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0)
		return -1;

	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (abstract) {
		size_t pl = strlen(path);
		if (pl + 1 >= sizeof(addr.sun_path)) {
			close(fd);
			errno = ENAMETOOLONG;
			return -1;
		}
		memcpy(addr.sun_path + 1, path, pl);
	} else {
		if (strlen(path) >= sizeof(addr.sun_path)) {
			close(fd);
			errno = ENAMETOOLONG;
			return -1;
		}
		strcpy(addr.sun_path, path);
		unlink(path);
	}
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		int e = errno;
		close(fd);
		errno = e;
		return -1;
	}
	if (listen(fd, 64) < 0) {
		int e = errno;
		close(fd);
		errno = e;
		return -1;
	}
	return fd;
}

static int connect_upstream(const char *path)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;

	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (strlen(path) >= sizeof(addr.sun_path)) {
		close(fd);
		errno = ENAMETOOLONG;
		return -1;
	}
	strcpy(addr.sun_path, path);

	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(fd);
		return -1;
	}

	int fl = fcntl(fd, F_GETFL);
	fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	return fd;
}

static void conn_free(struct conn *c)
{
	if (verbose)
		fprintf(stderr,
			"wayluse: client %d disconnected "
			"(%llu bytes up, %llu down)\n",
			c->id, (unsigned long long)c->bytes_up,
			(unsigned long long)c->bytes_down);
	dump_free(c->ds);
	x11_free(c->xs);
	close(c->cfd);
	close(c->ufd);
	queue_free(&c->to_up);
	queue_free(&c->to_cl);
	free(c);
}

static void usage(FILE *f)
{
	fprintf(f,
		"usage: wayluse [-n name] [-u upstream] [-v] [-q] [-- command [args...]]\n"
		"       wayluse -x DISPLAY [-u :upstream] [-v] [-q] [-- command [args...]]\n"
		"\n"
		"Transparent Wayland socket proxy. Creates a socket in\n"
		"$XDG_RUNTIME_DIR that relays clients to the real compositor\n"
		"and dumps the parsed protocol to stdout.\n"
		"\n"
		"  -n NAME   socket name to create        (default: wayluse)\n"
		"  -u NAME   upstream display to proxy to\n"
		"            (default: $WAYLAND_DISPLAY, or wayland-0)\n"
		"  -x N      X11 mode: create display :N proxying $DISPLAY\n"
		"            (use with XWayland/xwayland-satellite)\n"
		"  -q        quiet: relay only, no protocol dump\n"
		"  -v        verbose logging to stderr\n"
		"  -h        this help\n"
		"\n"
		"Without COMMAND, runs in the foreground until killed:\n"
		"  wayluse &\n"
		"  WAYLAND_DISPLAY=wayluse foot\n"
		"  wayluse -x 66 &\n"
		"  DISPLAY=:66 xterm\n"
		"\n"
		"With COMMAND, spawns it with WAYLAND_DISPLAY/DISPLAY set and exits with it:\n"
		"  wayluse -- foot\n"
		"  wayluse -x 66 -- xterm\n");
}

int main(int argc, char **argv)
{
	const char *name = "wayluse";
	const char *upstream = NULL;
	int x_display = -1;

	int opt;
	while ((opt = getopt(argc, argv, "n:u:x:vqh")) != -1) {
		switch (opt) {
		case 'n': name = optarg; break;
		case 'u': upstream = optarg; break;
		case 'x': x_display = atoi(optarg); break;
		case 'v': verbose = 1; break;
		case 'q': dump_enabled = 0; break;
		case 'h': usage(stdout); return 0;
		default: usage(stderr); return 2;
		}
	}
	if (x_display < -1 || x_display > 99) {
		fprintf(stderr, "wayluse: bad display number for -x\n");
		return 2;
	}
	char **cmd = argv + optind;

	setvbuf(stdout, NULL, _IOLBF, 0);

	const char *runtime = getenv("XDG_RUNTIME_DIR");
	char sock_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	char up_path[sizeof(((struct sockaddr_un *)0)->sun_path)];

	if (x_display >= 0) {
		snprintf(sock_path, sizeof(sock_path),
			 "/tmp/.X11-unix/X%d", x_display);
		if (!upstream)
			upstream = getenv("DISPLAY");
		if (!upstream || !*upstream)
			upstream = ":0";
		if (upstream[0] == '/') {
			snprintf(up_path, sizeof(up_path), "%s", upstream);
		} else {
			const char *d = upstream;
			if (*d == ':')
				d++;
			snprintf(up_path, sizeof(up_path),
				 "/tmp/.X11-unix/X%d", atoi(d));
		}
	} else {
		if (!runtime || !*runtime) {
			fprintf(stderr, "wayluse: XDG_RUNTIME_DIR is not set\n");
			return 1;
		}
		if (!upstream)
			upstream = getenv("WAYLAND_DISPLAY");
		if (!upstream || !*upstream)
			upstream = "wayland-0";

		int rl = snprintf(sock_path, sizeof(sock_path),
				  name[0] == '/' ? "%s" : "%s/%s",
				  name[0] == '/' ? name : runtime,
				  name[0] == '/' ? NULL : name);
		int ul = snprintf(up_path, sizeof(up_path),
				  upstream[0] == '/' ? "%s" : "%s/%s",
				  upstream[0] == '/' ? upstream : runtime,
				  upstream[0] == '/' ? NULL : upstream);
		if (rl < 0 || (size_t)rl >= sizeof(sock_path) ||
		    ul < 0 || (size_t)ul >= sizeof(up_path)) {
			fprintf(stderr, "wayluse: socket path too long\n");
			return 1;
		}
	}

	char *lock_path = NULL;
	int lock_fd = -1;
	int listen_fds[2];
	int nlisten = 0;

	if (x_display >= 0) {
		/* Linux X clients try the abstract socket first, then the
		 * filesystem one; provide both. No .lock convention here. */
		int afd = listen_unix(sock_path, true);
		if (afd < 0) {
			fprintf(stderr,
				"wayluse: X display :%d is in use or unbindable: %s\n",
				x_display, strerror(errno));
			return 1;
		}
		listen_fds[nlisten++] = afd;
		int ffd = listen_unix(sock_path, false);
		if (ffd < 0)
			die("bind");
		listen_fds[nlisten++] = ffd;
	} else {
		/* Lock file reserves the display name, like libwayland-server. */
		size_t llen = strlen(sock_path) + 6;
		lock_path = malloc(llen);
		if (!lock_path)
			die("malloc");
		snprintf(lock_path, llen, "%s.lock", sock_path);

		lock_fd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
		if (lock_fd < 0)
			die("cannot create lock file");
		if (flock(lock_fd, LOCK_EX | LOCK_NB) < 0) {
			if (errno == EWOULDBLOCK)
				fprintf(stderr, "wayluse: display name '%s' is already in use\n",
					name);
			else
				perror("wayluse: flock");
			return 1;
		}

		int lfd = listen_unix(sock_path, false);
		if (lfd < 0)
			die("bind");
		listen_fds[nlisten++] = lfd;
	}

	if (x_display >= 0) {
		fprintf(stderr, "wayluse: listening on %s (X :%d)\n",
			sock_path, x_display);
		fprintf(stderr, "wayluse: proxying to %s\n", up_path);
		fprintf(stderr,
			"wayluse: run clients with: DISPLAY=:%d <command>\n",
			x_display);
	} else {
		fprintf(stderr, "wayluse: listening on %s\n", sock_path);
		fprintf(stderr, "wayluse: proxying to %s\n", up_path);
		fprintf(stderr, "wayluse: run clients with: WAYLAND_DISPLAY=%s <command>\n",
			name);
	}

	struct sigaction sa = { .sa_handler = on_signal };
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGQUIT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	struct sigaction sc = { .sa_handler = on_sigchld };
	sigemptyset(&sc.sa_mask);
	sigaction(SIGCHLD, &sc, NULL);

	pid_t child = -1;
	if (*cmd) {
		char disp[16];
		snprintf(disp, sizeof(disp), ":%d", x_display);
		child = fork();
		if (child == 0) {
			if (x_display >= 0)
				setenv("DISPLAY", disp, 1);
			else
				setenv("WAYLAND_DISPLAY", name, 1);
			execvp(cmd[0], cmd);
			fprintf(stderr, "wayluse: execvp %s: %s\n",
				cmd[0], strerror(errno));
			_exit(127);
		}
		if (child < 0)
			perror("wayluse: fork");
	}

	struct conn *conns = NULL;
	int next_id = 0;

	while (!stop_flag && !(child_flag && child > 0)) {
		size_t nconn = 0;
		for (struct conn *c = conns; c; c = c->next)
			nconn++;

		struct pollfd *pfds = malloc((nlisten + 2 * nconn) * sizeof(*pfds));
		struct conn **carr = malloc((nconn ? nconn : 1) * sizeof(*carr));
		if (!pfds || !carr)
			die("malloc");

		for (int l = 0; l < nlisten; l++) {
			pfds[l].fd = listen_fds[l];
			pfds[l].events = POLLIN;
			pfds[l].revents = 0;
		}

		size_t i = 0;
		for (struct conn *c = conns; c; c = c->next, i++) {
			struct pollfd *pc = &pfds[nlisten + 2 * i];
			struct pollfd *pu = &pfds[nlisten + 2 * i + 1];
			carr[i] = c;
			pc->fd = c->cfd;
			pu->fd = c->ufd;
			pc->events = pu->events = 0;
			pc->revents = pu->revents = 0;
			if (!c->c_eof && c->to_up.bytes < MAX_QUEUE_BYTES)
				pc->events |= POLLIN;
			if (c->to_cl.head)
				pc->events |= POLLOUT;
			if (!c->u_eof && c->to_cl.bytes < MAX_QUEUE_BYTES)
				pu->events |= POLLIN;
			if (c->to_up.head)
				pu->events |= POLLOUT;
		}

		int r = poll(pfds, nlisten + 2 * nconn, -1);
		if (r < 0) {
			free(pfds);
			free(carr);
			if (errno == EINTR)
				continue;
			perror("wayluse: poll");
			break;
		}

		bool lerr = false;
		for (int l = 0; l < nlisten; l++) {
			if (pfds[l].revents & (POLLERR | POLLNVAL)) {
				fprintf(stderr, "wayluse: listen socket error\n");
				lerr = true;
				break;
			}
			if (!(pfds[l].revents & POLLIN))
				continue;
			for (;;) {
				int cfd = accept4(listen_fds[l], NULL, NULL,
						  SOCK_CLOEXEC | SOCK_NONBLOCK);
				if (cfd < 0)
					break;
				int ufd = connect_upstream(up_path);
				if (ufd < 0) {
					if (verbose)
						fprintf(stderr,
							"wayluse: upstream connect failed: %s\n",
							strerror(errno));
					close(cfd);
					continue;
				}
				struct conn *c = calloc(1, sizeof(*c));
				if (!c)
					die("malloc");
				c->cfd = cfd;
				c->ufd = ufd;
				c->id = ++next_id;
				if (dump_enabled) {
					if (x_display >= 0)
						c->xs = x11_new(c->id);
					else
						c->ds = dump_new(c->id);
				}
				c->next = conns;
				conns = c;
				if (verbose)
					fprintf(stderr,
						"wayluse: client %d connected\n",
						c->id);
			}
		}
		if (lerr) {
			free(pfds);
			free(carr);
			break;
		}

		for (i = 0; i < nconn; i++) {
			struct conn *c = carr[i];
			short rc = pfds[nlisten + 2 * i].revents;
			short ru = pfds[nlisten + 2 * i + 1].revents;

			if (rc & (POLLERR | POLLNVAL) ||
			    ru & (POLLERR | POLLNVAL)) {
				c->dead = true;
				continue;
			}
			if ((rc & POLLOUT) &&
			    pump_write(c->cfd, &c->to_cl, &c->bytes_down) < 0) {
				c->dead = true;
				continue;
			}
			if ((ru & POLLOUT) &&
			    pump_write(c->ufd, &c->to_up, &c->bytes_up) < 0) {
				c->dead = true;
				continue;
			}
			if (rc & (POLLIN | POLLHUP)) {
				int pr = pump_read(c->cfd, &c->to_up,
						   c, DUMP_REQ);
				if (pr == 0)
					c->c_eof = true;
				else if (pr < 0) {
					c->dead = true;
					continue;
				}
			}
			if (ru & (POLLIN | POLLHUP)) {
				int pr = pump_read(c->ufd, &c->to_cl,
						   c, DUMP_EV);
				if (pr == 0)
					c->u_eof = true;
				else if (pr < 0) {
					c->dead = true;
					continue;
				}
			}

			if (c->c_eof && !c->up_shut && c->to_up.bytes == 0) {
				shutdown(c->ufd, SHUT_WR);
				c->up_shut = true;
			}
			if (c->u_eof && !c->cl_shut && c->to_cl.bytes == 0) {
				shutdown(c->cfd, SHUT_WR);
				c->cl_shut = true;
			}
			if (c->c_eof && c->u_eof &&
			    c->to_up.bytes == 0 && c->to_cl.bytes == 0)
				c->dead = true;
		}

		struct conn **pp = &conns;
		while (*pp) {
			struct conn *c = *pp;
			if (c->dead) {
				*pp = c->next;
				conn_free(c);
			} else {
				pp = &c->next;
			}
		}

		free(pfds);
		free(carr);
	}

	while (conns) {
		struct conn *next = conns->next;
		conn_free(conns);
		conns = next;
	}

	int code = 0;
	if (child > 0) {
		int status;
		if (waitpid(child, &status, WNOHANG) == 0 && stop_flag) {
			kill(child, stop_flag);
			waitpid(child, &status, 0);
		}
		if (WIFEXITED(status))
			code = WEXITSTATUS(status);
		else if (WIFSIGNALED(status))
			code = 128 + WTERMSIG(status);
	}

	for (int l = 0; l < nlisten; l++)
		close(listen_fds[l]);
	if (lock_fd >= 0)
		close(lock_fd);
	unlink(sock_path);
	if (lock_path) {
		unlink(lock_path);
		free(lock_path);
	}
	return code;
}
