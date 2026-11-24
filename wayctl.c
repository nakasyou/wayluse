/* wayctl - client for the wayluse control socket.
 *
 * Sends one command line to <wayluse-socket>.ctl and prints the reply.
 * Commands (see wayluse.c):
 *   list | type <sel> <text...> | key|press|release <sel> <key>
 *   click <sel> <x> <y> [btn] | move <sel> <x> <y>
 *   scroll <sel> <x> <y> <dx> <dy> | shot <sel> <path>
 *
 * <sel>: conn id or app_id/title substring.
 *
 * usage: wayctl [-s SOCKET] <command> [args...]
 * SOCKET defaults to $WAYCTL_SOCK or $XDG_RUNTIME_DIR/wayluse.ctl
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	const char *sock = getenv("WAYCTL_SOCK");
	int i = 1;
	if (i + 1 < argc && !strcmp(argv[i], "-s")) {
		sock = argv[i + 1];
		i += 2;
	}
	if (!sock || !*sock) {
		const char *rt = getenv("XDG_RUNTIME_DIR");
		static char p[sizeof(((struct sockaddr_un *)0)->sun_path)];
		if (rt)
			snprintf(p, sizeof(p), "%s/wayluse.ctl", rt);
		sock = p;
	}
	if (i >= argc || !*sock) {
		fprintf(stderr,
			"usage: wayctl [-s SOCKET] <command> [args...]\n"
			"  list                          list injectable conns\n"
			"  type <sel> <text...>          type text into window\n"
			"  key|press|release <sel> <key> evdev keycode or name\n"
			"  click <sel> <x> <y> [btn]     pointer click\n"
			"  move <sel> <x> <y>            pointer move\n"
			"  scroll <sel> <x> <y> <dx> <dy>\n"
			"  shot <sel> <path>             screenshot to PPM\n"
			"<sel>: conn id or app_id/title substring\n");
		return 2;
	}

	char line[4096];
	size_t off = 0;
	for (; i < argc; i++) {
		if (off + strlen(argv[i]) + 2 >= sizeof(line)) {
			fprintf(stderr, "wayctl: command too long\n");
			return 2;
		}
		off += snprintf(line + off, sizeof(line) - off, "%s%s",
				off ? " " : "", argv[i]);
	}
	line[off++] = '\n';

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		perror("socket");
		return 1;
	}
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	if (strlen(sock) >= sizeof(a.sun_path)) {
		fprintf(stderr, "wayctl: socket path too long\n");
		return 1;
	}
	strcpy(a.sun_path, sock);
	if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
		perror(sock);
		return 1;
	}
	if (write(fd, line, off) != (ssize_t)off) {
		perror("write");
		return 1;
	}
	char rb[8192];
	ssize_t n;
	while ((n = read(fd, rb, sizeof(rb))) > 0)
		fwrite(rb, 1, n, stdout);
	close(fd);
	return 0;
}
