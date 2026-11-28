#!/usr/bin/env python3
"""End-to-end test for the wayluse D-Bus FileChooser portal proxy.

Stdlib only: a raw D-Bus wire-protocol implementation drives the real
dbus-daemon, gdbus, and ./wayluse. Everything is isolated:

- a private upstream dbus-daemon stands in for the host session bus
- a dummy Unix socket stands in for the upstream Wayland compositor
- a fake org.freedesktop.impl.portal.desktop.test backend (generated in
  the temp dir) is activated by the private dbus-daemon that wayluse
  spawns for the empty-queue GUI fallback

Nothing touches the host session bus or a real compositor.
"""

import array
import glob
import json
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import quote

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
WAYLUSE = os.environ.get("WAYLUSE_BIN", os.path.join(ROOT, "wayluse"))

PORTAL = "org.freedesktop.portal.Desktop"
PORTAL_PATH = "/org/freedesktop/portal/desktop"
FC_IFACE = "org.freedesktop.portal.FileChooser"
IMPL_NAME = "org.freedesktop.impl.portal.desktop.test"
IMPL_FC_IFACE = "org.freedesktop.impl.portal.FileChooser"
IMPL_REQ_IFACE = "org.freedesktop.impl.portal.Request"

FIELD_PATH = 1
FIELD_IFACE = 2
FIELD_MEMBER = 3
FIELD_ERROR = 4
FIELD_REPLY = 5
FIELD_DEST = 6
FIELD_SENDER = 7
FIELD_SIG = 8
FIELD_UNIX_FDS = 9


class DBusError(Exception):
    pass


# ---------------------------------------------------------------------------
# D-Bus signature parsing / marshaling (little-endian, stdlib only)
# ---------------------------------------------------------------------------

_ALIGN = {"y": 1, "g": 1, "v": 1, "n": 2, "q": 2, "b": 4, "i": 4, "u": 4,
          "h": 4, "s": 4, "o": 4, "a": 4, "x": 8, "t": 8, "d": 8,
          "(": 8, "{": 8}
_BASIC = set("ybnqiuxtdhsogv")


def _parse_type(sig, i=0, depth=0):
    if depth > 32 or i >= len(sig):
        raise ValueError("bad signature %r" % sig)
    c = sig[i]
    i += 1
    if c == "a":
        inner, i = _parse_type(sig, i, depth + 1)
        return ("a", inner), i
    if c in "({":
        close = ")" if c == "(" else "}"
        parts = []
        while i < len(sig) and sig[i] != close:
            t, i = _parse_type(sig, i, depth + 1)
            parts.append(t)
        if i >= len(sig) or not parts:
            raise ValueError("bad signature %r" % sig)
        return (c, parts), i + 1
    if c in _BASIC:
        return (c,), i
    raise ValueError("bad signature char %r in %r" % (c, sig))


def sig_tokens(sig):
    out = []
    i = 0
    while i < len(sig):
        t, i = _parse_type(sig, i)
        out.append(t)
    return out


def _pad(buf, a):
    buf += b"\0" * (-len(buf) % a)


def _enc(buf, tok, val, fds):
    kind = tok[0]
    if kind == "y":
        buf += struct.pack("<B", val)
    elif kind == "b":
        _pad(buf, 4)
        buf += struct.pack("<I", 1 if val else 0)
    elif kind == "n":
        _pad(buf, 2)
        buf += struct.pack("<h", val)
    elif kind == "q":
        _pad(buf, 2)
        buf += struct.pack("<H", val)
    elif kind == "i":
        _pad(buf, 4)
        buf += struct.pack("<i", val)
    elif kind == "u":
        _pad(buf, 4)
        buf += struct.pack("<I", val)
    elif kind == "h":
        _pad(buf, 4)
        buf += struct.pack("<I", len(fds))
        fds.append(val)
    elif kind == "x":
        _pad(buf, 8)
        buf += struct.pack("<q", val)
    elif kind == "t":
        _pad(buf, 8)
        buf += struct.pack("<Q", val)
    elif kind == "d":
        _pad(buf, 8)
        buf += struct.pack("<d", val)
    elif kind in ("s", "o"):
        data = val.encode("utf-8")
        _pad(buf, 4)
        buf += struct.pack("<I", len(data)) + data + b"\0"
    elif kind == "g":
        data = val.encode("ascii")
        buf += struct.pack("<B", len(data)) + data + b"\0"
    elif kind == "v":
        vsig, vval = val
        buf += struct.pack("<B", len(vsig)) + vsig.encode("ascii") + b"\0"
        for t in sig_tokens(vsig):
            _enc(buf, t, vval, fds)
    elif kind == "a":
        inner = tok[1]
        _pad(buf, 4)
        at = len(buf)
        buf += b"\0" * 4
        _pad(buf, _ALIGN[inner[0]])
        start = len(buf)
        if inner[0] == "y" and isinstance(val, (bytes, bytearray)):
            buf += bytes(val)
        elif inner[0] == "{":
            items = val.items() if isinstance(val, dict) else val
            for k, v in items:
                _enc(buf, inner, (k, v), fds)
        else:
            for item in val:
                _enc(buf, inner, item, fds)
        buf[at:at + 4] = struct.pack("<I", len(buf) - start)
    elif kind in ("(", "{"):
        _pad(buf, 8)
        for t, v in zip(tok[1], val):
            _enc(buf, t, v, fds)
    else:
        raise ValueError("cannot encode %r" % (tok,))


