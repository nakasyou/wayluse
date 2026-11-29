use browser_extension_client::framing::{encode_frame, read_frame};
use browser_extension_client::host::run_native_host_with_io;
use serde_json::{Value, json};
use std::io::{BufReader, Read, Write};
use std::os::unix::net::UnixStream;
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
    let dir = PathBuf::from(format!("/tmp/wl-dae-{tag}-{}-{nanos}", std::process::id()));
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

#[test]
fn daemon_integrates_browser_ax_snapshot_fill_click_and_stale_epoch() {
    let dir = temp_dir("e2e");
    let browser_sock = dir.join("host.sock");
    let daemon_sock = dir.join("wayluse.ctl");

    // 1. Start Rust native-messaging host with mock Chrome extension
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

    let loader_id = Arc::new(Mutex::new("l1".to_string()));
    let active_dialog = Arc::new(Mutex::new(false));
    let recorded_calls = Arc::new(Mutex::new(Vec::<Value>::new()));

    let loader_clone = Arc::clone(&loader_id);
    let dlg_clone = Arc::clone(&active_dialog);
    let rec_clone = Arc::clone(&recorded_calls);
    let ext_in_clone = ext_in_tx.clone();

    thread::spawn(move || {
        let mut r = BufReader::new(ChanReader {
            rx: ext_out_rx,
            buf: Vec::new(),
            pos: 0,
        });
        while let Ok(Some(req)) = read_frame(&mut r) {
            rec_clone.lock().unwrap().push(req.clone());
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
                "getTabs" => json!([{ "id": 42, "title": "GitHub", "url": "https://github.com/login" }]),
                "moveMouse" => json!({}),
                "executeCdp" => {
                    let cdp_method = params.get("method").and_then(Value::as_str).unwrap_or("");
                    match cdp_method {
                        "Page.getFrameTree" => {
                            let lid = loader_clone.lock().unwrap().clone();
                            json!({ "frameTree": { "frame": { "id": "f1", "loaderId": lid } } })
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
                        "DOM.getContentQuads" => json!({ "quads": [[10, 20, 110, 20, 110, 60, 10, 60]] }),
                        _ => json!({}),
                    }
                }
                "command" => {
                    let cmd_type = params.get("type").and_then(Value::as_str).unwrap_or("");
                    match cmd_type {
                        "tab_get_js_dialog" => {
                            if *dlg_clone.lock().unwrap() {
                                json!({ "dialog": { "id": "dlg-9", "type": "confirm", "message": "Proceed?" } })
                            } else {
                                json!({})
                            }
                        }
                        "tab_handle_js_dialog" => {
                            *dlg_clone.lock().unwrap() = false;
                            json!({})
                        }
                        _ => json!({}),
                    }
                }
                _ => json!({}),
            };

            let reply = json!({ "jsonrpc": "2.0", "id": id, "result": result });
            let _ = ext_in_clone.send(encode_frame(&reply).unwrap());
        }
    });

    for _ in 0..50 {
        if browser_sock.exists() && UnixStream::connect(&browser_sock).is_ok() {
            break;
        }
        thread::sleep(Duration::from_millis(20));
    }

    // 2. Start wayluse-daemon (no_wayland: true)
    let (ready_tx, ready_rx) = mpsc::channel();
    let cfg = DaemonConfig {
        socket_path: daemon_sock.clone(),
        name: "wayluse-test".into(),
        browser_socket_path: browser_sock,
        atspi_bus_address: None,
        no_atspi: false,
        no_wayland: true,
        wayland_args: Vec::new(),
    };
    thread::spawn(move || {
        run_daemon_with_ready(cfg, Some(ready_tx)).unwrap();
    });
    ready_rx.recv_timeout(Duration::from_secs(5)).unwrap();

    let mut stream = UnixStream::connect(&daemon_sock).unwrap();
    let mut reader = BufReader::new(stream.try_clone().unwrap());

    // 3. wayluse/hello & ax/surfaces
    let hello = rpc_call(&mut stream, &mut reader, 1, "wayluse/hello", json!({}));
    assert_eq!(hello["result"]["browserConnected"], true);

    let surfaces = rpc_call(&mut stream, &mut reader, 2, "ax/surfaces", json!({}));
    assert_eq!(surfaces["result"]["surfaces"][0]["id"], "tab:42");

    // 4. ax/snapshot
    let snap = rpc_call(
        &mut stream,
        &mut reader,
        3,
        "ax/snapshot",
        json!({ "surface": "tab:42", "interactive": true }),
    );
    let snap_text = snap["result"]["text"].as_str().unwrap();
    assert!(snap_text.contains("textbox \"Username\""));
    let input_ref = snap["result"]["envelope"]["tree"]["children"][0]["ref"]
        .as_str()
        .unwrap()
        .to_string();
    let btn_ref = snap["result"]["envelope"]["tree"]["children"][1]["ref"]
        .as_str()
        .unwrap()
        .to_string();

    // 5. ax/fill infers surface purely from @snap:id
    let fill_res = rpc_call(
        &mut stream,
        &mut reader,
        4,
        "ax/fill",
        json!({ "target": input_ref, "value": "nakasyou" }),
    );
    assert_eq!(fill_res["result"]["ok"], true);

    // 6. ax/click triggers moveMouse + CDP click
    let click_res = rpc_call(
        &mut stream,
        &mut reader,
        5,
        "ax/click",
        json!({ "target": btn_ref }),
    );
    assert_eq!(click_res["result"]["ok"], true);
    assert!(
        recorded_calls
            .lock()
            .unwrap()
            .iter()
            .any(|c| c["method"] == "moveMouse")
    );

    // 7. JS dialog blocks page clicks with INTERRUPTED_BY_MODAL
    *active_dialog.lock().unwrap() = true;
    let blocked = rpc_call(
        &mut stream,
        &mut reader,
        6,
        "ax/click",
        json!({ "target": btn_ref }),
    );
    assert_eq!(blocked["error"]["data"]["code"], "INTERRUPTED_BY_MODAL");

    let dlg_ok = rpc_call(
        &mut stream,
        &mut reader,
        7,
        "ax/dialog",
        json!({ "surface": "tab:42", "action": "accept" }),
    );
    assert_eq!(dlg_ok["result"]["ok"], true);

    // 8. Epoch change rejects old ref with STALE_EPOCH
    *loader_id.lock().unwrap() = "l2".to_string();
    let stale = rpc_call(
        &mut stream,
        &mut reader,
        8,
        "ax/click",
        json!({ "target": btn_ref }),
    );
    assert_eq!(stale["error"]["data"]["code"], "STALE_EPOCH");

    let _ = ext_in_tx.send(Vec::new());
    let _ = std::fs::remove_dir_all(&dir);
}
