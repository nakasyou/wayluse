#ifndef DBUS_WIRE_H
#define DBUS_WIRE_H
#include <stddef.h>
#include <stdint.h>
struct dbus_hdr { char endian; uint8_t type, flags; uint32_t serial, reply_serial, unix_fds, body_off, body_len; size_t total_len; char path[256], iface[256], member[128], dest[256], sender[256], signature[256], error_name[256]; };
struct dbus_buf { uint8_t *data; size_t len, cap; int error; };
struct dbus_fc_call { char parent_window[512], title[512], handle_token[256]; int has_handle_token; };
int dbus_msg_peek_len(const uint8_t *, size_t, size_t *);
int dbus_msg_parse_header(const uint8_t *, size_t, struct dbus_hdr *);
void dbus_buf_init(struct dbus_buf *); void dbus_buf_free(struct dbus_buf *); void dbus_buf_pad(struct dbus_buf *, size_t); void dbus_buf_u8(struct dbus_buf *, uint8_t); void dbus_buf_u16(struct dbus_buf *, uint16_t); void dbus_buf_u32(struct dbus_buf *, uint32_t); void dbus_buf_u64(struct dbus_buf *, uint64_t); void dbus_buf_str(struct dbus_buf *, const char *); void dbus_buf_objpath(struct dbus_buf *, const char *); void dbus_buf_sig(struct dbus_buf *, const char *);
int dbus_parse_single_string(const uint8_t *, size_t, const struct dbus_hdr *, char *, size_t);
int dbus_parse_name_owner_changed(const uint8_t *, size_t, const struct dbus_hdr *, char *, size_t, char *, size_t, char *, size_t);
int dbus_parse_filechooser_call(const uint8_t *, size_t, const struct dbus_hdr *, struct dbus_fc_call *);
int dbus_build_impl_filechooser_call(struct dbus_buf *, uint32_t, const char *, const char *, const char *, const char *, const uint8_t *, size_t, const struct dbus_hdr *);
int dbus_build_hello(struct dbus_buf *, uint32_t); int dbus_build_get_name_owner(struct dbus_buf *, uint32_t, const char *); int dbus_build_add_match(struct dbus_buf *, uint32_t, const char *);
int dbus_build_method_return_objpath(struct dbus_buf *, uint32_t, uint32_t, const char *, const char *, const char *); int dbus_build_method_return_empty(struct dbus_buf *, uint32_t, uint32_t, const char *, const char *);
int dbus_build_request_response_uris(struct dbus_buf *, uint32_t, const char *, const char *, const char *, uint32_t, const char *const *, size_t);
int dbus_build_request_response_from_impl(struct dbus_buf *, uint32_t, const char *, const char *, const char *, const uint8_t *, size_t, const struct dbus_hdr *);
int dbus_build_impl_request_close(struct dbus_buf *, uint32_t, const char *, const char *);
int dbus_path_to_file_uri(const char *, char *, size_t); int dbus_unique_to_request_segment(const char *, char *, size_t); int dbus_parse_unix_addr(const char *, char *, size_t, int *);
#endif
