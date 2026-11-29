use crate::ax::JsDialogInfo;
use crate::framing::{encode_frame, read_frame};
use crate::host::default_socket_path;
use serde_json::{Map, Value, json};
use std::collections::HashMap;
use std::io::{BufReader, Write};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex, mpsc};
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

const DEFAULT_TIMEOUT: Duration = Duration::from_secs(30);

fn gen_session_id() -> String {
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    format!("wayluse-{}-{nanos}", std::process::id())
}

#[derive(Clone)]
pub struct BrowserExtensionClient {
    writer: Arc<Mutex<UnixStream>>,
    next_id: Arc<AtomicU64>,
    next_turn: Arc<AtomicU64>,
    session_id: String,
    pending: Arc<Mutex<HashMap<u64, mpsc::Sender<Result<Value, String>>>>>,
    dialogs: Arc<Mutex<HashMap<i64, JsDialogInfo>>>,
    subscribers: Arc<Mutex<Vec<mpsc::Sender<Value>>>>,
    connected_path: PathBuf,
}

impl BrowserExtensionClient {
    pub fn connect(sock_path: Option<&Path>) -> Result<Self, String> {
        let path = sock_path
            .map(Path::to_path_buf)
            .unwrap_or_else(default_socket_path);
        let stream = UnixStream::connect(&path)
            .map_err(|e| format!("failed to connect to {}: {e}", path.display()))?;
        let reader_stream = stream
            .try_clone()
            .map_err(|e| format!("failed to clone browser socket: {e}"))?;

        let pending: Arc<Mutex<HashMap<u64, mpsc::Sender<Result<Value, String>>>>> =
            Arc::new(Mutex::new(HashMap::new()));
        let dialogs: Arc<Mutex<HashMap<i64, JsDialogInfo>>> =
            Arc::new(Mutex::new(HashMap::new()));
        let subscribers: Arc<Mutex<Vec<mpsc::Sender<Value>>>> =
            Arc::new(Mutex::new(Vec::new()));

        let p_clone = Arc::clone(&pending);
        let d_clone = Arc::clone(&dialogs);
        let s_clone = Arc::clone(&subscribers);

        thread::Builder::new()
            .name("browser-ext-reader".into())
            .spawn(move || {
                let mut reader = BufReader::new(reader_stream);
                while let Ok(Some(msg)) = read_frame(&mut reader) {
                    if let Some(method) = msg.get("method").and_then(Value::as_str) {
                        let has_id = msg.get("id").is_some_and(|v| !v.is_null());
                        if !has_id {
                            Self::handle_notification(method, msg.get("params"), &d_clone, &s_clone);
                        }
                        continue;
                    }
                    let Some(id) = msg.get("id").and_then(Value::as_u64) else {
                        continue;
                    };
                    let tx = p_clone.lock().ok().and_then(|mut map| map.remove(&id));
                    if let Some(tx) = tx {
                        if let Some(err) = msg.get("error") {
                            let message = err
                                .get("message")
                                .and_then(Value::as_str)
                                .unwrap_or("browser extension error")
                                .to_string();
                            let _ = tx.send(Err(message));
                        } else {
                            let res = msg.get("result").cloned().unwrap_or(Value::Null);
                            let _ = tx.send(Ok(res));
                        }
                    }
                }
                if let Ok(mut map) = p_clone.lock() {
                    for (_, tx) in map.drain() {
                        let _ = tx.send(Err("browser extension socket closed".to_string()));
                    }
                }
            })
            .map_err(|e| format!("failed to spawn browser reader thread: {e}"))?;

        Ok(Self {
            writer: Arc::new(Mutex::new(stream)),
            next_id: Arc::new(AtomicU64::new(1)),
            next_turn: Arc::new(AtomicU64::new(1)),
            session_id: gen_session_id(),
            pending,
            dialogs,
            subscribers,
            connected_path: path,
        })
    }

    pub fn socket_path(&self) -> &Path {
        &self.connected_path
    }

    pub fn session_id(&self) -> &str {
        &self.session_id
    }