def marshal_body(sig, args):
    buf = bytearray()
    fds = []
    for t, v in zip(sig_tokens(sig), args):
        _enc(buf, t, v, fds)
    return bytes(buf), fds


class _Reader:
    def __init__(self, data, fds):
        self.d = data
        self.p = 0
        self.end = len(data)
        self.fds = fds

    def align(self, a):
        self.p = (self.p + a - 1) & ~(a - 1)
        if self.p > self.end:
            raise ValueError("align overflow")

    def take(self, n):
        if n > self.end - self.p:
            raise ValueError("short body")
        out = self.d[self.p:self.p + n]
        self.p += n
        return out

    def num(self, a, fmt):
        self.align(a)
        return struct.unpack_from("<" + fmt, self.take(a))[0]

    def string(self):
        n = self.num(4, "I")
        out = self.take(n)
        if self.take(1) != b"\0":
            raise ValueError("unterminated string")
        return out.decode("utf-8")

    def val(self, tok):
        kind = tok[0]
        if kind == "y":
            return self.num(1, "B")
        if kind == "b":
            return bool(self.num(4, "I"))
        if kind == "n":
            return self.num(2, "h")
        if kind == "q":
            return self.num(2, "H")
        if kind == "i":
            return self.num(4, "i")
        if kind == "u":
            return self.num(4, "I")
        if kind == "h":
            return self.fds[self.num(4, "I")]
        if kind == "x":
            return self.num(8, "q")
        if kind == "t":
            return self.num(8, "Q")
        if kind == "d":
            return self.num(8, "d")
        if kind in ("s", "o"):
            return self.string()
        if kind == "g":
            n = self.num(1, "B")
            out = self.take(n)
            self.take(1)
            return out.decode("ascii")
        if kind == "v":
            vs = self.val(("g",))
            toks = sig_tokens(vs)
            if len(toks) != 1:
                raise ValueError("bad variant signature %r" % vs)
            return ("v", vs, self.val(toks[0]))
        if kind == "a":
            inner = tok[1]
            ln = self.num(4, "I")
            self.align(_ALIGN[inner[0]])
            stop = self.p + ln
            if stop > self.end:
                raise ValueError("array overflow")
            if inner[0] == "y":
                data = bytes(self.take(ln))
                if self.p != stop:
                    raise ValueError("array length mismatch")
                return data
            out = []
            while self.p < stop:
                out.append(self.val(inner))
            if self.p != stop:
                raise ValueError("array length mismatch")
            if inner[0] == "{":
                return dict(out)
            return out
        if kind in ("(", "{"):
            self.align(8)
            return tuple(self.val(t) for t in tok[1])
        raise ValueError("cannot decode %r" % (tok,))


def unmarshal_body(sig, body, fds):
    r = _Reader(body, fds)
    return [r.val(t) for t in sig_tokens(sig)]


def build_msg(mtype, serial, fields, body=b""):
    buf = bytearray()
    buf += b"l" + bytes([mtype, 0, 1])
    buf += struct.pack("<I", len(body))
    buf += struct.pack("<I", serial)
    at = len(buf)
    buf += b"\0" * 4
    _pad(buf, 8)
    start = len(buf)
    for code, var in fields:
        _enc(buf, ("{", [("y",), ("v",)]), (code, var), [])
    buf[at:at + 4] = struct.pack("<I", len(buf) - start)
    _pad(buf, 8)
    buf += body
    return bytes(buf)


class Msg:
    def __init__(self, mtype, serial, fields, body):
        self.mtype = mtype
        self.serial = serial
        self.fields = fields
        self.body = body
        self.fds = []

    def field(self, code, default=None):
        v = self.fields.get(code)
        return v[2] if v else default

    @property
    def path(self):
        return self.field(FIELD_PATH, "")

    @property
    def iface(self):
        return self.field(FIELD_IFACE, "")

    @property
    def member(self):
        return self.field(FIELD_MEMBER, "")

    @property
    def error_name(self):
        return self.field(FIELD_ERROR, "")

    @property
    def reply_serial(self):
        return self.field(FIELD_REPLY, 0)

    @property
    def dest(self):
        return self.field(FIELD_DEST, "")

    @property
    def sender(self):
        return self.field(FIELD_SENDER, "")

    @property
    def sig(self):
        return self.field(FIELD_SIG, "")

    def args(self):
        return unmarshal_body(self.sig, self.body, list(self.fds))


