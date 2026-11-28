#define main wayluse_main
#include "../wayluse.c"
#undef main
#include <assert.h>

static void send_with_fd(int socket_fd, const void *data, size_t len, int fd)
{
	char control[CMSG_SPACE(sizeof(int))] = {0};
	struct iovec iov = {(void *)data, len};
	struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1,
		.msg_control = control, .msg_controllen = sizeof(control)};
	struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
	cm->cmsg_level = SOL_SOCKET;
	cm->cmsg_type = SCM_RIGHTS;
	cm->cmsg_len = CMSG_LEN(sizeof(fd));
	memcpy(CMSG_DATA(cm), &fd, sizeof(fd));
	assert(sendmsg(socket_fd, &msg, 0) == (ssize_t)len);
}

int main(void)
{
	int upstream[2], downstream[2], fd[2];
	assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, upstream));
	assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, downstream));
	assert(!pipe(fd));
	struct conn c = {.ds = dump_new(1, 1)};
	c.events.reserve_enabled = 1;
	uint32_t deletion[] = {1, (12u << 16) | 1, 42};
	send_with_fd(upstream[0], deletion, sizeof(deletion), fd[0]);
	assert(pump_read(upstream[1], &c.to_cl, &c, DUMP_EV) == 1);
	assert(!c.to_cl.head && c.npending_fds == 1);
	uint32_t event[] = {1, 8u << 16};
	assert(write(upstream[0], event, sizeof(event)) == sizeof(event));
	assert(pump_read(upstream[1], &c.to_cl, &c, DUMP_EV) == 1);
	assert(c.to_cl.head && c.to_cl.head->nfds == 1 && !c.npending_fds);
	uint64_t total = 0;
	assert(!pump_write(downstream[0], &c.to_cl, &total));
	char control[CMSG_SPACE(sizeof(int))] = {0};
	uint32_t received[2];
	struct iovec iov = {received, sizeof(received)};
	struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1,
		.msg_control = control, .msg_controllen = sizeof(control)};
	assert(recvmsg(downstream[1], &msg, 0) == sizeof(event));
	assert(!memcmp(received, event, sizeof(event)));
	struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
	assert(cm && cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS);
	int received_fd;
	memcpy(&received_fd, CMSG_DATA(cm), sizeof(received_fd));
	assert(write(fd[1], "x", 1) == 1);
	char ch;
	assert(read(received_fd, &ch, 1) == 1 && ch == 'x');
	close(received_fd);
	close(fd[0]); close(fd[1]);
	close(upstream[0]); close(upstream[1]);
	close(downstream[0]); close(downstream[1]);
	wayland_events_free(&c.events);
	dump_free(c.ds);
	puts("SCM_RIGHTS survives a filtered event");
}
