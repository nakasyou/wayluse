#ifndef WAYLUSE_CONTROL_RPC_FIXTURE_H
#define WAYLUSE_CONTROL_RPC_FIXTURE_H

#include <assert.h>
static struct conn test_ctl_connection(int fd)
{
	static unsigned char request[] = "{\"jsonrpc\":\"2.0\",\"id\":1}";
	return (struct conn){
		.cfd = fd, .ufd = -1, .is_ctl = true,
		.rpc_body = request, .rpc_len = sizeof(request) - 1,
	};
}

static void test_ctl_read_reply(struct conn *ctl, int peer, char *out, size_t cap)
{
	assert(ctl->rpc_replied);
	assert(pump_write(ctl->cfd, &ctl->to_cl, &ctl->bytes_down) == 0);
	unsigned char frame[256];
	assert(ctl_read_all(peer, frame, 4) == 0);
	size_t len = ctl_frame_length(frame);
	assert(len && len <= sizeof(frame));
	assert(ctl_read_all(peer, frame, len) == 0);
	assert(wayluse_rpc_decode_reply(frame, len, out, cap));
}

#endif
