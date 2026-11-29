use browser_extension_client::ax::{
    AxErrorCode, JsDialogInfo, SnapshotOptions, SnapshotStore, SurfaceInfo, assign_snapshot_refs,
    build_js_dialog_modal, build_unified_tree_from_cdp, format_snapshot_envelope, next_snapshot_id,
    parse_ref, transform_tree,
};
use browser_extension_client::client::BrowserExtensionClient;
use browser_extension_client::framing::{encode_frame, read_frame};
use browser_extension_client::host::run_native_host_with_io;
use serde_json::{Value, json};
use std::io::{BufReader, Read, Write};
use std::os::unix::net::UnixStream;
use std::path::PathBuf;
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

fn temp_dir(tag: &str) -> PathBuf {
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_nanos()
        % 1_000_000_000;
    let dir = PathBuf::from(format!("/tmp/wl-bec-{tag}-{}-{nanos}", std::process::id()));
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

#[test]
fn framing_roundtrip() {
    let msg = json!({ "jsonrpc": "2.0", "id": 1, "method": "ping" });
    let bytes = encode_frame(&msg).unwrap();
    let mut cursor = std::io::Cursor::new(bytes);
    let decoded = read_frame(&mut cursor).unwrap().unwrap();
    assert_eq!(decoded, msg);
    assert!(read_frame(&mut cursor).unwrap().is_none());
}

#[test]
fn native_host_and_client_roundtrip_flattens_command_and_moves_cursor() {
    let dir = temp_dir("host");
    let sock = dir.join("host.sock");

    let (ext_in_tx, ext_in_rx) = mpsc::channel::<Vec<u8>>();
    let (ext_out_tx, ext_out_rx) = mpsc::channel::<Vec<u8>>();

    let host_sock = sock.clone();
    let host_handle = thread::spawn(move || {
        let reader = ChanReader {
            rx: ext_in_rx,
            buf: Vec::new(),
            pos: 0,
        };
        let writer = ChanWriter { tx: ext_out_tx };
        run_native_host_with_io(reader, writer, Some(host_sock)).unwrap();
    });

    // Wait for host socket to listen
    for _ in 0..50 {
        if sock.exists() && UnixStream::connect(&sock).is_ok() {
            break;
        }
        thread::sleep(Duration::from_millis(20));
    }

    // Fake Chrome extension reading from ext_out_rx and replying to ext_in_tx
    let recorded: std::sync::Arc<std::sync::Mutex<Vec<Value>>> =
        std::sync::Arc::new(std::sync::Mutex::new(Vec::new()));
    let rec_clone = std::sync::Arc::clone(&recorded);
    let ext_in_tx_clone = ext_in_tx.clone();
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
            let result = match method {
                "getTabs" => json!([{ "id": 7, "title": "Docs", "url": "https://example.com" }]),
                "moveMouse" => json!({}),
                "executeCdp" => json!({}),
                "command" => json!({ "handled": true }),
                _ => json!({}),
            };
            let reply = json!({ "jsonrpc": "2.0", "id": id, "result": result });
            let _ = ext_in_tx_clone.send(encode_frame(&reply).unwrap());
        }
    });

    let client = BrowserExtensionClient::connect(Some(&sock)).unwrap();

    // Local runtime check handled by native host without extension roundtrip
    let hello = client.request("wayluseRuntime/hello", json!({}), false).unwrap();
    assert_eq!(hello["protocolVersion"], 2);

    // Flattened top-level command
    let res = client
        .send_command(json!({ "type": "tab_ax_action", "browser_id": "default", "tab_id": "7", "action": { "kind": "click", "target": [10, 20] } }))
        .unwrap();
    assert_eq!(res["handled"], true);

    // cua_click calls moveMouse + Input.dispatchMouseEvent
    client
        .send_command(json!({ "type": "cua_click", "browser_id": "default", "tab_id": "7", "x": 50, "y": 60 }))
        .unwrap();

    // cua_keypress sends keyDown + keyUp
    client
        .send_command(json!({ "type": "cua_keypress", "browser_id": "default", "tab_id": "7", "keys": ["Control", "Enter"] }))
        .unwrap();

    let seen = recorded.lock().unwrap();
    let cmd_req = seen.iter().find(|m| m["method"] == "command").unwrap();
    assert_eq!(cmd_req["params"]["type"], "tab_ax_action");
    assert!(cmd_req["params"]["session_id"].is_string());
    assert!(seen.iter().any(|m| m["method"] == "moveMouse"));
    assert!(seen.iter().any(|m| {
        m["method"] == "executeCdp" && m["params"]["method"] == "Input.dispatchKeyEvent"
    }));

    drop(client);
    let _ = ext_in_tx.send(Vec::new()); // EOF to close host cleanly
    host_handle.join().unwrap();
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn cdp_ax_tree_and_snapshot_store_fail_closed() {
    assert_eq!(parse_ref("@s001:4").unwrap().snapshot_id.as_deref(), Some("s001"));
    assert_eq!(parse_ref("@12").unwrap().node_id, "12");

    let cdp_nodes = vec![
        json!({ "nodeId": "1", "role": { "value": "RootWebArea" }, "name": { "value": "App" }, "childIds": ["2"] }),
        json!({ "nodeId": "2", "parentId": "1", "role": { "value": "GenericContainer" }, "childIds": ["3", "4", "5"] }),
        json!({ "nodeId": "3", "parentId": "2", "role": { "value": "StaticText" }, "name": { "value": "Label" } }),
        json!({ "nodeId": "4", "parentId": "2", "role": { "value": "TextField" }, "name": { "value": "Email" }, "backendDOMNodeId": 101 }),
        json!({ "nodeId": "5", "parentId": "2", "role": { "value": "button" }, "name": { "value": "Submit" }, "backendDOMNodeId": 102 }),
    ];

    let raw = build_unified_tree_from_cdp(&cdp_nodes);
    let snap_id = next_snapshot_id();
    let mut counter = 1;
    let with_refs = assign_snapshot_refs(&raw, &snap_id, &mut counter);
    let filtered = transform_tree(
        &with_refs,
        &SnapshotOptions {
            interactive: true,
            compact: true,
            ..Default::default()
        },
        None,
    )
    .unwrap();
    let roles: Vec<&str> = filtered.children.iter().map(|c| c.role.as_str()).collect();
    assert_eq!(roles, vec!["textbox", "button"]);

    let surface = SurfaceInfo {
        id: "tab:7".into(),
        kind: "tab".into(),
        backend: "cdp".into(),
        title: "App".into(),
        app: None,
        url: Some("https://example.com".into()),
        viewport_width: 1280,
        viewport_height: 800,
        epoch: "f1:l1".into(),
    };
    let modal = build_js_dialog_modal(
        &JsDialogInfo {
            id: "dlg-1".into(),
            dialog_type: "confirm".into(),
            message: Some("Leave?".into()),
            default_prompt: None,
        },
        &snap_id,
    );
    let mut store = SnapshotStore::default();
    store.record(&surface, &snap_id, &filtered, std::slice::from_ref(&modal));

    let env = browser_extension_client::ax::SnapshotEnvelope {
        surface,
        snapshot_id: snap_id.clone(),
        diff_from: None,
        modals: vec![modal],
        tree: filtered,
    };
    let text = format_snapshot_envelope(&env);
    assert!(text.contains("surface=tab:7"));
    assert!(text.contains("! modal dialog \"Leave?\""));

    let btn_ref = format!("@{snap_id}:2");
    assert!(store.resolve_ref(&btn_ref, Some("tab:7"), Some("f1:l1")).is_ok());
    let err = store
        .resolve_ref(&btn_ref, Some("tab:7"), Some("f1:l2"))
        .unwrap_err();
    assert_eq!(err.code, AxErrorCode::StaleEpoch);
    assert!(err.retryable);
}