def parse_msg(raw):
    if raw[0] != ord("l"):
        raise DBusError("big-endian messages unsupported")
    mtype = raw[1]
    body_len, serial, hdr_len = struct.unpack_from("<III", raw, 4)
    fields = {}
    r = _Reader(raw, [])
    r.p = 16
    stop = 16 + hdr_len
    if stop > len(raw):
        raise DBusError("header length overflow")
    while r.p < stop:
        r.align(8)
        code = r.num(1, "B")
        fields[code] = r.val(("v",))
    body_off = (16 + hdr_len + 7) & ~7
    if body_off + body_len > len(raw):
        raise DBusError("body length overflow")
    return Msg(mtype, serial, fields, raw[body_off:body_off + body_len])


def _pctdec(s):
    out = bytearray()
    i = 0
    while i < len(s):
        if s[i] == "%":
            out += bytes([int(s[i + 1:i + 3], 16)])
            i += 3
        else:
            out += s[i].encode("latin-1")
            i += 1
    return bytes(out)


def parse_unix_addr(addr):
    for part in addr.split(";"):
        if not part.startswith("unix:"):
            continue
        for kv in part[5:].split(","):
            k, _, v = kv.partition("=")
            if k == "path":
                return _pctdec(v).decode("utf-8", "surrogateescape"), False
            if k == "abstract":
                return _pctdec(v).decode("utf-8", "surrogateescape"), True
    raise DBusError("no unix: address in %r" % addr)


def plain(v):
    """Convert decoded D-Bus values into JSON-safe structures."""
    if isinstance(v, tuple) and len(v) == 3 and v[0] == "v":
        return {"variant": v[1], "value": plain(v[2])}
    if isinstance(v, dict):
        return {k: plain(x) for k, x in v.items()}
    if isinstance(v, (list, tuple)):
        return [plain(x) for x in v]
    if isinstance(v, (bytes, bytearray)):
        try:
            return v.decode("utf-8")
        except UnicodeDecodeError:
            return list(v)
    return v


class BusConn:
    """Minimal synchronous D-Bus connection usable as client or service."""

    def __init__(self, addr):
        path, abstract = parse_unix_addr(addr)
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.connect("\0" + path if abstract else path)
        self.buf = b""
        self.rx_fds = []
        self.serial = 0
        self.pending = []
        self._auth()
        self.unique = self.call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                                "org.freedesktop.DBus", "Hello", "", ())[0]

    def _read_line(self):
        while b"\r\n" not in self.buf:
            data = self.sock.recv(4096)
            if not data:
                raise DBusError("SASL socket closed")
            self.buf += data
        line, self.buf = self.buf.split(b"\r\n", 1)
        return line.decode("ascii", "replace")

    def _auth(self):
        uid_hex = "".join("%02x" % c for c in str(os.getuid()).encode())
        self.sock.sendall(b"\0AUTH EXTERNAL " + uid_hex.encode() + b"\r\n")
        line = self._read_line()
        if not line.startswith("OK"):
            raise DBusError("auth failed: " + line)
        self.sock.sendall(b"NEGOTIATE_UNIX_FD\r\n")
        line = self._read_line()
        self.fd_ok = line.startswith("AGREE_UNIX_FD")
        if not self.fd_ok and not line.startswith("ERROR"):
            raise DBusError("unix fd negotiation failed: " + line)
        self.sock.sendall(b"BEGIN\r\n")

    def _need(self):
        if len(self.buf) < 16:
            return None
        if self.buf[0] != ord("l") or self.buf[3] != 1:
            raise DBusError("bad message header")
        body_len, = struct.unpack_from("<I", self.buf, 4)
        hdr_len, = struct.unpack_from("<I", self.buf, 12)
        return 16 + ((hdr_len + 7) & ~7) + body_len

    def _fill(self, timeout):
        self.sock.settimeout(timeout)
        data, anc, _, _ = self.sock.recvmsg(65536,
                                          socket.CMSG_SPACE(253 * 4))
        if not data:
            raise DBusError("bus disconnected")
        self.buf += data
        for level, typ, payload in anc:
            if level == socket.SOL_SOCKET and typ == socket.SCM_RIGHTS:
                fds = array.array("i")
                fds.frombytes(payload[:len(payload) - len(payload) %
                                      fds.itemsize])
                self.rx_fds.extend(fds)

    def _recv_raw(self, timeout):
        while True:
            need = self._need()
            if need is not None and len(self.buf) >= need:
                raw, self.buf = self.buf[:need], self.buf[need:]
                msg = parse_msg(raw)
                nfds = msg.field(FIELD_UNIX_FDS, 0) or 0
                msg.fds, self.rx_fds = (self.rx_fds[:nfds],
                                        self.rx_fds[nfds:])
                return msg
            self._fill(timeout)

    def recv(self, timeout=None):
        if self.pending:
            return self.pending.pop(0)
        return self._recv_raw(timeout)

    def send(self, mtype, fields, body=b"", fds=()):
        self.serial += 1
        if fds:
            fields = list(fields) + [(FIELD_UNIX_FDS, ("u", len(fds)))]
        raw = build_msg(mtype, self.serial, fields, body)
        if fds:
            self.sock.sendmsg([raw],
                              [(socket.SOL_SOCKET, socket.SCM_RIGHTS,
                                array.array("i", list(fds)))])
        else:
            self.sock.sendall(raw)
        return self.serial

    def call(self, dest, path, iface, member, sig="", args=(), timeout=20):
        body, fds = marshal_body(sig, args)
        fields = [(FIELD_PATH, ("o", path)),
                  (FIELD_IFACE, ("s", iface)),
                  (FIELD_MEMBER, ("s", member))]
        if dest:
            fields.append((FIELD_DEST, ("s", dest)))
        if sig:
            fields.append((FIELD_SIG, ("g", sig)))
        serial = self.send(1, fields, body, fds)
        while True:
            msg = self._recv_raw(timeout)
            if msg.mtype == 2 and msg.reply_serial == serial:
                return msg.args()
            if msg.mtype == 3 and msg.reply_serial == serial:
                desc = msg.args()
                raise DBusError("%s: %s" % (msg.error_name,
                                            desc[0] if desc else ""))
            self.pending.append(msg)

    def reply(self, req, sig="", args=()):
        body, fds = marshal_body(sig, args)
        fields = [(FIELD_REPLY, ("u", req.serial))]
        if req.sender:
            fields.append((FIELD_DEST, ("s", req.sender)))
        if sig:
            fields.append((FIELD_SIG, ("g", sig)))
        self.send(2, fields, body, fds)

    def reply_error(self, req, name, text):
        body, _ = marshal_body("s", (text,))
        fields = [(FIELD_ERROR, ("s", name)),
                  (FIELD_REPLY, ("u", req.serial))]
        if req.sender:
            fields.append((FIELD_DEST, ("s", req.sender)))
        fields.append((FIELD_SIG, ("g", "s")))
        self.send(3, fields, body)

    def emit(self, path, iface, member, sig, args, dest=None):
        body, fds = marshal_body(sig, args)
        fields = [(FIELD_PATH, ("o", path)),
                  (FIELD_IFACE, ("s", iface)),
                  (FIELD_MEMBER, ("s", member)),
                  (FIELD_SIG, ("g", sig))]
        if dest:
            fields.append((FIELD_DEST, ("s", dest)))
        self.send(4, fields, body, fds)

    def request_name(self, name):
        return self.call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                         "org.freedesktop.DBus", "RequestName", "su",
                         (name, 4))[0]

    def wait_signal(self, pred, timeout=20):
        deadline = time.monotonic() + timeout
        while True:
            for i, m in enumerate(self.pending):
                if m.mtype == 4 and pred(m):
                    return self.pending.pop(i)
            left = deadline - time.monotonic()
            if left <= 0:
                raise TimeoutError("signal not received in time")
            m = self._recv_raw(left)
            if m.mtype == 4 and pred(m):
                return m
            self.pending.append(m)


