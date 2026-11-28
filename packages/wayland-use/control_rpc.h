#ifndef WAYLUSE_CONTROL_RPC_H
#define WAYLUSE_CONTROL_RPC_H

#include <stddef.h>

#define RPC_FRAME_LIMIT (128 * 1024)

size_t wayluse_rpc_decode(const unsigned char *, size_t, char *, size_t,
                         unsigned char *, size_t);
size_t wayluse_rpc_reply(const unsigned char *, size_t, const char *,
                        unsigned char *, size_t);
size_t wayluse_rpc_encode_command(const char *, unsigned char *, size_t);
size_t wayluse_rpc_decode_reply(const unsigned char *, size_t, char *, size_t);

#endif