    fn handle_notification(
        method: &str,
        params: Option<&Value>,
        dialogs: &Arc<Mutex<HashMap<i64, JsDialogInfo>>>,
        subscribers: &Arc<Mutex<Vec<mpsc::Sender<Value>>>>,
    ) {
        if method == "onCDPEvent"
            && let Some(p) = params
        {
            let tab_id = p
                .get("source")
                .and_then(|s| s.get("tabId"))
                .and_then(Value::as_i64);
            let cdp_method = p.get("method").and_then(Value::as_str);
            if let (Some(tab_id), Some(cdp_method)) = (tab_id, cdp_method) {
                match cdp_method {
                    "Page.javascriptDialogOpening" => {
                        let cdp_p = p.get("params");
                        let dlg_type = cdp_p
                            .and_then(|v| v.get("type"))
                            .and_then(Value::as_str)
                            .unwrap_or("alert")
                            .to_string();
                        let message = cdp_p
                            .and_then(|v| v.get("message"))
                            .and_then(Value::as_str)
                            .map(str::to_string);
                        let default_prompt = cdp_p
                            .and_then(|v| v.get("defaultPrompt"))
                            .and_then(Value::as_str)
                            .map(str::to_string);
                        if let Ok(mut guard) = dialogs.lock() {
                            guard.insert(
                                tab_id,
                                JsDialogInfo {
                                    id: format!("dialog-{tab_id}"),
                                    dialog_type: dlg_type,
                                    message,
                                    default_prompt,
                                },
                            );
                        }
                    }
                    "Page.javascriptDialogClosed" => {
                        if let Ok(mut guard) = dialogs.lock() {
                            guard.remove(&tab_id);
                        }
                    }
                    _ => {}
                }
            }
        } else if method == "onCDPDetach"
            && let Some(tab_id) = params
                .and_then(|p| p.get("source"))
                .and_then(|s| s.get("tabId"))
                .and_then(Value::as_i64)
            && let Ok(mut guard) = dialogs.lock()
        {
            guard.remove(&tab_id);
        }

        let event = json!({
            "method": method,
            "params": params.cloned().unwrap_or(Value::Null),
        });
        if let Ok(mut subs) = subscribers.lock() {
            subs.retain(|tx| tx.send(event.clone()).is_ok());
        }
    }

    pub fn active_dialog(&self, tab_id: i64) -> Option<JsDialogInfo> {
        self.dialogs
            .lock()
            .ok()
            .and_then(|guard| guard.get(&tab_id).cloned())
    }

    pub fn subscribe_events(&self) -> mpsc::Receiver<Value> {
        let (tx, rx) = mpsc::channel();
        if let Ok(mut subs) = self.subscribers.lock() {
            subs.push(tx);
        }
        rx
    }

    pub fn request(
        &self,
        method: &str,
        params: Value,
        include_session: bool,
    ) -> Result<Value, String> {
        let id = self.next_id.fetch_add(1, Ordering::Relaxed);
        let merged_params = if include_session {
            let mut map = match params {
                Value::Object(m) => m,
                Value::Null => Map::new(),
                other => {
                    let mut m = Map::new();
                    m.insert("value".into(), other);
                    m
                }
            };
            map.entry("session_id".to_string())
                .or_insert_with(|| Value::String(self.session_id.clone()));
            let turn_num = self.next_turn.fetch_add(1, Ordering::Relaxed);
            map.entry("turn_id".to_string())
                .or_insert_with(|| Value::String(format!("turn-{turn_num}")));
            Value::Object(map)
        } else {
            params
        };

        let req = json!({
            "jsonrpc": "2.0",
            "id": id,
            "method": method,
            "params": merged_params,
        });
        let frame = encode_frame(&req).map_err(|e| e.to_string())?;
        let (tx, rx) = mpsc::channel();
        self.pending
            .lock()
            .map_err(|_| "pending map poisoned".to_string())?
            .insert(id, tx);

        {
            let mut w = self
                .writer
                .lock()
                .map_err(|_| "writer lock poisoned".to_string())?;
            if let Err(err) = w.write_all(&frame).and_then(|()| w.flush()) {
                if let Ok(mut p) = self.pending.lock() {
                    p.remove(&id);
                }
                return Err(format!("failed to write browser request: {err}"));
            }
        }

        match rx.recv_timeout(DEFAULT_TIMEOUT) {
            Ok(res) => res,
            Err(_) => {
                if let Ok(mut p) = self.pending.lock() {
                    p.remove(&id);
                }
                Err(format!(
                    "browser request {method} timed out after {}ms",
                    DEFAULT_TIMEOUT.as_millis()
                ))
            }
        }
    }