# ---------------------------------------------------------------------------
# Upstream mock org.freedesktop.portal.Desktop (runs in a thread on the
# private upstream bus). Implements non-FileChooser methods so passthrough
# can be verified end to end.
# ---------------------------------------------------------------------------


class UpstreamMock(threading.Thread):
    def __init__(self, addr, problems):
        super().__init__(daemon=True)
        self.addr = addr
        self.problems = problems
        self.unique = None
        self.ready = threading.Event()
        self.stopping = False

    def run(self):
        try:
            conn = BusConn(self.addr)
            self.unique = conn.unique
            conn.request_name(PORTAL)
            self.ready.set()
            while True:
                msg = conn.recv()
                if msg.mtype != 1:
                    continue
                iface, member = msg.iface, msg.member
                if iface == "org.freedesktop.DBus.Peer" and member == "Ping":
                    conn.reply(msg)
                elif iface == "org.freedesktop.DBus.Introspectable" and \
                        member == "Introspect":
                    conn.reply(msg, "s", ("<node/>",))
                elif iface == "org.example.Test" and member == "Echo":
                    conn.reply(msg, "s", (msg.args()[0],))
                elif iface == "org.freedesktop.portal.Settings" and \
                        member == "Read":
                    conn.reply(msg, "v", (("s", "mock-value"),))
                elif iface == "org.example.Test" and member == "GetFd":
                    fd = os.memfd_create("wayluse-upstream-fd")
                    os.write(fd, b"fd-pass-ok")
                    conn.reply(msg, "h", (fd,))
                    os.close(fd)
                elif iface == "org.example.Test" and member == "TakeFd":
                    got = msg.args()[0]
                    data = os.pread(got, 64, 0)
                    os.close(got)
                    conn.reply(msg, "b", (data == b"client-fd-data",))
                else:
                    conn.reply_error(msg,
                                     "org.freedesktop.DBus.Error.UnknownMethod",
                                     "no such method %s.%s" % (iface, member))
        except Exception as exc:
            self.ready.set()
            if not self.stopping:
                self.problems.append(exc)


# ---------------------------------------------------------------------------
# Generated fake impl portal backend (activated on the private bus).
# ---------------------------------------------------------------------------

