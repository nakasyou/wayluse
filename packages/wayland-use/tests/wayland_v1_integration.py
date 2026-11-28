#!/usr/bin/env python3
"""Exercise a v1-only compositor and a client that never binds wl_shm."""
import array
import json
import os
import socket
import struct
import subprocess
import tempfile
import threading
import time


def message(obj, opcode, *args):
    return struct.pack("=II", obj, ((8 + 4 * len(args)) << 16) | opcode) + struct.pack("=" + "I" * len(args), *args)


def global_event(registry, name, interface, version):
    value = interface.encode() + b"\0"
    padded = value + b"\0" * (-len(value) % 4)
    body = struct.pack("=II", name, len(value)) + padded + struct.pack("=I", version)
    return struct.pack("=II", registry, (8 + len(body)) << 16) + body


def bind(registry, name, interface, ident):
    value = interface.encode() + b"\0"
    padded = value + b"\0" * (-len(value) % 4)
    body = struct.pack("=II", name, len(value)) + padded + struct.pack("=II", 1, ident)
    return struct.pack("=II", registry, (8 + len(body)) << 16) + body


def check_control_rpc(path):
    version = "WayluseComputerUseIPC-1"

    def exchange(body):
        header = struct.pack("<I", len(body))
        with socket.socket(socket.AF_UNIX) as client:
            client.settimeout(5)
            client.connect(path)
            for part in (header[:2], header[2:], body[:1], body[1:]):
                if part:
                    client.sendall(part)
                    time.sleep(0.01)
            client.shutdown(socket.SHUT_WR)
            with client.makefile("rb") as stream:
                size, = struct.unpack("<I", stream.read(4))
                reply = json.loads(stream.read(size))
                assert stream.read() == b""
                return reply

    ping = {
        "jsonrpc": "2.0", "id": "ping-check", "method": "ping",
        "params": {"clientApiVersion": version},
    }
    assert exchange(json.dumps(ping).encode()) == {
        "jsonrpc": "2.0", "id": "ping-check",
        "result": {"serverApiVersion": version},
    }
    assert exchange(b"{")["error"]["code"] == -32700


