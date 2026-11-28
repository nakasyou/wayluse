#ifndef FOCUS_H
#define FOCUS_H

#include <stddef.h>
#include <stdint.h>

/* focus - compositor window focus tracking and activation on a private
 * upstream connection owned by the proxy itself.
 *
 * Uses zwlr_foreign_toplevel_manager_v1 (wlroots compositors, niri >=
 * 26.04): the compositor streams one zwlr_foreign_toplevel_handle_v1
 * per mapped toplevel, and title/app_id/state events - applied
 * atomically on `done` - identify which window holds the activation.
 * activate(seat) asks the compositor to move real focus to a chosen
 * toplevel, so an agent can record the user's window, do its work, and
 * give the focus back. Compositors without the protocol report
 * "unsupported". */

struct focus;

/* Connect to the upstream display, run the registry round-trip, bind
 * the toplevel manager and seat, and wait for the initial toplevel
 * burst (bounded). Returns NULL when the connection itself cannot be
 * established. */
struct focus *focus_connect(const char *upstream_path);
void focus_free(struct focus *);

int focus_fd(const struct focus *);        /* poll fd, -1 when dead */
int focus_ready(const struct focus *);     /* initial toplevels seen */
int focus_supported(const struct focus *); /* toplevel manager bound */
int focus_dead(const struct focus *);      /* connection went away */

/* Drive the private connection. revents are the fd's poll bits.
 * Returns 0, or -1 once the connection is unusable (also focus_dead). */
int focus_pump(struct focus *, short revents);

/* The currently activated toplevel formatted like a `toplevels` line.
 * Returns 1, or 0 when no toplevel is activated (out untouched). */
int focus_current(struct focus *, char *out, size_t cap);

/* All live toplevels, one line each ("id=N app_id=.. title=..
 * state=.."), ended by "end\n". Returns bytes written. */
size_t focus_toplevels(struct focus *, char *out, size_t cap);

/* Activate a toplevel: sel is a toplevel id from `toplevels`, an
 * app_id/title substring, or "back"/"-" for the previously activated
 * toplevel. Returns 0 once the request is sent, -1 with errno
 * ENOTSUP (no protocol), ENOTCONN (dead), or ENOENT (no match). */
int focus_activate(struct focus *, const char *sel);

#endif
