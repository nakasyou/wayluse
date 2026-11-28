#ifndef DBUS_PROXY_H
#define DBUS_PROXY_H

#include <poll.h>
#include <stddef.h>
#include <sys/types.h>

struct dbus_proxy;

struct dbus_proxy *dbus_proxy_new(const char *listen_sock_path,
				  const char *upstream_addr,
				  const char *wayland_display, int verbose);
void dbus_proxy_free(struct dbus_proxy *p);
const char *dbus_proxy_address(const struct dbus_proxy *p);
int dbus_proxy_poll_count(const struct dbus_proxy *p);
int dbus_proxy_poll_fill(struct dbus_proxy *p, struct pollfd *pfds,
			 int max_pfds, int *timeout_ms);
void dbus_proxy_poll_dispatch(struct dbus_proxy *p,
			      const struct pollfd *pfds, int n);
int dbus_proxy_reap_pid(struct dbus_proxy *p, pid_t pid);
int dbus_proxy_picker_next(struct dbus_proxy *p, const char *const *uris,
			   size_t nuris, int is_cancel);
void dbus_proxy_picker_clear(struct dbus_proxy *p);
void dbus_proxy_picker_list(const struct dbus_proxy *p, char *out, size_t outlen);

#endif
