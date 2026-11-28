#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

for program in Xvfb weston wayland-scanner pkg-config cc; do
    command -v "$program" >/dev/null || { echo "missing dependency: $program" >&2; exit 1; }
done
protocols=$(pkg-config --variable=pkgdatadir wayland-protocols)
protocol="$protocols/stable/xdg-shell/xdg-shell.xml"
test -f "$protocol"
runtime=$(mktemp -d "${TMPDIR:-/tmp}/wayluse-weston.XXXXXX")
chmod 700 "$runtime"
export XDG_RUNTIME_DIR="$runtime"
xvfb_pid= weston_pid= proxy_pid= client_pid=
cleanup() {
    status=$?
    for pid in "$client_pid" "$proxy_pid" "$weston_pid" "$xvfb_pid"; do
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

wayland-scanner client-header "$protocol" "$runtime/xdg-shell-client.h"
wayland-scanner private-code "$protocol" "$runtime/xdg-shell-code.c"
cc -I"$runtime" tests/wayland_client.c "$runtime/xdg-shell-code.c" \
   $(pkg-config --cflags --libs wayland-client) -o "$runtime/client"

Xvfb -displayfd 3 -screen 0 1024x768x24 -nolisten tcp -ac 3>"$runtime/display" >"$runtime/xvfb.log" 2>&1 &
xvfb_pid=$!
for _ in {1..100}; do [[ -s "$runtime/display" ]] && break; sleep .1; done
[[ -s "$runtime/display" ]]
export DISPLAY=":$(cat "$runtime/display")"
weston --backend=x11-backend.so --socket=weston-test --idle-time=0 --no-config >"$runtime/weston.log" 2>&1 &
weston_pid=$!
for _ in {1..100}; do [[ -S "$runtime/weston-test" ]] && break; sleep .1; done
[[ -S "$runtime/weston-test" ]]
./wayluse daemon -q -v -n proxy -u weston-test >"$runtime/proxy.log" 2>&1 &
proxy_pid=$!
for _ in {1..100}; do [[ -S "$runtime/proxy.ctl" ]] && break; sleep .1; done
[[ -S "$runtime/proxy.ctl" ]]
WAYLAND_DISPLAY=proxy WAYLUSE_TEST_POOL_COLLISION=1 "$runtime/client" >"$runtime/client.log" 2>&1 &
client_pid=$!
for _ in {1..100}; do
    clients=$(./wayluse -s "$runtime/proxy.ctl" list || true)
    [[ "$clients" == *"conn=1"* && "$clients" != *"pointer=0"* ]] && break
    sleep .1
done
[[ "$clients" == *"conn=1"* && "$clients" != *"pointer=0"* ]]
[[ $(./wayluse -s "$runtime/proxy.ctl" click 1 80 80) == ok ]]
for _ in {1..100}; do
    grep -q 'collision roundtrip complete' "$runtime/client.log" && break
    sleep .1
done
grep -q 'collision roundtrip complete' "$runtime/client.log"
[[ $(./wayluse -s "$runtime/proxy.ctl" click 1 120 120) == ok ]]
for _ in {1..100}; do
    [[ $(grep -c 'collision roundtrip complete' "$runtime/client.log" || true) -ge 2 ]] && break
    sleep .1
done
[[ $(grep -c 'collision roundtrip complete' "$runtime/client.log" || true) -ge 2 ]]
kill -0 "$client_pid"
kill -0 "$proxy_pid"
[[ $(grep -c 'pointer surface attached' "$runtime/proxy.log" || true) -eq 1 ]]
echo 'Weston: pointer stays available after pool, subcompositor and subsurface ID collisions'