    // ---- Session API wrappers ----

    pub fn ping(&self) -> Result<Value, String> {
        self.request("ping", json!({}), false)
    }

    pub fn get_info(&self) -> Result<Value, String> {
        self.request("getInfo", json!({}), false)
    }

    pub fn get_tabs(&self) -> Result<Value, String> {
        self.request("getTabs", json!({}), true)
    }

    pub fn get_user_tabs(&self, query: Option<&str>, limit: Option<u64>) -> Result<Value, String> {
        let mut p = Map::new();
        if let Some(q) = query {
            p.insert("query".into(), Value::String(q.to_string()));
        }
        if let Some(l) = limit {
            p.insert("limit".into(), json!(l));
        }
        self.request("getUserTabs", Value::Object(p), false)
    }

    pub fn create_tab(&self, preferred_window_id: Option<i64>) -> Result<Value, String> {
        let mut p = Map::new();
        if let Some(wid) = preferred_window_id {
            p.insert("preferredWindowId".into(), json!(wid));
        }
        self.request("createTab", Value::Object(p), true)
    }

    pub fn claim_user_tab(&self, tab_id: i64) -> Result<Value, String> {
        self.request("claimUserTab", json!({ "tabId": tab_id }), true)
    }

    pub fn focus_tab(&self, tab_id: i64) -> Result<Value, String> {
        self.request("focusTab", json!({ "tabId": tab_id }), false)
    }

    pub fn get_committed_tab_url(&self, tab_id: i64) -> Result<Value, String> {
        self.request("getCommittedTabUrl", json!({ "tabId": tab_id }), true)
    }

    pub fn start_network_capture(&self, tab_id: i64) -> Result<Value, String> {
        self.request("startNetworkCapture", json!({ "tabId": tab_id }), false)
    }

    pub fn stop_network_capture(&self, tab_id: i64) -> Result<Value, String> {
        self.request("stopNetworkCapture", json!({ "tabId": tab_id }), false)
    }

    pub fn search_network_requests(
        &self,
        tab_id: i64,
        mut filters: Map<String, Value>,
    ) -> Result<Value, String> {
        filters.insert("tabId".into(), json!(tab_id));
        self.request("searchNetworkRequests", Value::Object(filters), false)
    }

    pub fn get_network_request(&self, tab_id: i64, id: &str) -> Result<Value, String> {
        self.request("getNetworkRequest", json!({ "tabId": tab_id, "id": id }), false)
    }

    pub fn get_dev_logs(
        &self,
        tab_id: i64,
        filter: Option<&str>,
        levels: Option<&[String]>,
        limit: Option<u64>,
        clear: bool,
    ) -> Result<Value, String> {
        let mut cmd = Map::new();
        cmd.insert("type".into(), json!("tab_dev_logs"));
        cmd.insert("browser_id".into(), json!("default"));
        cmd.insert("tab_id".into(), json!(tab_id.to_string()));
        if let Some(f) = filter
            && !f.is_empty()
        {
            cmd.insert("filter".into(), json!(f));
        }
        if let Some(lvls) = levels
            && !lvls.is_empty()
        {
            cmd.insert("levels".into(), json!(lvls));
        }
        if let Some(l) = limit {
            cmd.insert("limit".into(), json!(l));
        }
        if clear {
            cmd.insert("clear".into(), json!(true));
        }
        self.send_command(Value::Object(cmd))
    }

    pub fn execute_cdp(
        &self,
        tab_id: i64,
        method: &str,
        command_params: Value,
    ) -> Result<Value, String> {
        self.request(
            "executeCdp",
            json!({
                "tabId": tab_id,
                "method": method,
                "commandParams": if command_params.is_null() { json!({}) } else { command_params },
            }),
            true,
        )
    }