BACKEND_SCRIPT = """#!%(python)s
import json
import os
import sys

sys.path.insert(0, %(tests_dir)r)
from dbus_picker_integration import BusConn, plain

RECORD = %(record)r

conn = BusConn(os.environ["DBUS_SESSION_BUS_ADDRESS"])
conn.request_name(%(impl_name)r)


def jdump(name, obj):
    path = os.path.join(RECORD, name)
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(obj, f)
    os.replace(tmp, path)


jdump("env.json", {
    "pid": os.getpid(),
    "WAYLAND_DISPLAY": os.environ.get("WAYLAND_DISPLAY"),
    "DISPLAY": os.environ.get("DISPLAY"),
    "XAUTHORITY": os.environ.get("XAUTHORITY"),
})

held = {}
seq = 0
while True:
    msg = conn.recv()
    if msg.mtype != 1:
        continue
    if msg.iface == "org.freedesktop.DBus.Peer" and msg.member == "Ping":
        conn.reply(msg)
        continue
    if msg.iface == %(impl_fc)r and msg.member in (
            "OpenFile", "SaveFile", "SaveFiles"):
        handle, app_id, parent, title, options = msg.args()
        seq += 1
        jdump("call%%d.json" %% seq, {
            "member": msg.member,
            "sender": msg.sender,
            "handle": handle,
            "app_id": app_id,
            "parent_window": parent,
            "title": title,
            "options": {k: plain(v) for k, v in options.items()},
        })
        if options.get("hold_for_close") == ("v", "b", True):
            held[handle] = (msg, seq)
            continue
        conn.reply(msg, "ua{sv}",
                   (0, {"uris": ("as", ["file:///from-gui-backend.txt"])}))
    elif msg.iface == %(impl_req)r and msg.member == "Close":
        req, call_seq = held.pop(msg.path, (None, 0))
        jdump("close.json", {"path": msg.path, "held_seq": call_seq})
        conn.reply(msg)
        if req is not None:
            conn.reply(req, "ua{sv}", (1, {}))
    else:
        conn.reply_error(msg, "org.freedesktop.DBus.Error.UnknownMethod",
                         "unknown call %%s.%%s" %% (msg.iface, msg.member))
"""

# ---------------------------------------------------------------------------
# Test helpers
# ---------------------------------------------------------------------------


def wait_for_path(path, timeout=15):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if os.path.exists(path):
            return True
        time.sleep(0.02)
    return False


def wait_json(path, timeout=20):
    deadline = time.monotonic() + timeout
    while True:
        try:
            with open(path) as f:
                return json.load(f)
        except (OSError, json.JSONDecodeError):
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.05)


def find_procs(substr):
    out = []
    for pid in os.listdir("/proc"):
        if not pid.isdigit():
            continue
        try:
            with open("/proc/%s/cmdline" % pid, "rb") as f:
                cmd = f.read().replace(b"\0", b" ")
            if substr.encode() in cmd:
                out.append(int(pid))
        except OSError:
            pass
    return out


def pid_alive(pid):
    try:
        with open("/proc/%d/stat" % pid) as f:
            return f.read().rsplit(")", 1)[1].split()[1] != "Z"
    except (OSError, IndexError):
        return False


def wait_dead(pid, timeout=8):
    deadline = time.monotonic() + timeout
    while pid_alive(pid) and time.monotonic() < deadline:
        time.sleep(0.05)
    return not pid_alive(pid)


def file_uris(*paths):
    return ["file://" + quote(p) for p in paths]


