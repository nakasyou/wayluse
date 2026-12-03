CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Wpedantic
PREFIX ?= /usr/local

all: wayluse

CARGO ?= cargo
CLI := ../wayluse
RPC_TEST_LIB := $(CLI)/target/debug/libwayluse_rpc.a

wayluse:
	$(CARGO) build --locked --manifest-path $(CLI)/Cargo.toml --target-dir $(CLI)/target
	cp $(CLI)/target/debug/wayluse $@

install: all
	install -Dm755 wayluse $(DESTDIR)$(PREFIX)/bin/wayluse

test: wayluse
	$(CARGO) build --locked --lib --manifest-path $(CLI)/Cargo.toml --target-dir $(CLI)/target
	$(CC) $(CFLAGS) -o /tmp/wayluse-bootstrap-test tests/wayland_bootstrap.c wayland_bootstrap.c
	/tmp/wayluse-bootstrap-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-requests-test tests/wayland_requests.c wayland_requests.c
	/tmp/wayluse-requests-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-registry-test tests/pointer_registry.c pointer_registry.c
	/tmp/wayluse-registry-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-control-pointer-test tests/control_pointer.c dump.c x11dump.c wayland_events.c wayland_requests.c wayland_bootstrap.c pointer_overlay.c pointer_sprite.c pointer_registry.c shot.c focus.c dmabuf_read.c dbus_proxy.c dbus_wire.c $(RPC_TEST_LIB) -lm -ldl -lpthread
	/tmp/wayluse-control-pointer-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-events-test tests/wayland_events.c wayland_events.c
	/tmp/wayluse-events-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-overlay-test tests/pointer_overlay.c pointer_overlay.c pointer_sprite.c -lm
	/tmp/wayluse-overlay-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-commit-test tests/surface_commit.c dump.c shot.c dmabuf_read.c
	/tmp/wayluse-commit-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-png-test tests/png_write.c shot.c -ldl
	/tmp/wayluse-png-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-shot-subsurface-test tests/shot_subsurface.c dump.c shot.c dmabuf_read.c -ldl
	/tmp/wayluse-shot-subsurface-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-globals-test tests/wayland_globals.c dump.c shot.c dmabuf_read.c
	/tmp/wayluse-globals-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-forward-test tests/wayland_forward.c dump.c x11dump.c wayland_events.c wayland_requests.c wayland_bootstrap.c pointer_overlay.c pointer_sprite.c pointer_registry.c shot.c focus.c dmabuf_read.c dbus_proxy.c dbus_wire.c $(RPC_TEST_LIB) -lm -ldl -lpthread
	/tmp/wayluse-forward-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-guard-test tests/guard_teardown.c dump.c x11dump.c wayland_events.c wayland_requests.c wayland_bootstrap.c pointer_overlay.c pointer_sprite.c pointer_registry.c shot.c focus.c dmabuf_read.c dbus_proxy.c dbus_wire.c $(RPC_TEST_LIB) -lm -ldl -lpthread
	/tmp/wayluse-guard-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-multi-toplevel-test tests/multi_toplevel.c dump.c x11dump.c wayland_events.c wayland_requests.c wayland_bootstrap.c pointer_overlay.c pointer_sprite.c pointer_registry.c shot.c focus.c dmabuf_read.c dbus_proxy.c dbus_wire.c $(RPC_TEST_LIB) -lm -ldl -lpthread
	/tmp/wayluse-multi-toplevel-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-window-geometry-test tests/window_geometry.c dump.c x11dump.c wayland_events.c wayland_requests.c wayland_bootstrap.c pointer_overlay.c pointer_sprite.c pointer_registry.c shot.c focus.c dmabuf_read.c dbus_proxy.c dbus_wire.c $(RPC_TEST_LIB) -lm -ldl -lpthread
	/tmp/wayluse-window-geometry-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-pointer-actions-test tests/pointer_actions.c dump.c x11dump.c wayland_events.c wayland_requests.c wayland_bootstrap.c pointer_overlay.c pointer_sprite.c pointer_registry.c shot.c focus.c dmabuf_read.c dbus_proxy.c dbus_wire.c $(RPC_TEST_LIB) -lm -ldl -lpthread
	/tmp/wayluse-pointer-actions-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-multi-seat-test tests/multi_seat_activation.c dump.c x11dump.c wayland_events.c wayland_requests.c wayland_bootstrap.c pointer_overlay.c pointer_sprite.c pointer_registry.c shot.c focus.c dmabuf_read.c dbus_proxy.c dbus_wire.c $(RPC_TEST_LIB) -lm -ldl -lpthread
	/tmp/wayluse-multi-seat-test
	$(CC) $(CFLAGS) -o /tmp/wayluse-dbus-wire-test tests/dbus_wire.c dbus_wire.c
	/tmp/wayluse-dbus-wire-test
	python3 tests/wayland_v1_integration.py
	python3 tests/dbus_picker_integration.py

test-weston: wayluse
	bash tests/weston_integration.sh

test-niri: wayluse
	bash tests/niri_integration.sh

clean:
	rm -f wayluse

.PHONY: all wayluse install clean test test-weston test-niri