    pub fn attach(&self, tab_id: i64) -> Result<Value, String> {
        self.request("attach", json!({ "tabId": tab_id }), true)
    }

    pub fn detach(&self, tab_id: i64) -> Result<Value, String> {
        self.request("detach", json!({ "tabId": tab_id }), true)
    }

    pub fn move_mouse(
        &self,
        tab_id: i64,
        x: f64,
        y: f64,
        wait_for_arrival: bool,
    ) -> Result<Value, String> {
        self.request(
            "moveMouse",
            json!({
                "tabId": tab_id,
                "x": x,
                "y": y,
                "waitForArrival": wait_for_arrival,
            }),
            true,
        )
    }

    pub fn mark_tab(&self, tab_id: i64, status: &str) -> Result<Value, String> {
        self.request("markTab", json!({ "tabId": tab_id, "status": status }), true)
    }

    pub fn finalize_tabs(&self, keep: &[i64]) -> Result<Value, String> {
        self.request("finalizeTabs", json!({ "keep": keep }), true)
    }

    pub fn name_session(&self, name: &str) -> Result<Value, String> {
        self.request("nameSession", json!({ "name": name }), true)
    }

    pub fn turn_ended(&self) -> Result<Value, String> {
        self.request("turnEnded", json!({}), true)
    }

    pub fn execute_unhandled_command(&self, cmd: Value) -> Result<Value, String> {
        self.request("executeUnhandledCommand", cmd, true)
    }

    /// Sends an agent command `{ type, ... }` via `method: "command"` with top-level flattened fields.
    pub fn command(&self, cmd: Value) -> Result<Value, String> {
        self.request("command", cmd, true)
    }

    // ---- Command decomposition layer ----

