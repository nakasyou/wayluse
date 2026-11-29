use browser_extension_client::framing::{encode_frame, read_frame};
use browser_extension_client::host::run_native_host_with_io;
use serde_json::{Value, json};
use std::io::{BufRead, BufReader, Read, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::PathBuf;
use std::sync::{Arc, Mutex, mpsc};
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};
use wayluse_daemon::daemon::{DaemonConfig, run_daemon_with_ready};

fn temp_dir(tag: &str) -> PathBuf {
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_nanos()
        % 1_000_000_000;
    let dir = PathBuf::from(format!("/tmp/wl-atspi-{tag}-{}-{nanos}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    dir
}

struct ChanReader {
    rx: mpsc::Receiver<Vec<u8>>,
    buf: Vec<u8>,
    pos: usize,
}

impl Read for ChanReader {
    fn read(&mut self, out: &mut [u8]) -> std::io::Result<usize> {
        while self.pos >= self.buf.len() {
            match self.rx.recv() {
                Ok(chunk) if chunk.is_empty() => return Ok(0),
                Ok(chunk) => {
                    self.buf = chunk;
                    self.pos = 0;
                }
                Err(_) => return Ok(0),
            }
        }
        let n = (self.buf.len() - self.pos).min(out.len());
        out[..n].copy_from_slice(&self.buf[self.pos..self.pos + n]);
        self.pos += n;
        Ok(n)
    }
}

struct ChanWriter {
    tx: mpsc::Sender<Vec<u8>>,
}

impl Write for ChanWriter {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        self.tx
            .send(buf.to_vec())
            .map_err(|_| std::io::Error::new(std::io::ErrorKind::BrokenPipe, "closed"))?;
        Ok(buf.len())
    }

    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

fn rpc_call(
    stream: &mut UnixStream,
    reader: &mut BufReader<UnixStream>,
    id: u64,
    method: &str,
    params: Value,
) -> Value {
    let req = json!({
        "jsonrpc": "2.0",
        "id": id,
        "method": method,
        "params": params,
    });
    stream.write_all(&encode_frame(&req).unwrap()).unwrap();
    stream.flush().unwrap();
    loop {
        let msg = read_frame(reader).unwrap().unwrap();
        if msg.get("id").and_then(Value::as_u64) == Some(id) {
            return msg;
        }
    }
}

// --- Minimal Little-Endian D-Bus Wire Encoder/Decoder for AT-SPI2 Mock Server ---

struct DBuf(Vec<u8>);

impl DBuf {
    fn new() -> Self {
        Self(Vec::new())
    }
    fn pad(&mut self, align: usize) {
        while !self.0.len().is_multiple_of(align) {
            self.0.push(0);
        }
    }
    fn u8(&mut self, v: u8) {
        self.0.push(v);
    }
    fn u32(&mut self, v: u32) {
        self.pad(4);
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    fn i32(&mut self, v: i32) {
        self.u32(v as u32);
    }
    fn str(&mut self, s: &str) {
        let b = s.as_bytes();
        self.u32(b.len() as u32);
        self.0.extend_from_slice(b);
        self.0.push(0);
    }
    fn sig(&mut self, s: &str) {
        let b = s.as_bytes();
        self.u8(b.len() as u8);
        self.0.extend_from_slice(b);
        self.0.push(0);
    }
    fn patch32(&mut self, at: usize, v: u32) {
        self.0[at..at + 4].copy_from_slice(&v.to_le_bytes());
    }
}

fn rd32(p: &[u8]) -> u32 {
    u32::from_le_bytes([p[0], p[1], p[2], p[3]])
}

fn rd_str(p: &[u8], pos: &mut usize) -> String {
    *pos = (*pos + 3) & !3;
    let len = rd32(&p[*pos..*pos + 4]) as usize;
    *pos += 4;
    let s = String::from_utf8_lossy(&p[*pos..*pos + len]).into_owned();
    *pos += len + 1;
    s
}

fn rd_sig(p: &[u8], pos: &mut usize) -> String {
    let len = p[*pos] as usize;
    *pos += 1;
    let s = String::from_utf8_lossy(&p[*pos..*pos + len]).into_owned();
    *pos += len + 1;
    s
}

fn reply_begin(reply_serial: u32, sig: Option<&str>) -> (DBuf, usize) {
    let mut b = DBuf::new();
    b.u8(b'l');
    b.u8(2); // METHOD_RETURN
    b.u8(0);
    b.u8(1);
    b.u32(0); // body_len placeholder at 4
    b.u32(100 + reply_serial);
    b.u32(0); // fields_len placeholder at 12
    b.pad(8);
    b.u8(5);
    b.sig("u");
    b.u32(reply_serial);
    if let Some(s) = sig
        && !s.is_empty()
    {
        b.pad(8);
        b.u8(8);
        b.sig("g");
        b.sig(s);
    }
    let fields_len = (b.0.len() - 16) as u32;
    b.patch32(12, fields_len);
    b.pad(8);
    let body_off = b.0.len();
    (b, body_off)
}

fn send_reply(stream: &mut UnixStream, mut b: DBuf, body_off: usize) -> std::io::Result<()> {
    let body_len = (b.0.len() - body_off) as u32;
    b.patch32(4, body_len);
    stream.write_all(&b.0)?;
    stream.flush()
}

#[derive(Default)]
struct MockAtspiState {
    do_action_calls: Vec<(String, u32)>,
    set_text_calls: Vec<(String, String)>,
}

fn handle_dbus_conn(mut stream: UnixStream, state: Arc<Mutex<MockAtspiState>>) {
    let mut reader = BufReader::new(stream.try_clone().unwrap());
    let mut nul = [0u8; 1];
    if reader.read_exact(&mut nul).is_err() {
        return;
    }
    loop {
        let mut line = String::new();
        match reader.read_line(&mut line) {
            Ok(0) | Err(_) => return,
            Ok(_) => {
                if line.starts_with("AUTH ") {
                    if stream.write_all(b"OK deadbeef\r\n").is_err() {
                        return;
                    }
                } else if line == "BEGIN\r\n" {
                    break;
                }
            }
        }
    }

    loop {
        let mut hdr16 = [0u8; 16];
        if reader.read_exact(&mut hdr16).is_err() {
            break;
        }
        let body_len = rd32(&hdr16[4..8]) as usize;
        let serial = rd32(&hdr16[8..12]);
        let fields_len = rd32(&hdr16[12..16]) as usize;
        let body_off = (16 + fields_len + 7) & !7;
        let total = body_off + body_len;
        let mut pkt = vec![0u8; total];
        pkt[..16].copy_from_slice(&hdr16);
        if total > 16 && reader.read_exact(&mut pkt[16..]).is_err() {
            break;
        }

        let mut pos = 16usize;
        let fields_end = 16 + fields_len;
        let mut path = String::new();
        let mut member = String::new();
        while pos < fields_end {
            pos = (pos + 7) & !7;
            if pos >= fields_end {
                break;
            }
            let code = pkt[pos];
            pos += 1;
            let fsig = rd_sig(&pkt, &mut pos);
            match code {
                1 => path = rd_str(&pkt, &mut pos),
                3 => member = rd_str(&pkt, &mut pos),
                _ if fsig == "u" => {
                    pos = (pos + 3) & !3;
                    pos += 4;
                }
                _ if fsig == "g" => {
                    let _ = rd_sig(&pkt, &mut pos);
                }
                _ => {
                    let _ = rd_str(&pkt, &mut pos);
                }
            }
        }

        let res = match member.as_str() {
            "Hello" => {
                let (mut rep, off) = reply_begin(serial, Some("s"));
                rep.str(":1.1");
                send_reply(&mut stream, rep, off)
            }
            "GetConnectionUnixProcessID" => {
                let (mut rep, off) = reply_begin(serial, Some("u"));
                rep.u32(4242);
                send_reply(&mut stream, rep, off)
            }
            "GetChildren" => {
                let (mut rep, off) = reply_begin(serial, Some("a(so)"));
                rep.pad(4);
                let arr_at = rep.0.len();
                rep.u32(0);
                rep.pad(8);
                let start = rep.0.len();
                let children: &[(&str, &str)] = match path.as_str() {
                    "/org/a11y/atspi/accessible/root" => &[(":1.55", "/app")],
                    "/app" => &[(":1.55", "/win")],
                    "/win" => &[
                        (":1.55", "/btn"),
                        (":1.55", "/entry"),
                        (":1.55", "/web"),
                        (":1.55", "/org/a11y/atspi/null"),
                    ],
                    "/web" => &[(":1.55", "/web/dom_ignored")],
                    _ => &[],
                };
                for (bus, cpath) in children {
                    rep.pad(8);
                    rep.str(bus);
                    rep.str(cpath);
                }
                let arr_len = (rep.0.len() - start) as u32;
                rep.patch32(arr_at, arr_len);
                send_reply(&mut stream, rep, off)
            }
            "GetInterfaces" => {
                let (mut rep, off) = reply_begin(serial, Some("as"));
                let arr_at = rep.0.len();
                rep.u32(0);
                let start = rep.0.len();
                rep.str("org.a11y.atspi.Accessible");
                rep.str("org.a11y.atspi.Component");
                if path == "/btn" {
                    rep.str("org.a11y.atspi.Action");
                } else if path == "/entry" {
                    rep.str("org.a11y.atspi.Text");
                    rep.str("org.a11y.atspi.EditableText");
                }
                let arr_len = (rep.0.len() - start) as u32;
                rep.patch32(arr_at, arr_len);
                send_reply(&mut stream, rep, off)
            }
            "GetRoleName" => {
                let (mut rep, off) = reply_begin(serial, Some("s"));
                let role = match path.as_str() {
                    "/app" => "application",
                    "/win" => "frame",
                    "/btn" => "push button",
                    "/entry" => "entry",
                    "/web" => "document web",
                    "/web/dom_ignored" => "push button",
                    _ => "panel",
                };
                rep.str(role);
                send_reply(&mut stream, rep, off)
            }
            "GetState" => {
                let (mut rep, off) = reply_begin(serial, Some("au"));
                let mut low = (1u32 << 10) | (1u32 << 31) | (1u32 << 26); // ENABLED | VISIBLE | SHOWING
                if path == "/entry" {
                    low |= (1u32 << 8) | (1u32 << 12); // EDITABLE | FOCUSABLE
                }
                rep.u32(8);
                rep.u32(low);
                rep.u32(0);
                send_reply(&mut stream, rep, off)
            }
            "Get" => {
                let mut bpos = body_off;
                let _piface = rd_str(&pkt, &mut bpos);
                let prop = rd_str(&pkt, &mut bpos);
                let (mut rep, off) = reply_begin(serial, Some("v"));
                match prop.as_str() {
                    "Name" => {
                        rep.sig("s");
                        let name = match path.as_str() {
                            "/app" => "Chromium",
                            "/win" => "GitHub",
                            "/btn" => "Reload",
                            "/entry" => "Address bar",
                            "/web" => "GitHub Sign in",
                            "/web/dom_ignored" => "DOMIgnoredButton",
                            _ => "",
                        };
                        rep.str(name);
                    }
                    "CharacterCount" => {
                        rep.sig("i");
                        rep.i32(0);
                    }
                    _ => {
                        rep.sig("s");
                        rep.str("");
                    }
                }
                send_reply(&mut stream, rep, off)
            }
            "GetExtents" => {
                let (mut rep, off) = reply_begin(serial, Some("(iiii)"));
                rep.pad(8);
                let (x, y, w, h) = match path.as_str() {
                    "/btn" => (10, 20, 40, 30),
                    "/entry" => (60, 20, 220, 28),
                    "/web" => (0, 60, 1280, 740),
                    _ => (0, 0, 1280, 800),
                };
                rep.i32(x);
                rep.i32(y);
                rep.i32(w);
                rep.i32(h);
                send_reply(&mut stream, rep, off)
            }
            "GetActions" => {
                let (mut rep, off) = reply_begin(serial, Some("a(sss)"));
                rep.pad(4);
                let arr_at = rep.0.len();
                rep.u32(0);
                rep.pad(8);
                let start = rep.0.len();
                if path == "/btn" {
                    rep.pad(8);
                    rep.str("press");
                    rep.str("Press button");
                    rep.str("");
                }
                let arr_len = (rep.0.len() - start) as u32;
                rep.patch32(arr_at, arr_len);
                send_reply(&mut stream, rep, off)
            }
            "DoAction" => {
                let mut bpos = body_off;
                bpos = (bpos + 3) & !3;
                let idx = if bpos + 4 <= pkt.len() {
                    rd32(&pkt[bpos..bpos + 4])
                } else {
                    0
                };
                state.lock().unwrap().do_action_calls.push((path.clone(), idx));
                let (mut rep, off) = reply_begin(serial, Some("b"));
                rep.u32(1);
                send_reply(&mut stream, rep, off)
            }
            "GetText" => {
                let (mut rep, off) = reply_begin(serial, Some("s"));
                rep.str("");
                send_reply(&mut stream, rep, off)
            }
            "SetTextContents" => {
                let mut bpos = body_off;
                let text = rd_str(&pkt, &mut bpos);
                state.lock().unwrap().set_text_calls.push((path.clone(), text));
                let (mut rep, off) = reply_begin(serial, Some("b"));
                rep.u32(1);
                send_reply(&mut stream, rep, off)
            }
            "GrabFocus" => {
                let (mut rep, off) = reply_begin(serial, Some("b"));
                rep.u32(1);
                send_reply(&mut stream, rep, off)
            }
            _ => {
                let (rep, off) = reply_begin(serial, None);
                send_reply(&mut stream, rep, off)
            }
        };
        if res.is_err() {
            break;
        }
    }
}

fn find_ref_by_name(node: &Value, target_name: &str) -> Option<String> {
    if node.get("name").and_then(Value::as_str) == Some(target_name)
        && let Some(r) = node.get("ref").and_then(Value::as_str)
    {
        return Some(r.to_string());
    }
    if let Some(children) = node.get("children").and_then(Value::as_array) {
        for c in children {
            if let Some(found) = find_ref_by_name(c, target_name) {
                return Some(found);
            }
        }
    }
    None
}

#[test]
fn daemon_integrates_atspi_pruning_deep_browser_grafting_and_actions() {
    let dir = temp_dir("combo");
    let atspi_sock = dir.join("atspi.sock");
    let browser_sock = dir.join("host.sock");
    let daemon_sock = dir.join("wayluse.ctl");

    // 1. Start mock AT-SPI2 D-Bus server
    let atspi_state = Arc::new(Mutex::new(MockAtspiState::default()));
    let listener = UnixListener::bind(&atspi_sock).unwrap();
    let state_clone = Arc::clone(&atspi_state);
    thread::spawn(move || {
        for conn in listener.incoming().flatten() {
            let st = Arc::clone(&state_clone);
            thread::spawn(move || handle_dbus_conn(conn, st));
        }
    });

    // 2. Start Rust native-messaging host with mock Chrome extension
    let (ext_in_tx, ext_in_rx) = mpsc::channel::<Vec<u8>>();
    let (ext_out_tx, ext_out_rx) = mpsc::channel::<Vec<u8>>();
    let bsock = browser_sock.clone();
    thread::spawn(move || {
        run_native_host_with_io(
            ChanReader {
                rx: ext_in_rx,
                buf: Vec::new(),
                pos: 0,
            },
            ChanWriter { tx: ext_out_tx },
            Some(bsock),
        )
        .unwrap();
    });

    let cdp_calls = Arc::new(Mutex::new(Vec::<Value>::new()));
    let cdp_clone = Arc::clone(&cdp_calls);
    let net_recording = Arc::new(Mutex::new(false));
    let net_clone = Arc::clone(&net_recording);
    let console_cleared = Arc::new(Mutex::new(false));
    let console_clone = Arc::clone(&console_cleared);
    let ext_in_clone = ext_in_tx.clone();
    thread::spawn(move || {
        let mut r = BufReader::new(ChanReader {
            rx: ext_out_rx,
            buf: Vec::new(),
            pos: 0,
        });
        while let Ok(Some(req)) = read_frame(&mut r) {
            cdp_clone.lock().unwrap().push(req.clone());
            let id = req.get("id").cloned().unwrap_or(Value::Null);
            let method = req.get("method").and_then(Value::as_str).unwrap_or("");
            let params = req.get("params").cloned().unwrap_or_else(|| json!({}));

            let result = match method {
                "getInfo" => json!({
                    "name": "wayluse Browser Bridge",
                    "family": "chromium",
                    "metadata": { "extensionInstanceId": "ext-1" },
                    "capabilities": {},
                }),
                "getTabs" => {
                    json!([{ "id": 42, "title": "GitHub", "url": "https://github.com/login" }])
                }
                "moveMouse" => json!({}),
                "startNetworkCapture" => {
                    *net_clone.lock().unwrap() = true;
                    json!({ "tabId": params["tabId"].as_i64().unwrap_or(42) })
                }
                "stopNetworkCapture" => {
                    *net_clone.lock().unwrap() = false;
                    json!({
                        "log": {
                            "version": "1.2",
                            "creator": { "name": "Wayluse", "version": "0.1.0" },
                            "entries": [{ "_id": "req-1" }],
                            "_droppedEntries": 0,
                        }
                    })
                }
                "searchNetworkRequests" => {
                    let all = vec![json!({
                        "id": "req-1",
                        "url": "https://api.github.com/login",
                        "urlTruncated": false,
                        "method": "POST",
                        "status": 200,
                        "startedDateTime": "2026-11-29T00:00:00.000Z",
                        "time": 45,
                        "incomplete": false,
                    })];
                    let m_filter = params.get("method").and_then(Value::as_str);
                    let s_filter = params.get("status").and_then(Value::as_u64);
                    let q_filter = params.get("query").and_then(Value::as_str);
                    let filtered: Vec<Value> = all
                        .into_iter()
                        .filter(|e| {
                            m_filter.is_none_or(|m| {
                                e["method"].as_str().unwrap_or("").eq_ignore_ascii_case(m)
                            }) && s_filter.is_none_or(|s| e["status"].as_u64() == Some(s))
                                && q_filter.is_none_or(|q| {
                                    e["url"]
                                        .as_str()
                                        .unwrap_or("")
                                        .to_ascii_lowercase()
                                        .contains(&q.to_ascii_lowercase())
                                })
                        })
                        .collect();
                    let total = filtered.len();
                    json!({
                        "requests": filtered,
                        "total": total,
                        "nextOffset": Value::Null,
                        "recording": *net_clone.lock().unwrap(),
                        "droppedEntries": 0,
                    })
                }
                "getNetworkRequest" => json!({
                    "_id": params["id"].as_str().unwrap_or("req-1"),
                    "time": 45,
                    "request": {
                        "method": "POST",
                        "url": "https://api.github.com/login",
                        "headers": [{ "name": "content-type", "value": "application/json" }],
                    },
                    "response": {
                        "status": 200,
                        "statusText": "OK",
                        "headers": [{ "name": "content-type", "value": "application/json" }],
                    },
                    "_error": "",
                }),
                "executeCdp" => {
                    let cdp_method = params.get("method").and_then(Value::as_str).unwrap_or("");
                    match cdp_method {
                        "Page.getFrameTree" => {
                            json!({ "frameTree": { "frame": { "id": "f1", "loaderId": "l1" } } })
                        }
                        "Page.getLayoutMetrics" => {
                            json!({ "cssLayoutViewport": { "clientWidth": 1280, "clientHeight": 800 } })
                        }
                        "Accessibility.getFullAXTree" => json!({
                            "nodes": [
                                { "nodeId": "1", "role": { "value": "RootWebArea" }, "childIds": ["2", "3"] },
                                { "nodeId": "2", "parentId": "1", "role": { "value": "TextField" }, "name": { "value": "Username" }, "backendDOMNodeId": 201 },
                                { "nodeId": "3", "parentId": "1", "role": { "value": "button" }, "name": { "value": "Sign in" }, "backendDOMNodeId": 202 }
                            ]
                        }),
                        "DOM.resolveNode" => json!({ "object": { "objectId": "obj-201" } }),
                        "DOM.getContentQuads" => {
                            json!({ "quads": [[10, 20, 110, 20, 110, 60, 10, 60]] })
                        }
                        _ => json!({}),
                    }
                }
                "command" => {
                    if params.get("type").and_then(Value::as_str) == Some("tab_dev_logs") {
                        if params.get("clear").and_then(Value::as_bool) == Some(true) {
                            *console_clone.lock().unwrap() = true;
                            json!({ "logs": [], "total": 0, "cleared": true })
                        } else if *console_clone.lock().unwrap() {
                            json!({ "logs": [], "total": 0 })
                        } else {
                            let all = vec![
                                json!({
                                    "level": "warning",
                                    "source": "console",
                                    "text": "Deprecated token endpoint",
                                    "url": "https://github.com/app.js",
                                    "lineNumber": 14,
                                    "timestamp": 1000,
                                }),
                                json!({
                                    "level": "error",
                                    "source": "exception",
                                    "text": "TypeError: failed",
                                    "url": "https://github.com/app.js",
                                    "lineNumber": 99,
                                    "timestamp": 1001,
                                }),
                            ];
                            let levels = params.get("levels").and_then(Value::as_array);
                            let filter = params.get("filter").and_then(Value::as_str);
                            let filtered: Vec<Value> = all
                                .into_iter()
                                .filter(|entry| {
                                    let lvl_ok = levels.is_none_or(|arr| {
                                        let el = entry["level"].as_str().unwrap_or("");
                                        arr.iter().any(|v| v.as_str() == Some(el))
                                    });
                                    let flt_ok = filter.is_none_or(|f| {
                                        entry["text"]
                                            .as_str()
                                            .unwrap_or("")
                                            .to_ascii_lowercase()
                                            .contains(&f.to_ascii_lowercase())
                                    });
                                    lvl_ok && flt_ok
                                })
                                .collect();
                            let total = filtered.len();
                            let limit = params
                                .get("limit")
                                .and_then(Value::as_u64)
                                .map(|n| n as usize);
                            let sliced = match limit {
                                Some(n) if filtered.len() > n => {
                                    filtered[filtered.len() - n..].to_vec()
                                }
                                _ => filtered,
                            };
                            json!({ "logs": sliced, "total": total })
                        }
                    } else {
                        json!({})
                    }
                }
                _ => json!({}),
            };
            let resp = json!({ "id": id, "ok": true, "result": result });
            if ext_in_clone.send(encode_frame(&resp).unwrap()).is_err() {
                break;
            }
        }
    });

    for _ in 0..40 {
        if browser_sock.exists() {
            break;
        }
        thread::sleep(Duration::from_millis(25));
    }
    assert!(browser_sock.exists(), "host.sock never appeared");

    // 3. Start wayluse-daemon with mock AT-SPI bus + mock browser bridge
    let (ready_tx, ready_rx) = mpsc::channel();
    let cfg = DaemonConfig {
        socket_path: daemon_sock.clone(),
        name: "wayluse-test".into(),
        browser_socket_path: browser_sock.clone(),
        atspi_bus_address: Some(format!("unix:path={}", atspi_sock.display())),
        no_atspi: false,
        no_wayland: true,
        wayland_args: Vec::new(),
    };
    thread::spawn(move || {
        let _ = run_daemon_with_ready(cfg, Some(ready_tx));
    });
    ready_rx.recv_timeout(Duration::from_secs(5)).unwrap();

    let mut stream = UnixStream::connect(&daemon_sock).unwrap();
    let mut reader = BufReader::new(stream.try_clone().unwrap());

    // 4. Verify hello reports AT-SPI + browser
    let hello = rpc_call(&mut stream, &mut reader, 1, "wayluse/hello", json!({}));
    assert_eq!(hello["result"]["atspiAvailable"], json!(true));
    assert_eq!(hello["result"]["atspiBackend"], json!("dbus"));
    assert_eq!(hello["result"]["browserConnected"], json!(true));

    // 5. Default desktop snapshot prunes web container & annotates [subsurface=tab:42]
    let shallow = rpc_call(
        &mut stream,
        &mut reader,
        2,
        "ax/snapshot",
        json!({ "surface": "win:Chromium", "compact": false }),
    );
    assert!(shallow.get("error").is_none(), "shallow failed: {shallow:?}");
    assert_eq!(shallow["result"]["envelope"]["surface"]["backend"], json!("at_spi"));
    let shallow_text = shallow["result"]["text"].as_str().unwrap();
    assert!(shallow_text.contains("Reload"), "missing native button: {shallow_text}");
    assert!(shallow_text.contains("Address bar"), "missing native entry: {shallow_text}");
    assert!(
        shallow_text.contains("[subsurface=tab:42]"),
        "missing subsurface marker: {shallow_text}"
    );
    assert!(
        !shallow_text.contains("DOMIgnoredButton"),
        "web container child should be pruned: {shallow_text}"
    );
    assert!(
        !shallow_text.contains("Username"),
        "shallow snapshot must not graft CDP DOM: {shallow_text}"
    );

    // 6. Deep desktop snapshot grafts CDP AX subtree inline under document_web
    let deep = rpc_call(
        &mut stream,
        &mut reader,
        3,
        "ax/snapshot",
        json!({ "surface": "win:Chromium", "compact": false, "deep": true }),
    );
    assert!(deep.get("error").is_none(), "deep failed: {deep:?}");
    let deep_text = deep["result"]["text"].as_str().unwrap();
    assert!(deep_text.contains("Reload"));
    assert!(deep_text.contains("[subsurface=tab:42]"));
    assert!(deep_text.contains("Username"), "missing grafted CDP node: {deep_text}");
    assert!(deep_text.contains("Sign in"), "missing grafted CDP button: {deep_text}");
    assert!(
        !deep_text.contains("DOMIgnoredButton"),
        "native AT-SPI web child must still be pruned: {deep_text}"
    );

    let tree = &deep["result"]["envelope"]["tree"];
    let reload_ref = find_ref_by_name(tree, "Reload").unwrap();
    let addr_ref = find_ref_by_name(tree, "Address bar").unwrap();
    let user_ref = find_ref_by_name(tree, "Username").unwrap();
    let signin_ref = find_ref_by_name(tree, "Sign in").unwrap();

    // 7. Semantic AT-SPI actions on native widgets
    let click_native = rpc_call(
        &mut stream,
        &mut reader,
        4,
        "ax/click",
        json!({ "surface": "win:Chromium", "target": reload_ref }),
    );
    assert_eq!(click_native["result"]["backend_used"], json!("ax_semantic"));

    let fill_native = rpc_call(
        &mut stream,
        &mut reader,
        5,
        "ax/fill",
        json!({ "surface": "win:Chromium", "target": addr_ref, "value": "https://example.com" }),
    );
    assert_eq!(fill_native["result"]["backend_used"], json!("ax_semantic"));

    // 8. CDP-routed actions on grafted browser nodes inside desktop window surface
    let click_cdp = rpc_call(
        &mut stream,
        &mut reader,
        6,
        "ax/click",
        json!({ "surface": "win:Chromium", "target": signin_ref }),
    );
    assert_eq!(click_cdp["result"]["backend_used"], json!("cdp_input"));

    let fill_cdp = rpc_call(
        &mut stream,
        &mut reader,
        7,
        "ax/fill",
        json!({ "surface": "win:Chromium", "target": user_ref, "value": "alice" }),
    );
    assert_eq!(fill_cdp["result"]["backend_used"], json!("cdp_input"));

    // 9. Direct atspi:<bus>|<path> ax/action
    let direct_act = rpc_call(
        &mut stream,
        &mut reader,
        8,
        "ax/action",
        json!({ "target": "atspi::1.55|/btn", "action": "click" }),
    );
    assert_eq!(direct_act["result"]["backend_used"], json!("ax_semantic"));

    // 10. Unified ax/network and ax/console endpoints (both tab:42 and win:Chromium resolution)
    let net_start = rpc_call(
        &mut stream,
        &mut reader,
        9,
        "ax/network",
        json!({ "surface": "tab:42", "action": "start" }),
    );
    assert_eq!(net_start["result"]["ok"], json!(true));
    assert_eq!(net_start["result"]["tabId"], json!(42));

    let net_list = rpc_call(
        &mut stream,
        &mut reader,
        10,
        "ax/network",
        json!({
            "surface": "win:Chromium",
            "action": "requests",
            "method": "POST",
            "status": 200,
            "query": "login"
        }),
    );
    assert_eq!(net_list["result"]["surface"], json!("tab:42"));
    assert_eq!(net_list["result"]["total"], json!(1));
    assert_eq!(net_list["result"]["requests"][0]["id"], json!("req-1"));
    assert!(
        net_list["result"]["text"]
            .as_str()
            .unwrap()
            .contains("https://api.github.com/login")
    );

    let net_get = rpc_call(
        &mut stream,
        &mut reader,
        11,
        "ax/network",
        json!({ "surface": "tab:42", "action": "get", "id": "req-1" }),
    );
    assert_eq!(net_get["result"]["entry"]["response"]["status"], json!(200));

    let net_stop = rpc_call(
        &mut stream,
        &mut reader,
        12,
        "ax/network",
        json!({ "surface": "tab:42", "action": "stop" }),
    );
    assert_eq!(net_stop["result"]["log"]["version"], json!("1.2"));

    let console_filtered = rpc_call(
        &mut stream,
        &mut reader,
        13,
        "ax/console",
        json!({ "surface": "win:Chromium", "levels": ["error"], "filter": "TypeError", "limit": 5 }),
    );
    assert_eq!(console_filtered["result"]["surface"], json!("tab:42"));
    assert_eq!(console_filtered["result"]["total"], json!(1));
    assert_eq!(
        console_filtered["result"]["logs"][0]["text"],
        json!("TypeError: failed")
    );
    assert!(
        console_filtered["result"]["text"]
            .as_str()
            .unwrap()
            .contains("TypeError: failed")
    );

    let console_clear = rpc_call(
        &mut stream,
        &mut reader,
        14,
        "ax/console",
        json!({ "surface": "tab:42", "action": "clear" }),
    );
    assert_eq!(console_clear["result"]["cleared"], json!(true));

    let console_after = rpc_call(
        &mut stream,
        &mut reader,
        15,
        "ax/console",
        json!({ "surface": "tab:42" }),
    );
    assert_eq!(console_after["result"]["total"], json!(0));

    // Check side effects recorded on both AT-SPI and CDP mocks
    {
        let st = atspi_state.lock().unwrap();
        assert_eq!(st.do_action_calls, vec![("/btn".into(), 0), ("/btn".into(), 0)]);
        assert_eq!(
            st.set_text_calls,
            vec![("/entry".into(), "https://example.com".into())]
        );
    }
    {
        let calls = cdp_calls.lock().unwrap();
        let has_mouse = calls.iter().any(|c| {
            c.get("method").and_then(Value::as_str) == Some("executeCdp")
                && c["params"]["method"] == json!("Input.dispatchMouseEvent")
        });
        let has_fill = calls.iter().any(|c| {
            c.get("method").and_then(Value::as_str) == Some("executeCdp")
                && c["params"]["method"] == json!("Runtime.callFunctionOn")
                && c["params"]["commandParams"]["arguments"][0]["value"] == json!("alice")
        });
        assert!(has_mouse, "expected CDP Input.dispatchMouseEvent on Sign in");
        assert!(has_fill, "expected CDP Runtime.callFunctionOn for alice");
    }

    drop(reader);
    drop(stream);
    drop(ext_in_tx);
    let _ = std::fs::remove_dir_all(&dir);
}
