#!/usr/bin/env bash
# Live-compositor integration test on a nested niri.
#
# Runs niri nested (winit) inside the current Wayland session, proxies
# it with wayluse, maps tests/niri_client.c through the proxy, shows a
# pointer overlay, then has the client allocate IDs straight through
# wayluse's private range (6011..): the wl_surface/​wl_subsurface/
# pool/region reserved for the overlay collide in flight and must be
# recovered without the client noticing. Finally re-clicks to prove
# the overlay still draws.
set -euo pipefail
cd "$(dirname "$0")/.."

for program in niri cc; do
    command -v "$program" >/dev/null || { echo "missing dependency: $program" >&2; exit 1; }
done
[[ -n "${WAYLAND_DISPLAY:-}${DISPLAY:-}" ]] || \
    { echo "needs a Wayland/X11 session for nested niri" >&2; exit 1; }
[[ -n "${XDG_RUNTIME_DIR:-}" ]] || { echo "XDG_RUNTIME_DIR is not set" >&2; exit 1; }

runtime=$(mktemp -d "${TMPDIR:-/tmp}/wayluse-niri.XXXXXX")
chmod 700 "$runtime"
niri_pid= proxy_pid= client_pid=
cleanup() {
    status=$?
    for pid in "$client_pid" "$proxy_pid" "$niri_pid"; do
        if [[ -n "$pid" ]]; then kill "$pid" 2>/dev/null || true; fi
    done
    if (( status )); then
        for log in "$runtime"/*.log; do
            [[ -f "$log" ]] && { echo "--- $log" >&2; cat "$log" >&2; }
        done
    fi
    rm -rf "$runtime"
}
trap cleanup EXIT

cc -O2 -Wall -Wextra -Wpedantic -o "$runtime/client" tests/niri_client.c

niri >"$runtime/niri.log" 2>&1 &
niri_pid=$!
socket=
for _ in {1..200}; do
    socket=$(grep -o 'Wayland socket: wayland-[0-9]*' "$runtime/niri.log" \
             | grep -o 'wayland-[0-9]*' | head -1 || true)
    [[ -n "$socket" && -S "$XDG_RUNTIME_DIR/$socket" ]] && break
    kill -0 "$niri_pid" 2>/dev/null || break
    sleep .1
done
[[ -n "$socket" && -S "$XDG_RUNTIME_DIR/$socket" ]]
ipc=$(grep -o 'IPC listening on: [^ ]*' "$runtime/niri.log" | awk '{print $4}' | head -1 || true)

NIRI_SOCKET="$ipc" ./wayluse daemon -q -v -n proxy -u "$socket" >"$runtime/proxy.log" 2>&1 &
proxy_pid=$!
for _ in {1..100}; do [[ -S "$XDG_RUNTIME_DIR/proxy.ctl" ]] && break; sleep .1; done
[[ -S "$XDG_RUNTIME_DIR/proxy.ctl" ]]

WAYLAND_DISPLAY=proxy WAYLUSE_TEST_FLOOD_DELAY_MS=3000 \
    "$runtime/client" >"$runtime/client.log" 2>&1 &
client_pid=$!
for _ in {1..150}; do
    clients=$(./wayluse -s "$XDG_RUNTIME_DIR/proxy.ctl" list || true)
    [[ "$clients" == *"conn="* && "$clients" != *"pointer=0"* ]] && break
    sleep .1
done
[[ "$clients" == *"conn="* && "$clients" != *"pointer=0"* ]]
[[ $(./wayluse -s "$XDG_RUNTIME_DIR/proxy.ctl" click 1 80 80) == ok ]]
for _ in {1..300}; do
    grep -q 'flood done' "$runtime/client.log" && break
    kill -0 "$client_pid" 2>/dev/null || break
    sleep .1
done
grep -q 'flood done' "$runtime/client.log"
kill -0 "$client_pid"
[[ $(./wayluse -s "$XDG_RUNTIME_DIR/proxy.ctl" click 1 120 120) == ok ]]
kill -0 "$client_pid"
kill -0 "$proxy_pid"
! grep -q 'protocol error' "$runtime/client.log"
! grep -q 'leaked delete_id' "$runtime/client.log"
[[ $(grep -c 'pointer surface attached' "$runtime/proxy.log" || true) -eq 1 ]]

# Compositor-agnostic focus tracking (zwlr-foreign-toplevel-management):
# the proxy's own upstream connection sees the client window activated
# and can re-activate it without niri IPC.
tops=$(./wayluse -s "$XDG_RUNTIME_DIR/proxy.ctl" toplevels)
[[ "$tops" == *"niri test"* ]]
[[ "$(./wayluse -s "$XDG_RUNTIME_DIR/proxy.ctl" focus)" == *"state=activated"* ]]
[[ "$(./wayluse -s "$XDG_RUNTIME_DIR/proxy.ctl" focus "niri test")" == ok ]]

# Verify the 4096x4096 pointer overlay subsurface did not inflate the window
# geometry for a client that never calls xdg_surface.set_window_geometry.
if [[ -n "$ipc" && -S "$ipc" ]]; then
    win_info=$(NIRI_SOCKET="$ipc" niri msg windows)
    [[ "$win_info" == *"Window size: 400 x 400"* ]] || {
        echo "unexpected niri window geometry:" >&2
        echo "$win_info" >&2
        exit 1
    }
    NIRI_SOCKET="$ipc" niri msg action screenshot-screen -d true -p false \
        >/dev/null 2>&1 || true
fi

ctl=(./wayluse -s "$XDG_RUNTIME_DIR/proxy.ctl")
[[ "$("${ctl[@]}" display)" == "wayland=proxy "* ]]

echo 'niri: pointer stays available after surface, subsurface and ID-range collisions'