    pub fn send_command(&self, cmd: Value) -> Result<Value, String> {
        let cmd_type = cmd
            .get("type")
            .and_then(Value::as_str)
            .ok_or_else(|| "command missing string field 'type'".to_string())?;
        let tab_id = cmd
            .get("tab_id")
            .and_then(|v| v.as_i64().or_else(|| v.as_str()?.parse::<i64>().ok()));

        match cmd_type {
            "get_browser" | "get_default_browser" | "get_browser_for_url" | "list_browsers" => {
                let info = self.get_info()?;
                let inst_id = info
                    .get("metadata")
                    .and_then(|m| m.get("extensionInstanceId"))
                    .cloned()
                    .unwrap_or_else(|| json!("wayluse-browser"));
                let browser = json!({
                    "id": inst_id,
                    "name": info.get("name").cloned().unwrap_or_else(|| json!("wayluse Browser Bridge")),
                    "family": info.get("family").cloned().unwrap_or_else(|| json!("chromium")),
                    "type": "extension",
                    "metadata": { "extensionInstanceId": inst_id },
                    "capabilities": info.get("capabilities").cloned().unwrap_or_else(|| json!({})),
                });
                if cmd_type == "list_browsers" {
                    Ok(Value::Array(vec![browser]))
                } else {
                    Ok(browser)
                }
            }
            "create_tab" => {
                let tab = self.create_tab(None)?;
                let id = tab
                    .get("id")
                    .and_then(Value::as_i64)
                    .ok_or_else(|| "createTab returned no id".to_string())?;
                Ok(json!({ "id": id.to_string() }))
            }
            "close_tab" => {
                let tid = tab_id.ok_or_else(|| "close_tab requires tab_id".to_string())?;
                if self.execute_cdp(tid, "Page.close", json!({})).is_err() {
                    let _ = self.execute_cdp(
                        tid,
                        "Runtime.evaluate",
                        json!({ "expression": "window.close()" }),
                    )?;
                }
                Ok(json!({}))
            }
            "get_tab" => {
                let tid = tab_id.ok_or_else(|| "get_tab requires tab_id".to_string())?;
                let tabs = self.get_tabs()?;
                let found = tabs
                    .as_array()
                    .and_then(|arr| arr.iter().find(|t| t.get("id").and_then(Value::as_i64) == Some(tid)))
                    .cloned();
                Ok(json!({
                    "id": tid.to_string(),
                    "title": found.as_ref().and_then(|t| t.get("title")).cloned().unwrap_or(Value::Null),
                    "url": found.as_ref().and_then(|t| t.get("url")).cloned().unwrap_or(Value::Null),
                }))
            }
            "list_tabs" => {
                let tabs = self.get_tabs()?;
                let mapped: Vec<Value> = tabs
                    .as_array()
                    .map(|arr| {
                        arr.iter()
                            .map(|t| {
                                let id = t
                                    .get("id")
                                    .and_then(Value::as_i64)
                                    .map(|n| n.to_string())
                                    .unwrap_or_default();
                                json!({
                                    "id": id,
                                    "providerTabId": t.get("providerTabId").cloned().unwrap_or(Value::Null),
                                    "url": t.get("url").cloned().unwrap_or(Value::Null),
                                    "title": t.get("title").cloned().unwrap_or(Value::Null),
                                })
                            })
                            .collect()
                    })
                    .unwrap_or_default();
                Ok(json!({ "tabs": mapped }))
            }
            "navigate_tab_url" => {
                let tid = tab_id.ok_or_else(|| "navigate_tab_url requires tab_id".to_string())?;
                let url = cmd
                    .get("url")
                    .and_then(Value::as_str)
                    .ok_or_else(|| "navigate_tab_url requires url".to_string())?;
                self.execute_cdp(tid, "Page.navigate", json!({ "url": url }))?;
                Ok(json!({}))
            }
            "navigate_tab_back" | "navigate_tab_forward" => {
                let tid = tab_id.ok_or_else(|| format!("{cmd_type} requires tab_id"))?;
                let history = self.execute_cdp(tid, "Page.getNavigationHistory", json!({}))?;
                let idx = history
                    .get("currentIndex")
                    .and_then(Value::as_i64)
                    .unwrap_or(0);
                let delta = if cmd_type == "navigate_tab_back" { -1 } else { 1 };
                let target = idx + delta;
                if let Some(entries) = history.get("entries").and_then(Value::as_array)
                    && target >= 0
                    && let Some(entry) = entries.get(target as usize)
                    && let Some(entry_id) = entry.get("id").and_then(Value::as_i64)
                {
                    self.execute_cdp(tid, "Page.navigateToHistoryEntry", json!({ "entryId": entry_id }))?;
                }
                Ok(json!({}))
            }
            "navigate_tab_reload" => {
                let tid = tab_id.ok_or_else(|| "navigate_tab_reload requires tab_id".to_string())?;
                self.execute_cdp(tid, "Page.reload", json!({}))?;
                Ok(json!({}))
            }
            "cua_click" | "cua_double_click" => {
                let tid = tab_id.ok_or_else(|| format!("{cmd_type} requires tab_id"))?;
                let x = cmd.get("x").and_then(Value::as_f64).unwrap_or(0.0);
                let y = cmd.get("y").and_then(Value::as_f64).unwrap_or(0.0);
                let _ = self.move_mouse(tid, x, y, false);
                let button = match cmd.get("button").and_then(Value::as_u64) {
                    Some(2) => "right",
                    Some(1) => "middle",
                    _ => match cmd.get("button").and_then(Value::as_str) {
                        Some("right") => "right",
                        Some("middle") => "middle",
                        _ => "left",
                    },
                };
                let count = if cmd_type == "cua_double_click" { 2 } else { 1 };
                self.execute_cdp(
                    tid,
                    "Input.dispatchMouseEvent",
                    json!({ "type": "mouseMoved", "x": x, "y": y }),
                )?;
                for i in 1..=count {
                    self.execute_cdp(
                        tid,
                        "Input.dispatchMouseEvent",
                        json!({
                            "type": "mousePressed",
                            "x": x,
                            "y": y,
                            "button": button,
                            "clickCount": i,
                        }),
                    )?;
                    self.execute_cdp(
                        tid,
                        "Input.dispatchMouseEvent",
                        json!({
                            "type": "mouseReleased",
                            "x": x,
                            "y": y,
                            "button": button,
                            "clickCount": i,
                        }),
                    )?;
                }
                Ok(json!({}))
            }
            "cua_move" => {
                let tid = tab_id.ok_or_else(|| "cua_move requires tab_id".to_string())?;
                let x = cmd.get("x").and_then(Value::as_f64).unwrap_or(0.0);
                let y = cmd.get("y").and_then(Value::as_f64).unwrap_or(0.0);
                let _ = self.move_mouse(tid, x, y, false);
                self.execute_cdp(
                    tid,
                    "Input.dispatchMouseEvent",
                    json!({ "type": "mouseMoved", "x": x, "y": y }),
                )?;
                Ok(json!({}))
            }
            "cua_drag" => {
                let tid = tab_id.ok_or_else(|| "cua_drag requires tab_id".to_string())?;
                let path = cmd
                    .get("path")
                    .and_then(Value::as_array)
                    .ok_or_else(|| "cua_drag requires non-empty path".to_string())?;
                let Some(first) = path.first() else {
                    return Err("cua_drag requires non-empty path".to_string());
                };
                let fx = first.get("x").and_then(Value::as_f64).unwrap_or(0.0);
                let fy = first.get("y").and_then(Value::as_f64).unwrap_or(0.0);
                let _ = self.move_mouse(tid, fx, fy, false);
                self.execute_cdp(
                    tid,
                    "Input.dispatchMouseEvent",
                    json!({ "type": "mousePressed", "x": fx, "y": fy, "button": "left", "clickCount": 1 }),
                )?;
                let mut lx = fx;
                let mut ly = fy;
                for pt in path.iter().skip(1) {
                    lx = pt.get("x").and_then(Value::as_f64).unwrap_or(lx);
                    ly = pt.get("y").and_then(Value::as_f64).unwrap_or(ly);
                    self.execute_cdp(
                        tid,
                        "Input.dispatchMouseEvent",
                        json!({ "type": "mouseMoved", "x": lx, "y": ly, "button": "left" }),
                    )?;
                }
                let _ = self.move_mouse(tid, lx, ly, false);
                self.execute_cdp(
                    tid,
                    "Input.dispatchMouseEvent",
                    json!({ "type": "mouseReleased", "x": lx, "y": ly, "button": "left", "clickCount": 1 }),
                )?;
                Ok(json!({}))
            }
            "cua_scroll" => {
                let tid = tab_id.ok_or_else(|| "cua_scroll requires tab_id".to_string())?;
                let x = cmd.get("x").and_then(Value::as_f64).unwrap_or(0.0);
                let y = cmd.get("y").and_then(Value::as_f64).unwrap_or(0.0);
                let dx = cmd.get("scroll_x").and_then(Value::as_f64).unwrap_or(0.0);
                let dy = cmd.get("scroll_y").and_then(Value::as_f64).unwrap_or(0.0);
                self.execute_cdp(
                    tid,
                    "Input.dispatchMouseEvent",
                    json!({ "type": "mouseWheel", "x": x, "y": y, "deltaX": dx, "deltaY": dy }),
                )?;
                Ok(json!({}))
            }
            "cua_type" => {
                let tid = tab_id.ok_or_else(|| "cua_type requires tab_id".to_string())?;
                let text = cmd.get("text").and_then(Value::as_str).unwrap_or("");
                self.execute_cdp(tid, "Input.insertText", json!({ "text": text }))?;
                Ok(json!({}))
            }
            "cua_keypress" => {
                let tid = tab_id.ok_or_else(|| "cua_keypress requires tab_id".to_string())?;
                let keys = cmd
                    .get("keys")
                    .and_then(Value::as_array)
                    .map(|arr| {
                        arr.iter()
                            .filter_map(Value::as_str)
                            .collect::<Vec<_>>()
                    })
                    .unwrap_or_default();
                let key = keys.last().copied().unwrap_or("");
                let mods = key_modifiers(&keys[..keys.len().saturating_sub(1)]);
                let ev = key_event_for(key, mods);
                let mut down = ev.clone();
                if let Some(obj) = down.as_object_mut() {
                    obj.insert("type".into(), json!("keyDown"));
                }
                let mut up = ev;
                if let Some(obj) = up.as_object_mut() {
                    obj.insert("type".into(), json!("keyUp"));
                }
                self.execute_cdp(tid, "Input.dispatchKeyEvent", down)?;
                self.execute_cdp(tid, "Input.dispatchKeyEvent", up)?;
                Ok(json!({}))
            }
            "playwright_evaluate" => {
                let tid = tab_id.ok_or_else(|| "playwright_evaluate requires tab_id".to_string())?;
                let script = cmd.get("script").and_then(Value::as_str).unwrap_or("");
                let res = self.execute_cdp(
                    tid,
                    "Runtime.evaluate",
                    json!({ "expression": script, "awaitPromise": true, "returnByValue": true }),
                )?;
                let value = res
                    .get("result")
                    .and_then(|r| r.get("value"))
                    .cloned()
                    .unwrap_or(Value::Null);
                Ok(json!({ "value": value }))
            }
            "tab_cdp_call" => {
                let tid = tab_id.ok_or_else(|| "tab_cdp_call requires tab_id".to_string())?;
                let method = cmd
                    .get("method")
                    .and_then(Value::as_str)
                    .ok_or_else(|| "tab_cdp_call requires method".to_string())?;
                let params = cmd.get("params").cloned().unwrap_or_else(|| json!({}));
                self.execute_cdp(tid, method, params)
            }
            "browser_visibility_get"
            | "browser_visibility_set"
            | "browser_viewport_set"
            | "browser_viewport_reset"
            | "browser_management_call"
            | "browser_management_get_audit_trail" => self.execute_unhandled_command(cmd),
            _ => self.command(cmd),
        }
    }
}