def main():
    tmp = tempfile.mkdtemp(prefix="wayluse-dbus-it-")
    os.chmod(tmp, 0o700)
    runtime = tmp
    record = os.path.join(tmp, "rec")
    os.mkdir(record)
    problems = []
    procs = []
    daemon_log = tempfile.TemporaryFile(mode="w+t")

    def log_tail():
        daemon_log.seek(0)
        return daemon_log.read()[-4000:]

    try:
        # 1. Dummy upstream Wayland socket.
        wl = socket.socket(socket.AF_UNIX)
        wl.bind(os.path.join(runtime, "fake-wl"))
        wl.listen(4)

        # 2. Private upstream dbus-daemon acting as the host session bus.
        bus = subprocess.Popen(
            ["dbus-daemon", "--session", "--nofork", "--print-address"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
            env={"PATH": os.environ["PATH"], "HOME": tmp})
        procs.append(bus)
        up_addr = bus.stdout.readline().strip()
        assert up_addr.startswith("unix:"), up_addr

        # 3. Upstream mock portal service (owns the portal name before
        #    wayluse starts so the proxy can track its unique name).
        mock = UpstreamMock(up_addr, problems)
        mock.start()
        assert mock.ready.wait(15) and mock.unique, "mock failed to start"
        assert not problems, problems

        # 4. XDG config/data dirs for the private portal backend.
        cfg = os.path.join(tmp, "cfg")
        data = os.path.join(tmp, "data")
        os.makedirs(os.path.join(cfg, "xdg-desktop-portal"))
        os.makedirs(os.path.join(data, "xdg-desktop-portal", "portals"))
        os.makedirs(os.path.join(data, "dbus-1", "services"))

        backend_path = os.path.join(tmp, "fake_backend.py")
        with open(backend_path, "w") as f:
            f.write(BACKEND_SCRIPT % {
                "python": sys.executable,
                "tests_dir": TESTS_DIR,
                "record": record,
                "impl_name": IMPL_NAME,
                "impl_fc": IMPL_FC_IFACE,
                "impl_req": IMPL_REQ_IFACE,
            })
        os.chmod(backend_path, 0o755)

        portals_conf = "[preferred]\norg.freedesktop.impl.portal.FileChooser=test\n"
        for name in ("portals.conf", "test-portals.conf"):
            with open(os.path.join(cfg, "xdg-desktop-portal", name), "w") as f:
                f.write(portals_conf)
        with open(os.path.join(data, "xdg-desktop-portal", "portals",
                               "test.portal"), "w") as f:
            f.write("[portal]\n"
                    "DBusName=%s\n"
                    "Interfaces=org.freedesktop.impl.portal.FileChooser;\n"
                    "UseIn=test\n" % IMPL_NAME)
        with open(os.path.join(data, "dbus-1", "services",
                               IMPL_NAME + ".service"), "w") as f:
            f.write("[D-BUS Service]\n"
                    "Name=%s\n"
                    "Exec=%s\n"
                    "SystemdService=dbus-%s.service\n"
                    % (IMPL_NAME, backend_path, IMPL_NAME))

        # 5. wayluse daemon pointed at the isolated runtime, fake
        #    upstream Wayland socket, and private upstream bus.
        daemon_env = {
            "PATH": os.environ["PATH"],
            "HOME": tmp,
            "XDG_RUNTIME_DIR": runtime,
            "DBUS_SESSION_BUS_ADDRESS": up_addr,
            "XDG_CONFIG_HOME": cfg,
            "XDG_DATA_DIRS": data,
            "XDG_CURRENT_DESKTOP": "test",
        }
        ctl_env = {"PATH": os.environ["PATH"], "XDG_RUNTIME_DIR": runtime}

        # Compat: a second daemon with -D off keeps the old display
        # reply and rejects picker commands.
        d2 = subprocess.Popen(
            [WAYLUSE, "daemon", "-q", "-X", "off", "-D", "off",
             "-n", "wayluse-plain", "-u", "fake-wl"],
            env=daemon_env, stdout=daemon_log, stderr=daemon_log)
        procs.append(d2)
        assert wait_for_path(os.path.join(runtime, "wayluse-plain.ctl"), 15), \
            log_tail()

        def ctl(*args, name="wayluse-test", cwd=None):
            return subprocess.run([WAYLUSE, "-n", name] + list(args),
                                  env=ctl_env, cwd=cwd,
                                  capture_output=True, text=True)

        r = ctl("display", name="wayluse-plain")
        assert r.stdout == "wayland=wayluse-plain x11=none\n", r.stdout
        assert not os.path.exists(os.path.join(runtime, "wayluse-plain.dbus"))
        r = ctl("picker", "list", name="wayluse-plain")
        assert r.stdout == "err dbus proxy not active\n", r.stdout
        r = subprocess.run([WAYLUSE, "daemon", "-D", "bogus"], env=daemon_env,
                           capture_output=True, text=True)
        assert r.returncode == 2, r.returncode
        d2.terminate()
        d2.wait(timeout=10)
        procs.remove(d2)

        daemon = subprocess.Popen(
            [WAYLUSE, "daemon", "-q", "-X", "off",
             "-n", "wayluse-test", "-u", "fake-wl"],
            env=daemon_env, stdout=daemon_log, stderr=daemon_log)
        procs.append(daemon)

        sock = os.path.join(runtime, "wayluse-test")
        dbus_sock = sock + ".dbus"
        assert wait_for_path(dbus_sock, 15), \
            "no .dbus socket; daemon died? log: " + log_tail()
        assert daemon.poll() is None
        dbus_addr = "unix:path=" + dbus_sock

        def picker_list():
            res = ctl("picker", "list")
            assert res.returncode == 0, res
            lines = res.stdout.splitlines()
            assert lines and lines[-1] == "end", res.stdout
            return lines[:-1]

        # (a) display reports the proxied bus address.
        r = ctl("display")
        expect = "wayland=wayluse-test x11=none dbus=%s\n" % dbus_addr
        assert r.stdout == expect, (r.stdout, expect)

        # (b) launch -- env exports WAYLAND_DISPLAY + DBUS address.
        r = subprocess.run([WAYLUSE, "-n", "wayluse-test", "launch",
                            "--", "env"], env=ctl_env,
                           capture_output=True, text=True)
        assert r.returncode == 0, r
        assert "WAYLAND_DISPLAY=wayluse-test\n" in r.stdout, r.stdout
        assert ("DBUS_SESSION_BUS_ADDRESS=%s\n" % dbus_addr) in r.stdout, \
            r.stdout

        # Raw client on the proxied bus.
        cli = BusConn(dbus_addr)
        uniq_seg = cli.unique.lstrip(":").replace(".", "_")

        def open_file(member="OpenFile", title="T", options=None, timeout=20,
                      dest=PORTAL):
            opts = {} if options is None else dict(options)
            handle = cli.call(dest, PORTAL_PATH, FC_IFACE, member,
                              "ssa{sv}", ("", title, opts),
                              timeout=timeout)[0]
            sig = cli.wait_signal(
                lambda m: m.path == handle and
                m.member == "Response", timeout)
            code, results = sig.args()
            return handle, sig, code, results

        # (c) Passthrough: bus methods, Settings.Read, custom method, FDs.
        owner = cli.call("org.freedesktop.DBus", "/org/freedesktop/DBus",
                         "org.freedesktop.DBus", "GetNameOwner", "s",
                         (PORTAL,))[0]
        assert owner == mock.unique, (owner, mock.unique)
        echo = cli.call(PORTAL, "/org/example/Test",
                        "org.example.Test", "Echo", "s",
                        ("hello-proxy",))[0]
        assert echo == "hello-proxy", echo
        val = cli.call(PORTAL, PORTAL_PATH,
                       "org.freedesktop.portal.Settings", "Read", "ss",
                       ("org.test", "key"))[0]
        assert val == ("v", "s", "mock-value"), val
        assert cli.call(PORTAL, PORTAL_PATH,
                        "org.freedesktop.DBus.Peer", "Ping") == []
        if cli.fd_ok:
            got = cli.call(PORTAL, "/org/example/Test",
                           "org.example.Test", "GetFd", "", ())[0]
            assert os.pread(got, 64, 0) == b"fd-pass-ok"
            os.close(got)
            mfd = os.memfd_create("wayluse-client-fd")
            os.write(mfd, b"client-fd-data")
            os.lseek(mfd, 0, 0)
            ok = cli.call(PORTAL, "/org/example/Test",
                          "org.example.Test", "TakeFd", "h", (mfd,))[0]
            os.close(mfd)
            assert ok is True, ok

        # (d) picker next -> gdbus OpenFile -> raw OpenFile with exact
        #     METHOD_RETURN path + Request::Response signal.
        r = ctl("picker", "next", "/tmp/a.png")
        assert r.stdout == "ok\n", r.stdout
        assert picker_list() == ["0 file:///tmp/a.png"]
        try:
            cli.call("org.example.Unowned", PORTAL_PATH, FC_IFACE, "OpenFile",
                     "ssa{sv}", ("", "Other service", {}))
        except DBusError as error:
            assert "org.freedesktop.DBus.Error.ServiceUnknown" in str(error), error
        else:
            raise AssertionError("intercepted a call addressed to another service")
        assert picker_list() == ["0 file:///tmp/a.png"]
        g = subprocess.run(
            ["gdbus", "call", "--address", dbus_addr,
             "--dest", PORTAL,
             "--object-path", PORTAL_PATH,
             "--method", FC_IFACE + ".OpenFile",
             "''", "'Pick a file'", "{'handle_token': <'g1'>}"],
            capture_output=True, text=True, timeout=30)
        assert g.returncode == 0, g.stderr
        assert "/org/freedesktop/portal/desktop/request/" in g.stdout, \
            g.stdout
        assert picker_list() == []

        r = ctl("picker", "next", "/tmp/a.png")
        assert r.stdout == "ok\n", r.stdout
        handle, sig, code, results = open_file(
            title="Queued", options={"handle_token": ("s", "t123")},
            dest=owner)
        assert handle == \
            "/org/freedesktop/portal/desktop/request/%s/t123" % uniq_seg, \
            handle
        assert sig.iface == "org.freedesktop.portal.Request", sig.iface
        assert sig.sender in (mock.unique, PORTAL), sig.sender
        assert code == 0, code
        assert results == {"uris": ("v", "as", ["file:///tmp/a.png"])}, \
            results
        assert picker_list() == []

        # (e) multiple files: spaces, UTF-8, relative paths resolved
        #     against the caller's cwd.
        workdir = os.path.join(tmp, "work dir")
        os.mkdir(workdir)
        args = ["rel file.txt", "日本語.txt", "plain.txt"]
        exp_uris = file_uris(*[os.path.join(workdir, a) for a in args])
        r = ctl("picker", "next", *args, cwd=workdir)
        assert r.stdout == "ok\n", r.stdout
        assert picker_list() == ["0 " + " ".join(exp_uris)]
        _, _, code, results = open_file(title="Multi")
        assert code == 0
        assert results["uris"] == ("v", "as", exp_uris), results

        # (f) --cancel -> response 1, empty results dict.
        r = ctl("picker", "next", "--cancel")
        assert r.stdout == "ok\n", r.stdout
        assert picker_list() == ["0 cancel"]
        _, _, code, results = open_file(title="Cancel")
        assert code == 1, code
        assert results == {}, results

        # (g) picker clear empties multiple queued entries.
        assert ctl("picker", "next", "/tmp/1.png").stdout == "ok\n"
        assert ctl("picker", "next", "/tmp/2.png").stdout == "ok\n"
        assert len(picker_list()) == 2
        assert ctl("picker", "clear").stdout == "ok\n"
        assert picker_list() == []

        # (h) SaveFile and SaveFiles consume queued entries the same way.
        assert ctl("picker", "next",
                   "/tmp/save target.png").stdout == "ok\n"
        _, _, code, results = open_file(member="SaveFile", title="Save")
        assert code == 0
        assert results["uris"] == ("v", "as",
                                   ["file:///tmp/save%20target.png"]), results
        assert ctl("picker", "next",
                   "/tmp/s1.png", "/tmp/s2.png").stdout == "ok\n"
        _, _, code, results = open_file(member="SaveFiles", title="Saves")
        assert code == 0
        assert results["uris"] == ("v", "as",
                                   ["file:///tmp/s1.png",
                                    "file:///tmp/s2.png"]), results

        # (i) Empty queue -> private-bus GUI portal fallback activates
        #     the fake backend with a proxied-Wayland environment.
        gui_opts = {
            "handle_token": ("s", "gui1"),
            "modal": ("b", True),
            "multiple": ("b", True),
            "filters": ("a(sa{sv})", [("Images",
                                       {"suffix": ("as", ["png", "jpg"])})]),
            "current_folder": ("ay", b"/tmp/seed"),
        }
        handle_gui, sig, code, results = open_file(
            title="GuiPick", options=gui_opts, timeout=30)
        assert handle_gui.startswith(
            "/org/freedesktop/portal/desktop/request/"), handle_gui
        envj = wait_json(os.path.join(record, "env.json"), 30)
        assert envj["WAYLAND_DISPLAY"] == "wayluse-test", envj
        assert envj["DISPLAY"] is None, envj
        assert envj["XAUTHORITY"] is None, envj
        callj = wait_json(os.path.join(record, "call1.json"), 30)
        assert callj["member"] == "OpenFile", callj
        assert callj["handle"].startswith(
            "/org/freedesktop/portal/desktop/request/"), callj
        assert callj["title"] == "GuiPick", callj
        opts_seen = callj["options"]
        assert "handle_token" not in opts_seen, opts_seen
        assert opts_seen["modal"] == {"variant": "b", "value": True}, \
            opts_seen
        assert opts_seen["multiple"]["value"] is True, opts_seen
        assert opts_seen["filters"]["variant"] == "a(sa{sv})", opts_seen
        assert opts_seen["current_folder"]["value"] == "/tmp/seed", \
            opts_seen
        assert code == 0, code
        assert results["uris"] == ("v", "as",
                                   ["file:///from-gui-backend.txt"]), results

        # (j) Request.Close propagates to the impl backend on the
        #     private bus.
        hold_opts = {"handle_token": ("s", "hold1"),
                     "hold_for_close": ("b", True)}
        handle2 = cli.call(PORTAL, PORTAL_PATH, FC_IFACE, "OpenFile",
                           "ssa{sv}", ("", "HoldMe", hold_opts),
                           timeout=30)[0]
        callj2 = wait_json(os.path.join(record, "call2.json"), 30)
        assert callj2["options"]["hold_for_close"]["value"] is True, \
            callj2
        cli.call(PORTAL, handle2,
                 "org.freedesktop.portal.Request", "Close", "", (),
                 timeout=20)
        closej = wait_json(os.path.join(record, "close.json"), 20)
        assert closej["path"] == callj2["handle"], (closej, callj2)

        # Private dbus-daemon + backend pids before shutdown.
        portal_pids = find_procs(dbus_sock + ".portal.d/session.conf")
        backend_pid = envj["pid"]
        assert portal_pids, "private dbus-daemon not found"
        assert pid_alive(backend_pid)

        # (k) Clean shutdown: sockets/dir removed, no orphan processes.
        daemon.terminate()
        daemon.wait(timeout=15)
        procs.remove(daemon)
        assert not os.path.exists(dbus_sock)
        assert not os.path.exists(sock)
        assert not os.path.exists(sock + ".ctl")
        assert not glob.glob(os.path.join(runtime, "*.portal.d"))
        for pid in portal_pids + [backend_pid]:
            assert wait_dead(pid), "process %d leaked" % pid
        assert not find_procs(backend_path), "fake backend leaked"

        assert not problems, problems

    except Exception:
        sys.stderr.write("wayluse daemon log tail:\n" + log_tail() + "\n")
        raise
    finally:
        for p in procs:
            try:
                p.terminate()
            except OSError:
                pass
        for p in procs:
            try:
                p.wait(timeout=10)
            except Exception:
                try:
                    p.kill()
                except OSError:
                    pass
        mock.stopping = True
        wl.close()
        daemon_log.close()
        shutil.rmtree(tmp, ignore_errors=True)

    print("dbus picker integration passed")


if __name__ == "__main__":
    main()