def main(deferred=False):
    with tempfile.TemporaryDirectory(prefix="wayluse-v1-") as runtime:
        listener = socket.socket(socket.AF_UNIX)
        listener.bind(os.path.join(runtime, "upstream"))
        listener.listen(1)
        ready = threading.Event()
        rendered = threading.Event()
        extension_received = threading.Event()
        fallback_registry = threading.Event()
        problems = []
        observed = {"shm": None, "pools": 0}
        trace = []
        collision_id = {2: 6011, 3: 6012, 4: 6013, 5: 6011, 6: 6021, 7: 6017, 8: 6017, 9: 6011, 10: 6014, 11: 6016}.get(deferred, 6015)
        extension_args = ((6011, 6012, 6013) + tuple(6017 + 6 * i for i in range(8)) if deferred == 5 else
                          (6011, 6012, 6013, 6017, 6023) if deferred == 9 else
                          tuple(6017 + 6 * i for i in range(8)) if deferred == 8 else
                          (collision_id, 0xdeadbeef, 42))

        def compositor():
            fds = []
            fd_queue = []
            try:
                conn, _ = listener.accept()
                conn.settimeout(10)
                objects = {}
                overlay_attached = False
                data = b""
                while True:
                    chunk, ancillary, _, _ = conn.recvmsg(65536, socket.CMSG_SPACE(253 * 4))
                    if not chunk:
                        break
                    for level, typ, payload in ancillary:
                        if level == socket.SOL_SOCKET and typ == socket.SCM_RIGHTS:
                            batch = array.array("i")
                            batch.frombytes(payload[:len(payload) - len(payload) % batch.itemsize])
                            fds.extend(batch)
                            fd_queue.extend(batch)
                    data += chunk
                    while len(data) >= 8:
                        obj, header = struct.unpack_from("=II", data)
                        size, opcode = header >> 16, header & 0xffff
                        if len(data) < size:
                            break
                        request, data = data[:size], data[size:]
                        args = request[8:]
                        if obj == 1 and opcode == 0:
                            ident = struct.unpack_from("=I", args)[0]
                            if objects.get(2) == "registry" and ident in (3, 4):
                                # Keep both IDs occupied until the test releases them.
                                conn.sendall(message(ident, 0, 1))
                            elif objects.get(2) == "registry" and ident == 5:
                                conn.sendall(message(ident, 0, 1) + message(1, 1, 3) +
                                             message(1, 1, 4) + message(1, 1, 5))
                            else:
                                conn.sendall(message(ident, 0, 1) + message(1, 1, ident))
                        elif obj == 1 and opcode == 1:
                            ident = struct.unpack_from("=I", args)[0]
                            objects[ident] = "registry"
                            if ident != 2:
                                fallback_registry.set()
                            conn.sendall(global_event(ident, 1, "wl_subcompositor", 1) +
                                         global_event(ident, 2, "wl_shm", 1) +
                                         global_event(ident, 3, "wl_compositor", 1) +
                                         global_event(ident, 4, "wl_seat", 1) +
                                         global_event(ident, 5, "xdg_wm_base", 1) +
                                         global_event(ident, 6, "unknown_extension", 1))
                        elif objects.get(obj) == "registry" and opcode == 0:
                            _, length = struct.unpack_from("=II", args)
                            interface = args[8:8 + length - 1].decode()
                            version, ident = struct.unpack_from("=II", args, 8 + ((length + 3) & ~3))
                            objects[ident] = interface
                            if interface == "wl_subcompositor":
                                trace.append(("bind", interface, ident))
                            if interface == "wl_shm":
                                assert version == 1
                                observed["shm"] = ident
                                conn.sendall(message(ident, 0, 0))
                        elif objects.get(obj) == "wl_shm" and opcode == 0:
                            ident, pool_size = struct.unpack_from("=II", args)
                            assert fd_queue and os.fstat(fd_queue.pop(0)).st_size == pool_size
                            objects[ident] = "pool"
                            observed["pools"] += 1
                            if observed["pools"] == 8:
                                ready.set()
                        elif objects.get(obj) == "pool" and opcode == 0:
                            objects[struct.unpack_from("=I", args)[0]] = "buffer"
                        elif objects.get(obj) == "wl_compositor" and opcode in (0, 1):
                            ident = struct.unpack_from("=I", args)[0]
                            objects[ident] = "surface" if opcode == 0 else "region"
                            trace.append(("create", objects[ident], ident))
                        elif objects.get(obj) == "wl_seat" and opcode == 0:
                            objects[struct.unpack_from("=I", args)[0]] = "pointer"
                        elif objects.get(obj) == "xdg_wm_base" and opcode == 2:
                            objects[struct.unpack_from("=I", args)[0]] = "xdg_surface"
                        elif objects.get(obj) == "xdg_surface" and opcode == 1:
                            objects[struct.unpack_from("=I", args)[0]] = "toplevel"
                        elif objects.get(obj) == "wl_subcompositor" and opcode == 1:
                            objects[struct.unpack_from("=I", args)[0]] = "subsurface"
                            trace.append(("subsurface", struct.unpack_from("=I", args)[0]))
                        elif objects.get(obj) == "surface" and opcode == 1 and obj != 13:
                            overlay_attached = True
                            trace.append(("attach", obj))
                        elif objects.get(obj) == "surface" and opcode == 6 and obj == 13 and overlay_attached:
                            trace.append(("parent_commit", obj))
                            rendered.set()
                        elif objects.get(obj) == "unknown_extension":
                            if opcode == 0:
                                assert deferred and args == struct.pack("=" + "I" * len(extension_args), *extension_args)
                            else:
                                assert opcode == 1 and fd_queue
                                assert os.pread(fd_queue.pop(0), 12, 0) == b"extension-fd"
                                extension_received.set()
                        elif ((objects.get(obj) in ("buffer", "wl_subcompositor", "subsurface", "region") and opcode == 0) or
                              (objects.get(obj) == "surface" and opcode == 0) or
                              (objects.get(obj) == "pool" and opcode == 1)):
                            if objects[obj] == "surface" and obj != 13:
                                overlay_attached = False
                            del objects[obj]
                            conn.sendall(message(1, 1, obj))
                conn.close()
            except Exception as exc:
                problems.append(exc)
                ready.set()
            finally:
                # The surface rebuild reuses its shm pool, so only the eight
                # prepared pools and the extension FD reach the compositor.
                expected = 9
                if len(fds) != expected or fd_queue:
                    problems.append(AssertionError(f"expected {expected} consumed FDs, received {len(fds)}, pending {len(fd_queue)}"))
                for fd in fds:
                    os.close(fd)

        thread = threading.Thread(target=compositor, daemon=True)
        thread.start()
        env = {**os.environ, "XDG_RUNTIME_DIR": runtime}
        log = tempfile.TemporaryFile(mode="w+t")
        process = subprocess.Popen(["./wayluse", "daemon", "-q", "-v", "-n", "proxy", "-u", "upstream"],
                                   env=env, stdout=subprocess.DEVNULL, stderr=log)
        try:
            path = os.path.join(runtime, "proxy")
            for _ in range(200):
                if os.path.exists(path + ".ctl"):
                    break
                time.sleep(0.01)
            if not deferred:
                check_control_rpc(path + ".ctl")
            client = socket.socket(socket.AF_UNIX)
            client.settimeout(10)
            client.connect(path)
            client.sendall(message(1, 1, 2) + message(1, 0, 3))
            data = b""

            def wait_for_callback(target):
                nonlocal data
                while True:
                    chunk = client.recv(65536)
                    if not chunk:
                        raise RuntimeError("proxy disconnected before callback")
                    data += chunk
                    while len(data) >= 8:
                        obj, header = struct.unpack_from("=II", data)
                        size = header >> 16
                        if len(data) < size:
                            break
                        event, data = data[:size], data[size:]
                        if obj == 1 and header & 0xffff == 1:
                            assert struct.unpack_from("=I", event, 8)[0] != 3
                        if obj == 3:
                            assert struct.unpack_from("=I", event, 8)[0] == 1
                        if obj == target:
                            return

            wait_for_callback(3)
            assert not ready.is_set() and observed["shm"] is None
            client.sendall(bind(2, 3, "wl_compositor", 10) + bind(2, 4, "wl_seat", 11) +
                           bind(2, 5, "xdg_wm_base", 12) + message(10, 0, 13) +
                           message(11, 0, 14) + message(12, 2, 15, 13) +
                           message(15, 1, 16) + message(13, 6) + message(1, 0, 4))
            wait_for_callback(4)
            assert not ready.is_set() and observed["shm"] is None
            ctl = subprocess.run(["./wayluse", "-s", path + ".ctl", "click", "1", "40", "50"],
                                 env=env, text=True, capture_output=True, check=True)
            assert ctl.stdout == "ok pointer-pending: waiting for a reusable Wayland ID\n", ctl.stdout
            assert not rendered.is_set()
            client.sendall(message(1, 0, 5))
            assert ready.wait(10) and not problems, problems
            assert observed == {"shm": 3, "pools": 8}, observed
            assert rendered.wait(10) and not problems, problems
            client.sendall(message(1, 0, 90))
            wait_for_callback(90)
            rendered.clear()
            app_fd = os.memfd_create("wayluse-unknown-extension")
            os.write(app_fd, b"extension-fd")
            if deferred:
                payload = (bind(2, 6, "unknown_extension", 17) +
                           message(17, 0, *extension_args) + message(1, 0, collision_id))
                client.sendmsg([payload], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [app_fd]))])
            else:
                client.sendall(message(1, 0, collision_id))
            wait_for_callback(collision_id)
            client.sendall(b"".join(message(1, 0, ident) for ident in range(100, 116)) +
                           message(13, 6))
            if deferred:
                if deferred == 5:
                    assert fallback_registry.wait(10) and not problems, problems
                client.sendall(message(1, 0, 120))
                wait_for_callback(120)
                check = subprocess.run(["./wayluse", "-s", path + ".ctl", "click", "1", "40", "50"],
                                       env=env, text=True, capture_output=True, check=True)
                if deferred == 5:
                    assert check.stdout == "ok pointer-pending: unknown FD ordering\n", check.stdout
                    assert observed["pools"] == 8 and not rendered.is_set(), observed
                else:
                    assert check.stdout == "ok\n", check.stdout
                    assert observed["pools"] == 8 and not fallback_registry.is_set(), observed
                    if deferred == 1:
                        assert ("create", "surface", 6012) in trace, trace
                    if deferred == 10:
                        assert len([item for item in trace if item[:2] == ("bind", "wl_subcompositor")]) == 2, trace
                        assert rendered.is_set(), trace
                    if deferred == 11:
                        assert len([item for item in trace if item[0] == "subsurface"]) == 2, trace
                        assert rendered.is_set(), trace
                    if deferred == 6:
                        create = subprocess.run(["./wayluse", "-s", path + ".ctl", "pointer", "create", "--id", "1"],
                                                env=env, text=True, capture_output=True, check=True)
                        assert create.stdout == "id 1\n", create.stdout
                        rendered.clear()
                        second = subprocess.run(["./wayluse", "-s", path + ".ctl", "click", "1", "70", "80", "--pointer", "1"],
                                                env=env, text=True, capture_output=True, check=True)
                        assert second.stdout == "ok\n" and rendered.wait(10), second.stdout
                        assert ("create", "surface", 6012) in trace, trace
                client.sendall(message(17, 1) + message(1, 0, 121))
            else:
                if not rendered.wait(5):
                    log.seek(0)
                    raise AssertionError(f"pointer did not return: {observed!r}, {problems!r}, {trace!r}, {log.read()!r}")
                # The surrendered surface was rebuilt on the donor ID 6012.
                assert ("create", "surface", 6012) in trace, trace
                client.sendmsg([bind(2, 6, "unknown_extension", 17) + message(17, 1) + message(1, 0, 121)],
                               [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [app_fd]))])
            os.close(app_fd)
            wait_for_callback(121)
            assert extension_received.wait(10) and not problems, problems
            client.close()
        finally:
            process.terminate()
            process.wait(timeout=10)
            listener.close()
            thread.join(timeout=10)
            log.close()
        assert not problems, problems
        print(f"v1 compositor: {'deferred FD' if deferred else 'post-collision redraw'} passed")


if __name__ == "__main__":
    main(False)
    main(True)
    main(2)
    main(3)
    main(4)
    main(5)
    main(6)
    main(7)
    main(8)
    main(9)
    main(10)
    main(11)