fn key_modifiers(keys: &[&str]) -> u32 {
    let mut bits = 0u32;
    for k in keys {
        match k.to_ascii_lowercase().as_str() {
            "alt" | "option" => bits |= 1,
            "ctrl" | "control" => bits |= 2,
            "cmd" | "command" | "meta" | "win" | "super" => bits |= 4,
            "shift" => bits |= 8,
            "controlormeta" => {
                bits |= if cfg!(target_os = "macos") { 4 } else { 2 };
            }
            _ => {}
        }
    }
    bits
}

fn key_event_for(key: &str, modifiers: u32) -> Value {
    let lower = key.to_ascii_lowercase();
    let known = match lower.as_str() {
        "enter" => Some(("Enter", "Enter", 13)),
        "tab" => Some(("Tab", "Tab", 9)),
        "escape" => Some(("Escape", "Escape", 27)),
        "backspace" => Some(("Backspace", "Backspace", 8)),
        "delete" => Some(("Delete", "Delete", 46)),
        "arrowup" => Some(("ArrowUp", "ArrowUp", 38)),
        "arrowdown" => Some(("ArrowDown", "ArrowDown", 40)),
        "arrowleft" => Some(("ArrowLeft", "ArrowLeft", 37)),
        "arrowright" => Some(("ArrowRight", "ArrowRight", 39)),
        "home" => Some(("Home", "Home", 36)),
        "end" => Some(("End", "End", 35)),
        "pageup" => Some(("PageUp", "PageUp", 33)),
        "pagedown" => Some(("PageDown", "PageDown", 34)),
        "space" => Some(("Space", " ", 32)),
        _ => None,
    };
    if let Some((code, key_str, vk)) = known {
        let mut obj = json!({
            "code": code,
            "key": key_str,
            "windowsVirtualKeyCode": vk,
            "modifiers": modifiers,
        });
        if key_str.len() == 1
            && let Some(m) = obj.as_object_mut()
        {
            m.insert("text".into(), json!(key_str));
            m.insert("unmodifiedText".into(), json!(key_str));
        }
        return obj;
    }
    if key.chars().count() == 1 {
        let upper = key.to_ascii_uppercase();
        let vk = upper.chars().next().map(|c| c as u32).unwrap_or(0);
        return json!({
            "code": format!("Key{upper}"),
            "key": key,
            "windowsVirtualKeyCode": vk,
            "text": key,
            "unmodifiedText": key,
            "modifiers": modifiers,
        });
    }
    json!({
        "code": key,
        "key": key,
        "windowsVirtualKeyCode": 0,
        "modifiers": modifiers,
    })
}
