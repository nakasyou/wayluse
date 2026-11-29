use crate::atspi_ffi::{AtspiBridge, parse_atspi_native_id};
use crate::wayland_ffi::{
    forward_wayland_rpc, send_wayland_ctl_line, set_wayland_stop_notify_fd,
    spawn_wayland_thread_with_exit, wayland_stopped,
};
use browser_extension_client::ax::{
    AxError, AxErrorCode, JsDialogInfo, ResolvedTarget, SnapshotEnvelope, SnapshotOptions,
    SnapshotStore, SurfaceInfo, UnifiedAxNode, assign_snapshot_refs, build_js_dialog_modal,
    build_unified_tree_from_cdp, format_snapshot_envelope, is_web_container_role,
    next_snapshot_id, parse_ref, transform_tree,
};
use browser_extension_client::client::BrowserExtensionClient;
use browser_extension_client::framing::{MAX_FRAME_BYTES, encode_frame};
use browser_extension_client::host::default_socket_path as default_browser_socket_path;
use serde_json::{Value, json};
use std::collections::{HashMap, HashSet};
use std::env;
use std::fs;
use std::io::{self, BufReader, Read, Write};
use std::net::{Ipv4Addr, Shutdown, TcpListener};
use std::num::NonZeroU16;
use std::os::unix::io::AsRawFd;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, mpsc};
use std::thread;
use std::time::{Duration, Instant};

const LEGACY_API_VERSION: &str = "WayluseComputerUseIPC-1";
const DAEMON_VERSION: &str = "wayluse-daemon-1";

pub fn default_daemon_socket_path(name: Option<&str>) -> PathBuf {
    if let Some(p) = env::var_os("WAYLUSE_SOCK").filter(|v| !v.is_empty()) {
        return PathBuf::from(p);
    }
    if let Some(p) = env::var_os("WAYCTL_SOCK").filter(|v| !v.is_empty()) {
        return PathBuf::from(p);
    }
    let dir = env::var_os("XDG_RUNTIME_DIR")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/tmp"));
    let sock_name = name.filter(|s| !s.is_empty()).unwrap_or("wayluse");
    if sock_name.starts_with('/') {
        PathBuf::from(sock_name)
    } else {
        dir.join(format!("{sock_name}.ctl"))
    }
}

#[derive(Debug, Clone)]
pub struct DaemonConfig {
    pub socket_path: PathBuf,
    pub name: String,
    pub browser_socket_path: PathBuf,
    pub atspi_bus_address: Option<String>,
    pub no_atspi: bool,
    pub no_wayland: bool,
    pub wayland_args: Vec<String>,
}

impl Default for DaemonConfig {
    fn default() -> Self {
        Self {
            socket_path: default_daemon_socket_path(None),
            name: "wayluse".to_string(),
            browser_socket_path: default_browser_socket_path(),
            atspi_bus_address: None,
            no_atspi: false,
            no_wayland: false,
            wayland_args: Vec::new(),
        }
    }
}

#[derive(Debug, Clone)]
struct WaylandWindowEntry {
    id: i64,
    sel: String,
    app: String,
    title: String,
    pid: u32,
    geom_x: i32,
    geom_y: i32,
    geom_w: i32,
    geom_h: i32,
}

fn parse_wayland_list(output: &str) -> Vec<WaylandWindowEntry> {
    let mut out = Vec::new();
    for line in output.lines() {
        if line == "end" || line.is_empty() || line.starts_with(' ') || line.starts_with('\t') {
            continue;
        }
        let Some(app_idx) = line.find(" app_id=\"") else {
            continue;
        };
        let rest = &line[app_idx + " app_id=\"".len()..];
        let Some(title_idx) = rest.find("\" title=\"") else {
            continue;
        };
        let app = rest[..title_idx].to_string();
        let mut title = rest[title_idx + "\" title=\"".len()..].to_string();
        if title.ends_with('"') {
            title.pop();
        }
        let mut conn = 0i64;
        let mut surface = 0i64;
        let mut pid = 0u32;
        let mut geom_x = 0i32;
        let mut geom_y = 0i32;
        let mut geom_w = 0i32;
        let mut geom_h = 0i32;
        for pair in line[..app_idx].split(' ') {
            if let Some((k, v)) = pair.split_once('=') {
                match k {
                    "conn" => conn = v.parse().unwrap_or(0),
                    "surface" => surface = v.parse().unwrap_or(0),
                    "pid" => pid = v.parse().unwrap_or(0),
                    "geom" => {
                        let nums: Vec<i32> = v.split(',').filter_map(|p| p.parse().ok()).collect();
                        if nums.len() == 4 {
                            geom_x = nums[0];
                            geom_y = nums[1];
                            geom_w = nums[2];
                            geom_h = nums[3];
                        }
                    }
                    _ => {}
                }
            }
        }
        if conn <= 0 {
            continue;
        }
        let id = conn * 1_000_000 + surface;
        let sel = if surface > 0 {
            format!("{conn}:{surface}")
        } else {
            format!("{conn}")
        };
        out.push(WaylandWindowEntry {
            id,
            sel,
            app,
            title,
            pid,
            geom_x,
            geom_y,
            geom_w,
            geom_h,
        });
    }
    out
}

pub struct DaemonState {
    internal_wayland_sock: Option<PathBuf>,
    browser_socket_path: PathBuf,
    browser: Mutex<Option<BrowserExtensionClient>>,
    atspi: AtspiBridge,
    store: Mutex<SnapshotStore>,
    next_sub_id: AtomicU64,
    subscribers: Arc<Mutex<HashMap<u64, mpsc::Sender<Value>>>>,
    config: DaemonConfig,
}

impl DaemonState {
    fn new(config: DaemonConfig, internal_wayland_sock: Option<PathBuf>) -> Arc<Self> {
        let atspi = AtspiBridge::new(config.atspi_bus_address.clone(), config.no_atspi);
        Arc::new(Self {
            internal_wayland_sock,
            browser_socket_path: config.browser_socket_path.clone(),
            browser: Mutex::new(None),
            atspi,
            store: Mutex::new(SnapshotStore::default()),
            next_sub_id: AtomicU64::new(1),
            subscribers: Arc::new(Mutex::new(HashMap::new())),
            config,
        })
    }

    pub(crate) fn handle_mcp(self: &Arc<Self>, message: &[u8]) -> Option<Value> {
        wayluse_mcp::handle(message, env!("CARGO_PKG_VERSION"), |call| {
            let request = match call {
                wayluse_mcp::Call::Status => return Ok(json!({
                    "version": DAEMON_VERSION,
                    "waylandAvailable": self.internal_wayland_sock.is_some(),
                })),
                wayluse_mcp::Call::Native(line) => json!({
                    "id": 1, "method": "wayluse/command", "params": {"line": line}
                }),
                wayluse_mcp::Call::Rpc { method, params } => json!({
                    "id": 1, "method": method, "params": params
                }),
            };
            let reply = self.dispatch_request(&request);
            if let Some(error) = reply.get("error") {
                return Err(error["message"].as_str().unwrap_or("Daemon operation failed").to_owned());
            }
            Ok(reply["result"].clone())
        })
    }

    fn ensure_browser(self: &Arc<Self>) -> Result<BrowserExtensionClient, AxError> {
        let mut guard = self
            .browser
            .lock()
            .map_err(|_| AxError::new(AxErrorCode::BackgroundUnavailable, "browser lock poisoned"))?;
        if let Some(ref client) = *guard {
            return Ok(client.clone());
        }
        let client =
            BrowserExtensionClient::connect(Some(&self.browser_socket_path)).map_err(|e| {
                AxError::new(
                    AxErrorCode::BackgroundUnavailable,
                    format!("browser extension host unavailable: {e}"),
                )
            })?;
        let rx = client.subscribe_events();
        let subs = Arc::clone(&self.subscribers);
        let state_weak = Arc::downgrade(self);
        thread::Builder::new()
            .name("daemon-browser-events".into())
            .spawn(move || {
                while let Ok(ev) = rx.recv() {
                    let notif = json!({
                        "jsonrpc": "2.0",
                        "method": "browser/event",
                        "params": ev,
                    });
                    if let Ok(mut map) = subs.lock() {
                        map.retain(|_, tx| tx.send(notif.clone()).is_ok());
                    }
                }
                if let Some(st) = state_weak.upgrade()
                    && let Ok(mut g) = st.browser.lock()
                {
                    *g = None;
                }
            })
            .ok();

        *guard = Some(client.clone());
        Ok(client)
    }

    fn reset_browser(&self) {
        if let Ok(mut g) = self.browser.lock() {
            *g = None;
        }
    }

    fn call_browser<F>(self: &Arc<Self>, f: F) -> Result<Value, AxError>
    where
        F: Fn(&BrowserExtensionClient) -> Result<Value, String>,
    {
        let client = self.ensure_browser()?;
        match f(&client) {
            Ok(v) => Ok(v),
            Err(err) if err.contains("socket closed") || err.contains("Broken pipe") => {
                self.reset_browser();
                let client2 = self.ensure_browser()?;
                f(&client2)
                    .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))
            }
            Err(err) => Err(AxError::new(AxErrorCode::NotActionable, err)),
        }
    }

    fn list_wayland_windows(&self) -> Result<Vec<WaylandWindowEntry>, AxError> {
        let Some(ref sock) = self.internal_wayland_sock else {
            return Ok(Vec::new());
        };
        let out = send_wayland_ctl_line(sock, "list")
            .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))?;
        if let Some(err) = out.strip_prefix("err ") {
            return Err(AxError::new(
                AxErrorCode::BackgroundUnavailable,
                err.trim().to_string(),
            ));
        }
        Ok(parse_wayland_list(&out))
    }

    fn resolve_wayland_window(&self, selector: &str) -> Result<WaylandWindowEntry, AxError> {
        let wins = self.list_wayland_windows()?;
        let clean = selector.strip_prefix("win:").unwrap_or(selector);
        wins.into_iter()
            .find(|w| {
                w.id.to_string() == clean
                    || w.sel == clean
                    || w.app.eq_ignore_ascii_case(clean)
                    || w.title.to_ascii_lowercase().contains(&clean.to_ascii_lowercase())
            })
            .ok_or_else(|| {
                AxError::new(
                    AxErrorCode::SurfaceNotFound,
                    format!("Desktop window {selector} not found"),
                )
            })
    }

    fn infer_surface_from_params(&self, params: &Value) -> Result<String, AxError> {
        if let Some(t) = params.get("surface").and_then(Value::as_str) {
            return Ok(t.to_string());
        }
        if let Some(t) = params.get("targetSurface").and_then(Value::as_str) {
            return Ok(t.to_string());
        }
        for key in ["target", "from", "root"] {
            if let Some(s) = params.get(key).and_then(Value::as_str)
                && s.starts_with('@')
                && let Some(parsed) = parse_ref(s)
                && let Some(ref sid) = parsed.snapshot_id
            {
                let store = self
                    .store
                    .lock()
                    .map_err(|_| AxError::new(AxErrorCode::BackgroundUnavailable, "store poisoned"))?;
                if let Some(surf) = store.surface_for_snapshot(sid) {
                    return Ok(surf.to_string());
                }
                return Err(AxError::new(
                    AxErrorCode::StaleRef,
                    format!("Unknown snapshot {sid}"),
                ));
            }
        }
        Err(AxError::new(
            AxErrorCode::InvalidArgs,
            "Missing surface: pass 'surface' (win:... or tab:...) or use @<snap>:<id>",
        ))
    }

    fn get_tab_epoch_and_meta(
        self: &Arc<Self>,
        tab_id: i64,
    ) -> Result<(String, String, String), AxError> {
        let tab = self.call_browser(|c| {
            c.send_command(json!({
                "type": "get_tab",
                "browser_id": "default",
                "tab_id": tab_id.to_string(),
            }))
        })?;
        let url = tab
            .get("url")
            .and_then(Value::as_str)
            .unwrap_or("")
            .to_string();
        let title = tab
            .get("title")
            .and_then(Value::as_str)
            .unwrap_or("")
            .to_string();
        let mut epoch = format!("tab-{tab_id}");
        if let Ok(ft) = self.call_browser(|c| {
            c.execute_cdp(tab_id, "Page.getFrameTree", json!({}))
        }) && let Some(frame) = ft.get("frameTree").and_then(|t| t.get("frame"))
        {
            let fid = frame.get("id").and_then(Value::as_str).unwrap_or("");
            let lid = frame.get("loaderId").and_then(Value::as_str).unwrap_or("");
            if !fid.is_empty() || !lid.is_empty() {
                epoch = format!("{fid}:{lid}");
            }
        }
        Ok((epoch, url, title))
    }

    fn get_tab_active_dialog(self: &Arc<Self>, tab_id: i64) -> Option<JsDialogInfo> {
        if let Ok(client) = self.ensure_browser()
            && let Some(dlg) = client.active_dialog(tab_id)
        {
            return Some(dlg);
        }
        if let Ok(res) = self.call_browser(|c| {
            c.send_command(json!({
                "type": "tab_get_js_dialog",
                "browser_id": "default",
                "tab_id": tab_id.to_string(),
            }))
        }) && let Some(d) = res.get("dialog").filter(|v| !v.is_null())
        {
            return Some(JsDialogInfo {
                id: d
                    .get("id")
                    .and_then(Value::as_str)
                    .unwrap_or("dialog")
                    .to_string(),
                dialog_type: d
                    .get("type")
                    .and_then(Value::as_str)
                    .unwrap_or("alert")
                    .to_string(),
                message: d.get("message").and_then(Value::as_str).map(str::to_string),
                default_prompt: d
                    .get("defaultPrompt")
                    .or_else(|| d.get("default_prompt"))
                    .and_then(Value::as_str)
                    .map(str::to_string),
            });
        }
        None
    }

    fn wait_for_tab_quiet(self: &Arc<Self>, tab_id: i64, timeout: Duration) -> bool {
        let start = Instant::now();
        let mut last_count: Option<usize> = None;
        let mut stable = 0u32;
        while start.elapsed() < timeout {
            if self.get_tab_active_dialog(tab_id).is_some() {
                return true;
            }
            let Ok(res) = self.call_browser(|c| {
                c.execute_cdp(tab_id, "Accessibility.getFullAXTree", json!({ "depth": 3 }))
            }) else {
                return false;
            };
            let count = res
                .get("nodes")
                .and_then(Value::as_array)
                .map(|a| a.len())
                .unwrap_or(0);
            if last_count == Some(count) {
                stable += 1;
                if stable >= 2 {
                    return true;
                }
            } else {
                last_count = Some(count);
                stable = 0;
            }
            thread::sleep(Duration::from_millis(60));
        }
        false
    }

    fn collect_browser_tabs(self: &Arc<Self>) -> Vec<(i64, String, Option<String>, bool)> {
        let mut out = Vec::new();
        let mut seen = HashSet::new();
        if let Ok(tabs) = self.call_browser(|c| c.get_tabs())
            && let Some(arr) = tabs.as_array()
        {
            for t in arr {
                if let Some(id) = t.get("id").and_then(Value::as_i64)
                    && seen.insert(id)
                {
                    let title = t.get("title").and_then(Value::as_str).unwrap_or("").to_string();
                    let url = t.get("url").and_then(Value::as_str).map(str::to_string);
                    let active = t.get("active").and_then(Value::as_bool).unwrap_or(false);
                    out.push((id, title, url, active));
                }
            }
        }
        if let Ok(tabs) = self.call_browser(|c| c.get_user_tabs(None, None))
            && let Some(arr) = tabs.as_array()
        {
            for t in arr {
                if let Some(id) = t.get("id").and_then(Value::as_i64)
                    && seen.insert(id)
                {
                    let title = t.get("title").and_then(Value::as_str).unwrap_or("").to_string();
                    let url = t.get("url").and_then(Value::as_str).map(str::to_string);
                    let active = t.get("active").and_then(Value::as_bool).unwrap_or(false);
                    out.push((id, title, url, active));
                }
            }
        }
        out
    }

    fn is_chromium_family(win_app: &str, win_title: &str) -> bool {
        let a = win_app.to_ascii_lowercase();
        let t = win_title.to_ascii_lowercase();
        ["chrome", "chromium", "brave", "edge", "vivaldi", "opera", "electron", "code", "codex", "t3code"]
            .iter()
            .any(|k| a.contains(k) || t.contains(k))
    }

    fn match_tab_for_window<'a>(
        win_app: &str,
        win_title: &str,
        node_name: Option<&str>,
        tabs: &'a [(i64, String, Option<String>, bool)],
    ) -> Option<&'a (i64, String, Option<String>, bool)> {
        let is_browser = Self::is_chromium_family(win_app, win_title);
        let wt_low = win_title.to_ascii_lowercase();
        let nn_low = node_name.unwrap_or("").to_ascii_lowercase();
        let mut best: Option<(i32, &'a (i64, String, Option<String>, bool))> = None;

        for tab in tabs {
            let mut score = 0i32;
            let tt_low = tab.1.to_ascii_lowercase();
            if !nn_low.is_empty() && !tt_low.is_empty() {
                if nn_low == tt_low {
                    score += 1000;
                } else if nn_low.contains(&tt_low) || tt_low.contains(&nn_low) {
                    score += 450;
                }
            }
            if !wt_low.is_empty() && !tt_low.is_empty() {
                if wt_low == tt_low {
                    score += 900;
                } else if wt_low.starts_with(&tt_low) {
                    score += 700;
                } else if wt_low.contains(&tt_low) || tt_low.contains(&wt_low) {
                    score += 350;
                }
            }
            if is_browser && tab.3 {
                score += 60;
            }
            if is_browser && tabs.len() == 1 && score == 0 {
                score += 40;
            }
            if score > 0 && best.as_ref().is_none_or(|(bs, _)| score > *bs) {
                best = Some((score, tab));
            }
        }
        best.map(|(_, t)| t)
    }

    fn fetch_cdp_ax_for_tab(self: &Arc<Self>, tab_id: i64) -> Result<(UnifiedAxNode, Option<JsDialogInfo>, u32, u32), AxError> {
        let dialog = self.get_tab_active_dialog(tab_id);
        let tree_res = match self.call_browser(|c| {
            c.execute_cdp(tab_id, "Accessibility.getFullAXTree", json!({}))
        }) {
            Ok(v) => v,
            Err(_) => {
                let _ = self.call_browser(|c| c.execute_cdp(tab_id, "Accessibility.enable", json!({})));
                self.call_browser(|c| {
                    c.execute_cdp(tab_id, "Accessibility.getFullAXTree", json!({}))
                })?
            }
        };
        let nodes = tree_res
            .get("nodes")
            .and_then(Value::as_array)
            .cloned()
            .unwrap_or_default();

        let (vw, vh) = if let Ok(metrics) =
            self.call_browser(|c| c.execute_cdp(tab_id, "Page.getLayoutMetrics", json!({})))
        {
            let vp = metrics.get("cssLayoutViewport");
            (
                vp.and_then(|v| v.get("clientWidth"))
                    .and_then(Value::as_u64)
                    .unwrap_or(1280) as u32,
                vp.and_then(|v| v.get("clientHeight"))
                    .and_then(Value::as_u64)
                    .unwrap_or(800) as u32,
            )
        } else {
            (1280, 800)
        };

        Ok((build_unified_tree_from_cdp(&nodes), dialog, vw, vh))
    }

    fn tag_grafted_cdp_nodes(node: &mut UnifiedAxNode, tab_id: i64) {
        let bid = node.backend_dom_node_id.unwrap_or(0);
        node.native_id = Some(format!("cdp-tab:{tab_id}:{bid}"));
        for child in &mut node.children {
            Self::tag_grafted_cdp_nodes(child, tab_id);
        }
    }

    fn graft_browser_subsurfaces(
        self: &Arc<Self>,
        node: &mut UnifiedAxNode,
        win_app: &str,
        win_title: &str,
        tabs: &[(i64, String, Option<String>, bool)],
        deep: bool,
        dialogs_out: &mut Vec<JsDialogInfo>,
    ) {
        if is_web_container_role(&node.role) {
            if let Some(tab) = Self::match_tab_for_window(win_app, win_title, node.name.as_deref(), tabs) {
                let tab_id = tab.0;
                node.subsurface = Some(format!("tab:{tab_id}"));
                if deep {
                    if let Ok((mut cdp_root, maybe_dlg, _, _)) = self.fetch_cdp_ax_for_tab(tab_id) {
                        Self::tag_grafted_cdp_nodes(&mut cdp_root, tab_id);
                        if node.name.is_none() && cdp_root.name.is_some() {
                            node.name = cdp_root.name.clone();
                        }
                        if cdp_root.role == "document" && !cdp_root.children.is_empty() {
                            node.children = cdp_root.children;
                        } else if cdp_root.backend_dom_node_id.is_some() || !cdp_root.children.is_empty() {
                            node.children = vec![cdp_root];
                        }
                        if let Some(d) = maybe_dlg {
                            dialogs_out.push(d);
                        }
                    }
                    return;
                }
            }
        }
        for child in &mut node.children {
            self.graft_browser_subsurfaces(child, win_app, win_title, tabs, deep, dialogs_out);
        }
    }

    fn ax_surfaces(self: &Arc<Self>) -> Result<Value, AxError> {
        let mut list = Vec::new();
        let tabs = self.collect_browser_tabs();
        let (atspi_ok, _) = self.atspi.backend_status();
        for w in self.list_wayland_windows()? {
            let mut item = json!({
                "id": format!("win:{}", w.id),
                "kind": "window",
                "title": w.title,
                "app": w.app,
                "pid": w.pid,
                "backend": if atspi_ok { "at_spi" } else { "wayluse" },
            });
            if let Some(tab) = Self::match_tab_for_window(&w.app, &w.title, None, &tabs)
                && let Some(m) = item.as_object_mut()
            {
                m.insert("subsurfaces".into(), json!([format!("tab:{}", tab.0)]));
            }
            list.push(item);
        }
        for (id, title, url, _) in tabs {
            list.push(json!({
                "id": format!("tab:{id}"),
                "kind": "tab",
                "title": title,
                "url": url,
                "backend": "browser-extension",
            }));
        }
        Ok(json!({ "ok": true, "surfaces": list }))
    }

    fn resolve_desktop_surface(
        &self,
        surface_str: &str,
    ) -> Result<(Option<WaylandWindowEntry>, String, u32, String, String, (i32, i32), u32, u32), AxError> {
        if let Ok(win) = self.resolve_wayland_window(surface_str) {
            let canonical_id = format!("win:{}", win.id);
            let vw = if win.geom_w > 0 { win.geom_w as u32 } else { 1280 };
            let vh = if win.geom_h > 0 { win.geom_h as u32 } else { 800 };
            let offset = (win.geom_x, win.geom_y);
            let app = win.app.clone();
            let title = win.title.clone();
            let pid = win.pid;
            return Ok((Some(win), canonical_id, pid, app, title, offset, vw, vh));
        }
        if self.internal_wayland_sock.is_none() {
            let clean = surface_str.strip_prefix("win:").unwrap_or(surface_str);
            let canonical_id = if surface_str.starts_with("win:") {
                surface_str.to_string()
            } else {
                format!("win:{clean}")
            };
            let pid = clean.parse::<u32>().unwrap_or(0);
            let selector = if pid == 0 { clean.to_string() } else { String::new() };
            return Ok((None, canonical_id, pid, selector.clone(), selector, (0, 0), 1280, 800));
        }
        Err(AxError::new(
            AxErrorCode::SurfaceNotFound,
            format!("Desktop window {surface_str} not found"),
        ))
    }

    fn ax_snapshot(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let surface_str = self.infer_surface_from_params(params)?;
        let opts = SnapshotOptions::from_json(params);

        if let Some(tab_str) = surface_str.strip_prefix("tab:") {
            let tab_id: i64 = tab_str.parse().map_err(|_| {
                AxError::new(
                    AxErrorCode::InvalidArgs,
                    format!("Invalid tab surface id: {surface_str}"),
                )
            })?;
            let (epoch, url, title) = self.get_tab_epoch_and_meta(tab_id)?;
            let (raw_tree, dialog, vw, vh) = self.fetch_cdp_ax_for_tab(tab_id)?;

            let snap_id = next_snapshot_id();
            let mut counter = 1;
            let with_refs = assign_snapshot_refs(&raw_tree, &snap_id, &mut counter);
            let modals = dialog
                .as_ref()
                .map(|d| vec![build_js_dialog_modal(d, &snap_id)])
                .unwrap_or_default();

            let mut store = self
                .store
                .lock()
                .map_err(|_| AxError::new(AxErrorCode::BackgroundUnavailable, "store poisoned"))?;
            let prev = store.latest_for_surface(&surface_str).cloned();
            let transformed =
                transform_tree(&with_refs, &opts, prev.as_ref().map(|p| &p.tree))?;

            let surface = SurfaceInfo {
                id: format!("tab:{tab_id}"),
                kind: "tab".into(),
                backend: "cdp".into(),
                title,
                app: None,
                url: Some(url),
                viewport_width: vw,
                viewport_height: vh,
                epoch,
            };
            store.record(&surface, &snap_id, &with_refs, &modals);

            let env = SnapshotEnvelope {
                surface,
                snapshot_id: snap_id,
                diff_from: if opts.diff {
                    prev.map(|p| p.snapshot_id)
                } else {
                    None
                },
                modals,
                tree: transformed,
            };
            let text = format_snapshot_envelope(&env);
            return Ok(json!({ "envelope": env.to_json(), "text": text }));
        }

        // Desktop window surface (`win:...`)
        let (maybe_win, canonical_id, pid, win_app, win_title, geom_offset, vw, vh) =
            self.resolve_desktop_surface(&surface_str)?;
        let snap_id = next_snapshot_id();
        let mut raw_dialogs = Vec::new();
        let (backend_name, with_refs, epoch) = match self.atspi.snapshot_window(
            pid,
            &win_app,
            &win_title,
            geom_offset,
            true,
        ) {
            Ok(mut raw_tree) => {
                let tabs = self.collect_browser_tabs();
                if !tabs.is_empty() {
                    self.graft_browser_subsurfaces(
                        &mut raw_tree,
                        &win_app,
                        &win_title,
                        &tabs,
                        opts.deep,
                        &mut raw_dialogs,
                    );
                }
                let mut counter = 1;
                let assigned = assign_snapshot_refs(&raw_tree, &snap_id, &mut counter);
                let ep = if let Some(ref w) = maybe_win {
                    format!("win-{}", w.id)
                } else {
                    canonical_id.clone()
                };
                ("at_spi".to_string(), assigned, ep)
            }
            Err(atspi_err) => {
                let Some(win) = maybe_win.clone() else {
                    return Err(atspi_err);
                };
                let fallback = UnifiedAxNode {
                    ref_id: Some(format!("@{snap_id}:1")),
                    role: "window".into(),
                    name: Some(if win.title.is_empty() {
                        win.app.clone()
                    } else {
                        win.title.clone()
                    }),
                    value: None,
                    description: None,
                    level: None,
                    bounds: None,
                    states: vec!["enabled".into(), "showing".into(), "visible".into()],
                    actions: Vec::new(),
                    subsurface: None,
                    frame_id: None,
                    backend_dom_node_id: None,
                    native_id: Some(format!("wayluse:{}", win.sel)),
                    children: Vec::new(),
                    omitted_children: None,
                    diff: None,
                };
                ("wayluse_fallback".to_string(), fallback, format!("win-{}", win.id))
            }
        };

        let modals: Vec<UnifiedAxNode> = raw_dialogs
            .iter()
            .map(|d| build_js_dialog_modal(d, &snap_id))
            .collect();
        let mut store = self
            .store
            .lock()
            .map_err(|_| AxError::new(AxErrorCode::BackgroundUnavailable, "store poisoned"))?;
        let prev = store.latest_for_surface(&canonical_id).cloned();
        let transformed = transform_tree(&with_refs, &opts, prev.as_ref().map(|p| &p.tree))?;
        let surface_title = with_refs
            .name
            .clone()
            .filter(|n| !n.is_empty())
            .unwrap_or_else(|| {
                if win_title.is_empty() {
                    win_app.clone()
                } else {
                    win_title.clone()
                }
            });
        let surface = SurfaceInfo {
            id: canonical_id,
            kind: "window".into(),
            backend: backend_name,
            title: surface_title,
            app: if win_app.is_empty() { None } else { Some(win_app) },
            url: None,
            viewport_width: vw,
            viewport_height: vh,
            epoch,
        };
        store.record(&surface, &snap_id, &with_refs, &modals);
        let env = SnapshotEnvelope {
            surface,
            snapshot_id: snap_id,
            diff_from: if opts.diff {
                prev.map(|p| p.snapshot_id)
            } else {
                None
            },
            modals,
            tree: transformed,
        };
        let text = format_snapshot_envelope(&env);
        Ok(json!({ "envelope": env.to_json(), "text": text }))
    }

    fn resolve_tab_target_and_check_modal(
        self: &Arc<Self>,
        tab_id: i64,
        target: &Value,
    ) -> Result<ResolvedTarget, AxError> {
        let surface_id = format!("tab:{tab_id}");
        let (epoch, _, _) = self.get_tab_epoch_and_meta(tab_id)?;
        let resolved = {
            let store = self
                .store
                .lock()
                .map_err(|_| AxError::new(AxErrorCode::BackgroundUnavailable, "store poisoned"))?;
            store.resolve_target(target, &surface_id, Some(&epoch))?
        };
        if let Some(dlg) = self.get_tab_active_dialog(tab_id) {
            let is_dialog_node = match &resolved {
                ResolvedTarget::Node(entry) => entry
                    .node
                    .native_id
                    .as_deref()
                    .is_some_and(|nid| nid.starts_with("js-dialog:")),
                ResolvedTarget::Point { .. } => false,
            };
            if !is_dialog_node {
                return Err(AxError::new(
                    AxErrorCode::InterruptedByModal,
                    format!(
                        "A JavaScript {} dialog ({:?}) is blocking the page; handle the dialog before acting on page elements",
                        dlg.dialog_type,
                        dlg.message.unwrap_or_default()
                    ),
                )
                .with_flags(false, false));
            }
        }
        Ok(resolved)
    }

    fn resolve_tab_point(self: &Arc<Self>, tab_id: i64, backend_node_id: i64) -> Result<(f64, f64), AxError> {
        let _ = self.call_browser(|c| c.execute_cdp(tab_id, "DOM.enable", json!({})));
        let _ = self.call_browser(|c| {
            c.execute_cdp(
                tab_id,
                "DOM.scrollIntoViewIfNeeded",
                json!({ "backendNodeId": backend_node_id }),
            )
        });
        let box_res = self.call_browser(|c| {
            c.execute_cdp(
                tab_id,
                "DOM.getContentQuads",
                json!({ "backendNodeId": backend_node_id }),
            )
        })?;
        let quad = box_res
            .get("quads")
            .and_then(Value::as_array)
            .and_then(|qs| qs.first())
            .and_then(Value::as_array)
            .ok_or_else(|| {
                AxError::new(
                    AxErrorCode::NotActionable,
                    format!("Element has no visible layout box (backendDOMNodeId={backend_node_id})"),
                )
            })?;
        if quad.len() < 8 {
            return Err(AxError::new(
                AxErrorCode::NotActionable,
                "Invalid DOM content quad",
            ));
        }
        let f = |i: usize| quad[i].as_f64().unwrap_or(0.0);
        let x = (f(0) + f(2) + f(4) + f(6)) / 4.0;
        let y = (f(1) + f(3) + f(5) + f(7)) / 4.0;
        Ok((x, y))
    }

    fn ax_open(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let url = params
            .get("url")
            .and_then(Value::as_str)
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/open requires url"))?;
        let tab = if let Some(cid) = params.get("claimTabId").and_then(Value::as_i64) {
            self.call_browser(|c| c.claim_user_tab(cid))?
        } else {
            self.call_browser(|c| c.create_tab(None))?
        };
        let tab_id = tab
            .get("id")
            .and_then(Value::as_i64)
            .ok_or_else(|| AxError::new(AxErrorCode::SurfaceNotFound, "failed to allocate tab"))?;
        if params
            .get("captureNetwork")
            .and_then(Value::as_bool)
            .unwrap_or(false)
        {
            self.call_browser(|c| c.start_network_capture(tab_id))?;
        }
        self.call_browser(|c| {
            c.send_command(json!({
                "type": "navigate_tab_url",
                "browser_id": "default",
                "tab_id": tab_id.to_string(),
                "url": url,
            }))
        })?;
        self.wait_for_tab_quiet(tab_id, Duration::from_millis(1200));
        let mut snap_params = params.clone();
        if let Some(obj) = snap_params.as_object_mut() {
            obj.insert("surface".into(), json!(format!("tab:{tab_id}")));
        }
        self.ax_snapshot(&snap_params)
    }

    fn grafted_tab_id(node: &UnifiedAxNode) -> Option<i64> {
        let nid = node.native_id.as_deref()?;
        let rest = nid.strip_prefix("cdp-tab:")?;
        let (tid, _) = rest.split_once(':')?;
        tid.parse().ok()
    }

    fn check_tab_modal_for_node(
        self: &Arc<Self>,
        tab_id: i64,
        node: Option<&UnifiedAxNode>,
    ) -> Result<(), AxError> {
        if let Some(dlg) = self.get_tab_active_dialog(tab_id) {
            let is_dialog_node = node
                .and_then(|n| n.native_id.as_deref())
                .is_some_and(|nid| nid.starts_with("js-dialog:"));
            if !is_dialog_node {
                return Err(AxError::new(
                    AxErrorCode::InterruptedByModal,
                    format!(
                        "A JavaScript {} dialog ({:?}) is blocking the page; handle the dialog before acting on page elements",
                        dlg.dialog_type,
                        dlg.message.unwrap_or_default()
                    ),
                )
                .with_flags(false, false));
            }
        }
        Ok(())
    }

    fn wayland_key_token(raw: &str) -> String {
        match raw.trim().to_ascii_lowercase().as_str() {
            "control" | "ctrl" | "control_l" | "control_r" => "ctrl".into(),
            "shift" | "shift_l" | "shift_r" => "shift".into(),
            "alt" | "alt_l" | "alt_r" | "option" => "alt".into(),
            "super" | "super_l" | "super_r" | "meta" | "win" | "cmd" | "command" => "super".into(),
            "escape" | "esc" => "esc".into(),
            "return" | "enter" => "enter".into(),
            "backspace" => "backspace".into(),
            "delete" => "delete".into(),
            "insert" => "insert".into(),
            "pageup" | "page_up" | "pgup" => "pgup".into(),
            "pagedown" | "page_down" | "pgdn" => "pgdn".into(),
            "arrowleft" | "left" => "left".into(),
            "arrowright" | "right" => "right".into(),
            "arrowup" | "up" => "up".into(),
            "arrowdown" | "down" => "down".into(),
            " " => "space".into(),
            other => other.to_string(),
        }
    }

    fn send_wayland_chord(sock: &std::path::Path, sel: &str, chord: &str) -> Result<(), AxError> {
        let parts: Vec<String> = chord
            .split('+')
            .map(Self::wayland_key_token)
            .filter(|p| !p.is_empty())
            .collect();
        if parts.is_empty() {
            return Err(AxError::new(AxErrorCode::InvalidArgs, "empty key chord"));
        }
        let mods = &parts[..parts.len() - 1];
        let main = &parts[parts.len() - 1];
        for m in mods {
            let reply = send_wayland_ctl_line(sock, &format!("press {sel} {m}"))
                .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))?;
            if let Some(err) = reply.strip_prefix("err ") {
                return Err(AxError::new(AxErrorCode::NotActionable, err.trim()));
            }
        }
        let key_res = send_wayland_ctl_line(sock, &format!("key {sel} {main}"))
            .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e));
        for m in mods.iter().rev() {
            let _ = send_wayland_ctl_line(sock, &format!("release {sel} {m}"));
        }
        let reply = key_res?;
        if let Some(err) = reply.strip_prefix("err ") {
            return Err(AxError::new(AxErrorCode::NotActionable, err.trim()));
        }
        Ok(())
    }

    fn resolve_desktop_node_point(
        &self,
        node: &UnifiedAxNode,
        geom_offset: (i32, i32),
    ) -> Result<(i64, i64), AxError> {
        let live_bounds = if let Some((bus, path)) = node.native_id.as_deref().and_then(parse_atspi_native_id)
        {
            self.atspi.get_extents(bus, path, geom_offset).ok()
        } else {
            None
        };
        let b = live_bounds.as_ref().or(node.bounds.as_ref()).ok_or_else(|| {
            AxError::new(
                AxErrorCode::NotActionable,
                "Desktop element has no bounds for pointer fallback",
            )
        })?;
        Ok((
            (b.x + b.width / 2.0).round() as i64,
            (b.y + b.height / 2.0).round() as i64,
        ))
    }

    fn cdp_click_resolved(
        self: &Arc<Self>,
        tab_id: i64,
        resolved: ResolvedTarget,
        button: &str,
        count: u64,
    ) -> Result<Value, AxError> {
        self.check_tab_modal_for_node(
            tab_id,
            match &resolved {
                ResolvedTarget::Node(entry) => Some(&entry.node),
                ResolvedTarget::Point { .. } => None,
            },
        )?;
        if let ResolvedTarget::Node(ref entry) = resolved
            && let Some(ref nid) = entry.node.native_id
            && nid.starts_with("js-dialog:")
        {
            let mut parts = nid.split(':');
            let _prefix = parts.next();
            let dlg_id = parts.next().unwrap_or("");
            let action = if parts.next() == Some("dismiss") {
                "dismiss"
            } else {
                "accept"
            };
            self.call_browser(|c| {
                c.send_command(json!({
                    "type": "tab_handle_js_dialog",
                    "browser_id": "default",
                    "tab_id": tab_id.to_string(),
                    "dialog_id": dlg_id,
                    "action": action,
                }))
            })?;
            return Ok(json!({ "ok": true, "settled": true, "backend_used": "js_dialog" }));
        }

        let (x, y) = match resolved {
            ResolvedTarget::Point { x, y } => (x, y),
            ResolvedTarget::Node(entry) => {
                if entry.node.states.iter().any(|s| s == "disabled") {
                    return Err(AxError::new(
                        AxErrorCode::NotActionable,
                        format!("Element {:?} is disabled", entry.node.ref_id),
                    ));
                }
                let bid = entry.node.backend_dom_node_id.ok_or_else(|| {
                    AxError::new(AxErrorCode::NotActionable, "element missing backendDOMNodeId")
                })?;
                self.resolve_tab_point(tab_id, bid)?
            }
        };

        let _ = self.call_browser(|c| c.move_mouse(tab_id, x, y, false));
        self.call_browser(|c| {
            c.execute_cdp(
                tab_id,
                "Input.dispatchMouseEvent",
                json!({ "type": "mouseMoved", "x": x, "y": y }),
            )
        })?;
        for i in 1..=count {
            self.call_browser(|c| {
                c.execute_cdp(
                    tab_id,
                    "Input.dispatchMouseEvent",
                    json!({
                        "type": "mousePressed",
                        "x": x,
                        "y": y,
                        "button": button,
                        "clickCount": i,
                    }),
                )
            })?;
            self.call_browser(|c| {
                c.execute_cdp(
                    tab_id,
                    "Input.dispatchMouseEvent",
                    json!({
                        "type": "mouseReleased",
                        "x": x,
                        "y": y,
                        "button": button,
                        "clickCount": i,
                    }),
                )
            })?;
        }
        let settled = self.wait_for_tab_quiet(tab_id, Duration::from_millis(600));
        Ok(json!({ "ok": true, "settled": settled, "backend_used": "cdp_input" }))
    }

    fn cdp_fill_node(
        self: &Arc<Self>,
        tab_id: i64,
        node: &UnifiedAxNode,
        value: &str,
    ) -> Result<Value, AxError> {
        self.check_tab_modal_for_node(tab_id, Some(node))?;
        let bid = node.backend_dom_node_id.ok_or_else(|| {
            AxError::new(AxErrorCode::NotActionable, "element missing backendDOMNodeId")
        })?;
        let resolved_node = self.call_browser(|c| {
            c.execute_cdp(tab_id, "DOM.resolveNode", json!({ "backendNodeId": bid }))
        })?;
        let object_id = resolved_node
            .get("object")
            .and_then(|o| o.get("objectId"))
            .and_then(Value::as_str)
            .ok_or_else(|| AxError::new(AxErrorCode::StaleRef, "Could not resolve DOM node for fill()"))?;

        self.call_browser(|c| {
            c.execute_cdp(
                tab_id,
                "Runtime.callFunctionOn",
                json!({
                    "objectId": object_id,
                    "functionDeclaration": "function(val){this.focus();const p=this.tagName==='TEXTAREA'?HTMLTextAreaElement.prototype:this.tagName==='SELECT'?HTMLSelectElement.prototype:HTMLInputElement.prototype;const d=Object.getOwnPropertyDescriptor(p,'value');if(d&&d.set)d.set.call(this,val);else if('value' in this)this.value=val;else if(this.isContentEditable)this.textContent=val;this.dispatchEvent(new Event('input',{bubbles:true}));this.dispatchEvent(new Event('change',{bubbles:true}));}",
                    "arguments": [{ "value": value }],
                }),
            )
        })?;
        let settled = self.wait_for_tab_quiet(tab_id, Duration::from_millis(400));
        Ok(json!({ "ok": true, "settled": settled, "backend_used": "cdp_input" }))
    }

    fn cdp_select_node(
        self: &Arc<Self>,
        tab_id: i64,
        node: &UnifiedAxNode,
        values: &Value,
    ) -> Result<Value, AxError> {
        self.check_tab_modal_for_node(tab_id, Some(node))?;
        let bid = node.backend_dom_node_id.ok_or_else(|| {
            AxError::new(AxErrorCode::NotActionable, "element missing backendDOMNodeId")
        })?;
        let resolved_node = self.call_browser(|c| {
            c.execute_cdp(tab_id, "DOM.resolveNode", json!({ "backendNodeId": bid }))
        })?;
        let object_id = resolved_node
            .get("object")
            .and_then(|o| o.get("objectId"))
            .and_then(Value::as_str)
            .ok_or_else(|| AxError::new(AxErrorCode::StaleRef, "Could not resolve <select> node"))?;
        self.call_browser(|c| {
            c.execute_cdp(
                tab_id,
                "Runtime.callFunctionOn",
                json!({
                    "objectId": object_id,
                    "functionDeclaration": "function(vals){if(this.tagName!=='SELECT')throw new Error('Target is not a <select> element');for(const o of this.options){o.selected=vals.includes(o.value)||vals.includes((o.textContent||'').trim());}this.dispatchEvent(new Event('input',{bubbles:true}));this.dispatchEvent(new Event('change',{bubbles:true}));}",
                    "arguments": [{ "value": values }],
                }),
            )
        })?;
        Ok(json!({ "ok": true, "settled": true, "backend_used": "cdp_input" }))
    }

    fn resolve_desktop_target(
        &self,
        canonical_id: &str,
        target: &Value,
    ) -> Result<ResolvedTarget, AxError> {
        let store = self
            .store
            .lock()
            .map_err(|_| AxError::new(AxErrorCode::BackgroundUnavailable, "store poisoned"))?;
        store.resolve_target(target, canonical_id, None)
    }

    fn ax_click(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let surface_str = self.infer_surface_from_params(params)?;
        let target = params
            .get("target")
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/click requires target"))?;
        let button = params
            .get("button")
            .and_then(Value::as_str)
            .unwrap_or("left");
        let count = params.get("count").and_then(Value::as_u64).unwrap_or(1);
        let synthetic = params
            .get("synthetic")
            .and_then(Value::as_bool)
            .unwrap_or(false);

        if let Some(tab_str) = surface_str.strip_prefix("tab:") {
            let tab_id: i64 = tab_str
                .parse()
                .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid tab id"))?;
            let resolved = self.resolve_tab_target_and_check_modal(tab_id, target)?;
            return self.cdp_click_resolved(tab_id, resolved, button, count);
        }

        let (maybe_win, canonical_id, _, _, _, geom_offset, _, _) =
            self.resolve_desktop_surface(&surface_str)?;
        if let Some(s) = target.as_str()
            && let Some((bus, path)) = parse_atspi_native_id(s)
        {
            if !synthetic && button == "left" && count == 1 && self.atspi.do_action(bus, path, "click").is_ok() {
                return Ok(json!({ "ok": true, "settled": true, "backend_used": "ax_semantic" }));
            }
            let bounds = self.atspi.get_extents(bus, path, geom_offset)?;
            let Some(ref sock) = self.internal_wayland_sock else {
                return Err(AxError::new(AxErrorCode::BackgroundUnavailable, "Wayland daemon is unavailable"));
            };
            let win = maybe_win.ok_or_else(|| AxError::new(AxErrorCode::SurfaceNotFound, format!("Window {surface_str} not injectable")))?;
            let (x, y) = ((bounds.x + bounds.width / 2.0).round() as i64, (bounds.y + bounds.height / 2.0).round() as i64);
            let verb = if count >= 2 { "doubleclick" } else { "click" };
            let reply = send_wayland_ctl_line(sock, &format!("{verb} {} {x} {y} {button}", win.sel))
                .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))?;
            if let Some(err) = reply.strip_prefix("err ") {
                return Err(AxError::new(AxErrorCode::NotActionable, err.trim()));
            }
            return Ok(json!({ "ok": true, "settled": true, "backend_used": "wayluse_pointer" }));
        }

        let resolved = self.resolve_desktop_target(&canonical_id, target)?;
        if let ResolvedTarget::Node(ref entry) = resolved
            && let Some(tab_id) = Self::grafted_tab_id(&entry.node)
        {
            return self.cdp_click_resolved(tab_id, resolved, button, count);
        }

        if let ResolvedTarget::Node(ref entry) = resolved
            && !synthetic
            && button == "left"
            && count == 1
            && let Some((bus, path)) = entry.node.native_id.as_deref().and_then(parse_atspi_native_id)
            && self.atspi.do_action(bus, path, "click").is_ok()
        {
            return Ok(json!({ "ok": true, "settled": true, "backend_used": "ax_semantic" }));
        }

        let (x, y) = match resolved {
            ResolvedTarget::Point { x, y } => (x.round() as i64, y.round() as i64),
            ResolvedTarget::Node(ref entry) => self.resolve_desktop_node_point(&entry.node, geom_offset)?,
        };
        let Some(ref sock) = self.internal_wayland_sock else {
            return Err(AxError::new(
                AxErrorCode::NotActionable,
                "AT-SPI click unsupported and Wayland pointer fallback is unavailable",
            ));
        };
        let win = maybe_win.ok_or_else(|| {
            AxError::new(
                AxErrorCode::SurfaceNotFound,
                format!("Desktop window {surface_str} not injectable via Wayland"),
            )
        })?;
        let verb = if count >= 2 { "doubleclick" } else { "click" };
        let reply = send_wayland_ctl_line(sock, &format!("{verb} {} {x} {y} {button}", win.sel))
            .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))?;
        if let Some(err) = reply.strip_prefix("err ") {
            return Err(AxError::new(AxErrorCode::NotActionable, err.trim()));
        }
        Ok(json!({ "ok": true, "settled": true, "backend_used": "wayluse_pointer" }))
    }

    fn ax_fill(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let surface_str = self.infer_surface_from_params(params)?;
        let target = params
            .get("target")
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/fill requires target"))?;
        let value = params
            .get("value")
            .and_then(Value::as_str)
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/fill requires value"))?;

        if let Some(tab_str) = surface_str.strip_prefix("tab:") {
            let tab_id: i64 = tab_str
                .parse()
                .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid tab id"))?;
            let resolved = self.resolve_tab_target_and_check_modal(tab_id, target)?;
            let ResolvedTarget::Node(entry) = resolved else {
                return Err(AxError::new(
                    AxErrorCode::InvalidArgs,
                    "ax/fill requires a DOM-backed @ref",
                ));
            };
            return self.cdp_fill_node(tab_id, &entry.node, value);
        }

        let (maybe_win, canonical_id, _, _, _, geom_offset, _, _) =
            self.resolve_desktop_surface(&surface_str)?;
        let resolved = self.resolve_desktop_target(&canonical_id, target)?;
        let ResolvedTarget::Node(ref entry) = resolved else {
            return Err(AxError::new(
                AxErrorCode::InvalidArgs,
                "ax/fill requires an element @ref",
            ));
        };
        if let Some(tab_id) = Self::grafted_tab_id(&entry.node) {
            return self.cdp_fill_node(tab_id, &entry.node, value);
        }

        if let Some((bus, path)) = entry.node.native_id.as_deref().and_then(parse_atspi_native_id) {
            if (entry.node.role == "slider" || entry.node.role == "spin_button")
                && let Ok(num) = value.trim().parse::<f64>()
                && self.atspi.set_value(bus, path, num).is_ok()
            {
                return Ok(json!({ "ok": true, "settled": true, "backend_used": "ax_semantic" }));
            }
            if self.atspi.set_text(bus, path, value).is_ok() {
                return Ok(json!({ "ok": true, "settled": true, "backend_used": "ax_semantic" }));
            }
        }

        let Some(ref sock) = self.internal_wayland_sock else {
            return Err(AxError::new(
                AxErrorCode::UnsupportedSemanticAction,
                "AT-SPI fill unsupported and Wayland input fallback is unavailable",
            ));
        };
        let win = maybe_win.ok_or_else(|| {
            AxError::new(AxErrorCode::SurfaceNotFound, format!("Window {surface_str} not injectable"))
        })?;
        let focused = entry
            .node
            .native_id
            .as_deref()
            .and_then(parse_atspi_native_id)
            .is_some_and(|(b, p)| self.atspi.grab_focus(b, p).is_ok());
        if !focused {
            let (x, y) = self.resolve_desktop_node_point(&entry.node, geom_offset)?;
            let r = send_wayland_ctl_line(sock, &format!("click {} {x} {y} left", win.sel))
                .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))?;
            if let Some(err) = r.strip_prefix("err ") {
                return Err(AxError::new(AxErrorCode::NotActionable, err.trim()));
            }
        }
        Self::send_wayland_chord(sock, &win.sel, "Control+a")?;
        Self::send_wayland_chord(sock, &win.sel, "BackSpace")?;
        if !value.is_empty() {
            let r = send_wayland_ctl_line(sock, &format!("type {} {value}", win.sel))
                .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))?;
            if let Some(err) = r.strip_prefix("err ") {
                return Err(AxError::new(AxErrorCode::NotActionable, err.trim()));
            }
        }
        Ok(json!({ "ok": true, "settled": true, "backend_used": "wayluse_pointer" }))
    }

    fn ax_type_or_paste(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let surface_str = self.infer_surface_from_params(params)?;
        let text = params
            .get("text")
            .and_then(Value::as_str)
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "requires text"))?;
        if let Some(tab_str) = surface_str.strip_prefix("tab:") {
            let tab_id: i64 = tab_str
                .parse()
                .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid tab id"))?;
            if let Some(target) = params.get("target").filter(|v| !v.is_null()) {
                let resolved = self.resolve_tab_target_and_check_modal(tab_id, target)?;
                if let ResolvedTarget::Node(entry) = resolved
                    && let Some(bid) = entry.node.backend_dom_node_id
                {
                    let _ = self.call_browser(|c| c.execute_cdp(tab_id, "DOM.enable", json!({})));
                    self.call_browser(|c| {
                        c.execute_cdp(tab_id, "DOM.focus", json!({ "backendNodeId": bid }))
                    })?;
                }
            }
            self.call_browser(|c| {
                c.execute_cdp(tab_id, "Input.insertText", json!({ "text": text }))
            })?;
            let settled = self.wait_for_tab_quiet(tab_id, Duration::from_millis(300));
            return Ok(json!({ "ok": true, "settled": settled, "backend_used": "cdp_input" }));
        }

        let (maybe_win, canonical_id, _, _, _, geom_offset, _, _) =
            self.resolve_desktop_surface(&surface_str)?;
        let mut focus_entry: Option<UnifiedAxNode> = None;
        if let Some(target) = params.get("target").filter(|v| !v.is_null()) {
            let resolved = self.resolve_desktop_target(&canonical_id, target)?;
            if let ResolvedTarget::Node(entry) = resolved {
                if let Some(tab_id) = Self::grafted_tab_id(&entry.node) {
                    self.check_tab_modal_for_node(tab_id, Some(&entry.node))?;
                    if let Some(bid) = entry.node.backend_dom_node_id {
                        let _ = self.call_browser(|c| c.execute_cdp(tab_id, "DOM.enable", json!({})));
                        self.call_browser(|c| {
                            c.execute_cdp(tab_id, "DOM.focus", json!({ "backendNodeId": bid }))
                        })?;
                    }
                    self.call_browser(|c| {
                        c.execute_cdp(tab_id, "Input.insertText", json!({ "text": text }))
                    })?;
                    let settled = self.wait_for_tab_quiet(tab_id, Duration::from_millis(300));
                    return Ok(json!({ "ok": true, "settled": settled, "backend_used": "cdp_input" }));
                }
                focus_entry = Some(entry.node);
            }
        }

        let Some(ref sock) = self.internal_wayland_sock else {
            return Err(AxError::new(
                AxErrorCode::BackgroundUnavailable,
                "Wayland daemon is unavailable",
            ));
        };
        let win = maybe_win.ok_or_else(|| {
            AxError::new(AxErrorCode::SurfaceNotFound, format!("Window {surface_str} not injectable"))
        })?;
        if let Some(ref node) = focus_entry {
            let focused = node
                .native_id
                .as_deref()
                .and_then(parse_atspi_native_id)
                .is_some_and(|(b, p)| self.atspi.grab_focus(b, p).is_ok());
            if !focused && let Ok((x, y)) = self.resolve_desktop_node_point(node, geom_offset) {
                let _ = send_wayland_ctl_line(sock, &format!("click {} {x} {y} left", win.sel));
            }
        }
        let reply = send_wayland_ctl_line(sock, &format!("type {} {text}", win.sel))
            .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))?;
        if let Some(err) = reply.strip_prefix("err ") {
            return Err(AxError::new(AxErrorCode::NotActionable, err.trim()));
        }
        Ok(json!({ "ok": true, "settled": true, "backend_used": "wayluse_pointer" }))
    }

    fn ax_press(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let surface_str = self.infer_surface_from_params(params)?;
        let key = params
            .get("key")
            .and_then(Value::as_str)
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/press requires key"))?;
        if let Some(tab_str) = surface_str.strip_prefix("tab:") {
            let tab_id: i64 = tab_str
                .parse()
                .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid tab id"))?;
            if let Some(target) = params.get("target").filter(|v| !v.is_null()) {
                let resolved = self.resolve_tab_target_and_check_modal(tab_id, target)?;
                if let ResolvedTarget::Node(entry) = resolved
                    && let Some(bid) = entry.node.backend_dom_node_id
                {
                    let _ = self.call_browser(|c| c.execute_cdp(tab_id, "DOM.enable", json!({})));
                    self.call_browser(|c| {
                        c.execute_cdp(tab_id, "DOM.focus", json!({ "backendNodeId": bid }))
                    })?;
                }
            }
            let keys: Vec<&str> = key.split('+').collect();
            self.call_browser(|c| {
                c.send_command(json!({
                    "type": "cua_keypress",
                    "browser_id": "default",
                    "tab_id": tab_id.to_string(),
                    "keys": keys,
                }))
            })?;
            let settled = self.wait_for_tab_quiet(tab_id, Duration::from_millis(500));
            return Ok(json!({ "ok": true, "settled": settled, "backend_used": "cdp_input" }));
        }

        let (maybe_win, canonical_id, _, _, _, geom_offset, _, _) =
            self.resolve_desktop_surface(&surface_str)?;
        let mut focus_entry: Option<UnifiedAxNode> = None;
        if let Some(target) = params.get("target").filter(|v| !v.is_null()) {
            let resolved = self.resolve_desktop_target(&canonical_id, target)?;
            if let ResolvedTarget::Node(entry) = resolved {
                if let Some(tab_id) = Self::grafted_tab_id(&entry.node) {
                    self.check_tab_modal_for_node(tab_id, Some(&entry.node))?;
                    if let Some(bid) = entry.node.backend_dom_node_id {
                        let _ = self.call_browser(|c| c.execute_cdp(tab_id, "DOM.enable", json!({})));
                        self.call_browser(|c| {
                            c.execute_cdp(tab_id, "DOM.focus", json!({ "backendNodeId": bid }))
                        })?;
                    }
                    let keys: Vec<&str> = key.split('+').collect();
                    self.call_browser(|c| {
                        c.send_command(json!({
                            "type": "cua_keypress",
                            "browser_id": "default",
                            "tab_id": tab_id.to_string(),
                            "keys": keys,
                        }))
                    })?;
                    let settled = self.wait_for_tab_quiet(tab_id, Duration::from_millis(500));
                    return Ok(json!({ "ok": true, "settled": settled, "backend_used": "cdp_input" }));
                }
                focus_entry = Some(entry.node);
            }
        }

        let Some(ref sock) = self.internal_wayland_sock else {
            return Err(AxError::new(
                AxErrorCode::BackgroundUnavailable,
                "Wayland daemon is unavailable",
            ));
        };
        let win = maybe_win.ok_or_else(|| {
            AxError::new(AxErrorCode::SurfaceNotFound, format!("Window {surface_str} not injectable"))
        })?;
        if let Some(ref node) = focus_entry {
            let focused = node
                .native_id
                .as_deref()
                .and_then(parse_atspi_native_id)
                .is_some_and(|(b, p)| self.atspi.grab_focus(b, p).is_ok());
            if !focused && let Ok((x, y)) = self.resolve_desktop_node_point(node, geom_offset) {
                let _ = send_wayland_ctl_line(sock, &format!("click {} {x} {y} left", win.sel));
            }
        }
        Self::send_wayland_chord(sock, &win.sel, key)?;
        Ok(json!({ "ok": true, "settled": true, "backend_used": "wayluse_pointer" }))
    }

    fn ax_select(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let surface_str = self.infer_surface_from_params(params)?;
        let target = params
            .get("target")
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/select requires target"))?;
        let values = match params.get("value") {
            Some(Value::Array(a)) => Value::Array(a.clone()),
            Some(Value::String(s)) => json!([s]),
            _ => return Err(AxError::new(AxErrorCode::InvalidArgs, "ax/select requires value")),
        };
        if let Some(tab_str) = surface_str.strip_prefix("tab:") {
            let tab_id: i64 = tab_str
                .parse()
                .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid tab id"))?;
            let resolved = self.resolve_tab_target_and_check_modal(tab_id, target)?;
            let ResolvedTarget::Node(entry) = resolved else {
                return Err(AxError::new(
                    AxErrorCode::InvalidArgs,
                    "ax/select requires a DOM-backed @ref",
                ));
            };
            return self.cdp_select_node(tab_id, &entry.node, &values);
        }

        let (_, canonical_id, _, _, _, _, _, _) = self.resolve_desktop_surface(&surface_str)?;
        let resolved = self.resolve_desktop_target(&canonical_id, target)?;
        let ResolvedTarget::Node(entry) = resolved else {
            return Err(AxError::new(AxErrorCode::InvalidArgs, "ax/select requires an element @ref"));
        };
        if let Some(tab_id) = Self::grafted_tab_id(&entry.node) {
            return self.cdp_select_node(tab_id, &entry.node, &values);
        }

        let wanted: Vec<&str> = values
            .as_array()
            .map(|a| a.iter().filter_map(Value::as_str).collect())
            .unwrap_or_default();
        let (bus, path) = entry
            .node
            .native_id
            .as_deref()
            .and_then(parse_atspi_native_id)
            .ok_or_else(|| {
                AxError::new(
                    AxErrorCode::UnsupportedSemanticAction,
                    "select() on desktop requires AT-SPI Selection node",
                )
            })?;

        for w in wanted {
            let matched = entry
                .node
                .children
                .iter()
                .enumerate()
                .find(|(idx, c)| {
                    c.name.as_deref().is_some_and(|n| {
                        n.eq_ignore_ascii_case(w)
                            || n.to_ascii_lowercase().contains(&w.to_ascii_lowercase())
                    }) || w.parse::<usize>().ok() == Some(*idx)
                });
            if let Some((idx, child)) = matched {
                if self.atspi.select_child(bus, path, idx as i32).is_ok() {
                    return Ok(json!({ "ok": true, "settled": true, "backend_used": "ax_semantic" }));
                }
                if let Some((cb, cp)) = child.native_id.as_deref().and_then(parse_atspi_native_id)
                    && self.atspi.do_action(cb, cp, "click").is_ok()
                {
                    return Ok(json!({ "ok": true, "settled": true, "backend_used": "ax_semantic" }));
                }
            }
        }
        Err(AxError::new(
            AxErrorCode::UnsupportedSemanticAction,
            "No matching child option or Selection interface unavailable",
        ))
    }

    fn ax_scroll(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let surface_str = self.infer_surface_from_params(params)?;
        let dir = params
            .get("direction")
            .and_then(Value::as_str)
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/scroll requires direction"))?;
        let px = params
            .get("px")
            .and_then(Value::as_f64)
            .unwrap_or_else(|| params.get("pages").and_then(Value::as_f64).unwrap_or(1.0) * 500.0);
        let (dx, dy) = match dir {
            "left" | "l" => (-px, 0.0),
            "right" | "r" => (px, 0.0),
            "up" | "u" => (0.0, -px),
            "down" | "d" => (0.0, px),
            _ => return Err(AxError::new(AxErrorCode::InvalidArgs, format!("invalid direction {dir}"))),
        };
        if let Some(tab_str) = surface_str.strip_prefix("tab:") {
            let tab_id: i64 = tab_str
                .parse()
                .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid tab id"))?;
            let (mut x, mut y) = (400.0, 300.0);
            if let Some(target) = params.get("target").filter(|v| !v.is_null()) {
                let resolved = self.resolve_tab_target_and_check_modal(tab_id, target)?;
                match resolved {
                    ResolvedTarget::Point { x: px, y: py } => {
                        x = px;
                        y = py;
                    }
                    ResolvedTarget::Node(entry) => {
                        if let Some(bid) = entry.node.backend_dom_node_id {
                            (x, y) = self.resolve_tab_point(tab_id, bid)?;
                        }
                    }
                }
            }
            self.call_browser(|c| {
                c.execute_cdp(
                    tab_id,
                    "Input.dispatchMouseEvent",
                    json!({ "type": "mouseWheel", "x": x, "y": y, "deltaX": dx, "deltaY": dy }),
                )
            })?;
            return Ok(json!({ "ok": true, "settled": true, "backend_used": "cdp_input" }));
        }

        let (maybe_win, canonical_id, _, _, _, geom_offset, vw, vh) =
            self.resolve_desktop_surface(&surface_str)?;
        let (mut x, mut y) = ((vw / 2) as i64, (vh / 2) as i64);
        if let Some(target) = params.get("target").filter(|v| !v.is_null()) {
            let resolved = self.resolve_desktop_target(&canonical_id, target)?;
            match resolved {
                ResolvedTarget::Point { x: px, y: py } => {
                    x = px.round() as i64;
                    y = py.round() as i64;
                }
                ResolvedTarget::Node(ref entry) => {
                    if let Some(tab_id) = Self::grafted_tab_id(&entry.node) {
                        self.check_tab_modal_for_node(tab_id, Some(&entry.node))?;
                        let (cx, cy) = match entry.node.backend_dom_node_id {
                            Some(bid) => self.resolve_tab_point(tab_id, bid)?,
                            None => (400.0, 300.0),
                        };
                        self.call_browser(|c| {
                            c.execute_cdp(
                                tab_id,
                                "Input.dispatchMouseEvent",
                                json!({ "type": "mouseWheel", "x": cx, "y": cy, "deltaX": dx, "deltaY": dy }),
                            )
                        })?;
                        return Ok(json!({ "ok": true, "settled": true, "backend_used": "cdp_input" }));
                    }
                    if let Ok((nx, ny)) = self.resolve_desktop_node_point(&entry.node, geom_offset) {
                        x = nx;
                        y = ny;
                    }
                }
            }
        }
        let Some(ref sock) = self.internal_wayland_sock else {
            return Err(AxError::new(
                AxErrorCode::BackgroundUnavailable,
                "Wayland daemon is unavailable",
            ));
        };
        let win = maybe_win.ok_or_else(|| {
            AxError::new(AxErrorCode::SurfaceNotFound, format!("Window {surface_str} not injectable"))
        })?;
        let reply = send_wayland_ctl_line(
            sock,
            &format!("scroll {} {x} {y} {} {}", win.sel, dx.round() as i64, dy.round() as i64),
        )
        .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))?;
        if let Some(err) = reply.strip_prefix("err ") {
            return Err(AxError::new(AxErrorCode::NotActionable, err.trim()));
        }
        Ok(json!({ "ok": true, "settled": true, "backend_used": "wayluse_pointer" }))
    }

    fn ax_drag(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let surface_str = self.infer_surface_from_params(params)?;
        let from = params
            .get("from")
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/drag requires from"))?;
        let to = params
            .get("to")
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/drag requires to"))?;
        if let Some(tab_str) = surface_str.strip_prefix("tab:") {
            let tab_id: i64 = tab_str
                .parse()
                .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid tab id"))?;
            let r1 = self.resolve_tab_target_and_check_modal(tab_id, from)?;
            let r2 = self.resolve_tab_target_and_check_modal(tab_id, to)?;
            let p1 = match r1 {
                ResolvedTarget::Point { x, y } => (x, y),
                ResolvedTarget::Node(e) => self.resolve_tab_point(
                    tab_id,
                    e.node
                        .backend_dom_node_id
                        .ok_or_else(|| AxError::new(AxErrorCode::NotActionable, "from missing DOM id"))?,
                )?,
            };
            let p2 = match r2 {
                ResolvedTarget::Point { x, y } => (x, y),
                ResolvedTarget::Node(e) => self.resolve_tab_point(
                    tab_id,
                    e.node
                        .backend_dom_node_id
                        .ok_or_else(|| AxError::new(AxErrorCode::NotActionable, "to missing DOM id"))?,
                )?,
            };
            let path: Vec<Value> = (0..=8)
                .map(|i| {
                    let t = i as f64 / 8.0;
                    json!({ "x": p1.0 + (p2.0 - p1.0) * t, "y": p1.1 + (p2.1 - p1.1) * t })
                })
                .collect();
            self.call_browser(|c| {
                c.send_command(json!({
                    "type": "cua_drag",
                    "browser_id": "default",
                    "tab_id": tab_id.to_string(),
                    "path": path,
                }))
            })?;
            return Ok(json!({ "ok": true, "settled": true, "backend_used": "cdp_input" }));
        }

        let (maybe_win, canonical_id, _, _, _, geom_offset, _, _) =
            self.resolve_desktop_surface(&surface_str)?;
        let r1 = self.resolve_desktop_target(&canonical_id, from)?;
        let r2 = self.resolve_desktop_target(&canonical_id, to)?;

        if let (ResolvedTarget::Node(n1), ResolvedTarget::Node(n2)) = (&r1, &r2)
            && let (Some(t1), Some(t2)) = (Self::grafted_tab_id(&n1.node), Self::grafted_tab_id(&n2.node))
            && t1 == t2
        {
            self.check_tab_modal_for_node(t1, Some(&n1.node))?;
            let p1 = self.resolve_tab_point(
                t1,
                n1.node.backend_dom_node_id.ok_or_else(|| {
                    AxError::new(AxErrorCode::NotActionable, "from missing DOM id")
                })?,
            )?;
            let p2 = self.resolve_tab_point(
                t1,
                n2.node.backend_dom_node_id.ok_or_else(|| {
                    AxError::new(AxErrorCode::NotActionable, "to missing DOM id")
                })?,
            )?;
            let path: Vec<Value> = (0..=8)
                .map(|i| {
                    let t = i as f64 / 8.0;
                    json!({ "x": p1.0 + (p2.0 - p1.0) * t, "y": p1.1 + (p2.1 - p1.1) * t })
                })
                .collect();
            self.call_browser(|c| {
                c.send_command(json!({
                    "type": "cua_drag",
                    "browser_id": "default",
                    "tab_id": t1.to_string(),
                    "path": path,
                }))
            })?;
            return Ok(json!({ "ok": true, "settled": true, "backend_used": "cdp_input" }));
        }

        let (fx, fy) = match r1 {
            ResolvedTarget::Point { x, y } => (x.round() as i64, y.round() as i64),
            ResolvedTarget::Node(ref e) => self.resolve_desktop_node_point(&e.node, geom_offset)?,
        };
        let (tx, ty) = match r2 {
            ResolvedTarget::Point { x, y } => (x.round() as i64, y.round() as i64),
            ResolvedTarget::Node(ref e) => self.resolve_desktop_node_point(&e.node, geom_offset)?,
        };
        let Some(ref sock) = self.internal_wayland_sock else {
            return Err(AxError::new(
                AxErrorCode::BackgroundUnavailable,
                "Wayland daemon is unavailable",
            ));
        };
        let win = maybe_win.ok_or_else(|| {
            AxError::new(AxErrorCode::SurfaceNotFound, format!("Window {surface_str} not injectable"))
        })?;
        for line in [
            format!("down {} {fx} {fy} left", win.sel),
            format!("move {} {tx} {ty}", win.sel),
            format!("up {} {tx} {ty} left", win.sel),
        ] {
            let reply = send_wayland_ctl_line(sock, &line)
                .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))?;
            if let Some(err) = reply.strip_prefix("err ") {
                return Err(AxError::new(AxErrorCode::NotActionable, err.trim()));
            }
        }
        Ok(json!({ "ok": true, "settled": true, "backend_used": "wayluse_pointer" }))
    }

    fn ax_action(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let name = params
            .get("action")
            .and_then(Value::as_str)
            .unwrap_or("click");
        if let Some(target_str) = params.get("target").and_then(Value::as_str)
            && let Some((bus, path)) = parse_atspi_native_id(target_str)
        {
            self.atspi.do_action(bus, path, name)?;
            return Ok(json!({ "ok": true, "settled": true, "backend_used": "ax_semantic" }));
        }

        let surface_str = self.infer_surface_from_params(params)?;
        if surface_str.starts_with("tab:") {
            if name == "click" || name == "toggle" {
                return self.ax_click(params);
            }
            return Err(AxError::new(
                AxErrorCode::UnsupportedSemanticAction,
                format!("Unsupported browser action: {name}"),
            ));
        }

        let target = params
            .get("target")
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/action requires target"))?;
        let (_, canonical_id, _, _, _, _, _, _) = self.resolve_desktop_surface(&surface_str)?;
        let resolved = self.resolve_desktop_target(&canonical_id, target)?;
        if let ResolvedTarget::Node(ref entry) = resolved {
            if Self::grafted_tab_id(&entry.node).is_some() {
                if name == "click" || name == "toggle" {
                    return self.ax_click(params);
                }
                return Err(AxError::new(
                    AxErrorCode::UnsupportedSemanticAction,
                    format!("Unsupported browser action: {name}"),
                ));
            }
            if let Some((bus, path)) = entry.node.native_id.as_deref().and_then(parse_atspi_native_id) {
                self.atspi.do_action(bus, path, name)?;
                return Ok(json!({ "ok": true, "settled": true, "backend_used": "ax_semantic" }));
            }
        }
        if name == "click" || name == "toggle" {
            return self.ax_click(params);
        }
        Err(AxError::new(
            AxErrorCode::UnsupportedSemanticAction,
            format!("Unsupported action: {name}"),
        ))
    }

    fn ax_dialog(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let surface_str = self.infer_surface_from_params(params)?;
        let tab_str = surface_str.strip_prefix("tab:").ok_or_else(|| {
            AxError::new(AxErrorCode::InvalidArgs, "ax/dialog requires a tab:<id> surface")
        })?;
        let tab_id: i64 = tab_str
            .parse()
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid tab id"))?;
        let action = params
            .get("action")
            .and_then(Value::as_str)
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/dialog requires action"))?;
        let dlg = self.get_tab_active_dialog(tab_id).ok_or_else(|| {
            AxError::new(
                AxErrorCode::NotActionable,
                "No active JavaScript dialog on this tab",
            )
        })?;
        let mut cmd = json!({
            "type": "tab_handle_js_dialog",
            "browser_id": "default",
            "tab_id": tab_id.to_string(),
            "dialog_id": dlg.id,
            "action": action,
        });
        if let Some(pt) = params.get("promptText").and_then(Value::as_str)
            && let Some(obj) = cmd.as_object_mut()
        {
            obj.insert("prompt_text".into(), json!(pt));
        }
        self.call_browser(|c| c.send_command(cmd.clone()))?;
        Ok(json!({ "ok": true, "settled": true, "backend_used": "js_dialog" }))
    }

    fn resolve_tab_id(self: &Arc<Self>, params: &Value) -> Result<i64, AxError> {
        if let Some(tid) = params.get("tabId").and_then(Value::as_i64) {
            return Ok(tid);
        }
        let surface_str = self.infer_surface_from_params(params)?;
        if let Some(tab_str) = surface_str.strip_prefix("tab:") {
            return tab_str.parse::<i64>().map_err(|_| {
                AxError::new(
                    AxErrorCode::InvalidArgs,
                    format!("Invalid tab surface id: {surface_str}"),
                )
            });
        }
        let (_, _, _, win_app, win_title, _, _, _) = self.resolve_desktop_surface(&surface_str)?;
        let tabs = self.collect_browser_tabs();
        let matched = Self::match_tab_for_window(&win_app, &win_title, None, &tabs).ok_or_else(|| {
            AxError::new(
                AxErrorCode::SurfaceNotFound,
                format!("No browser tab matched desktop surface {surface_str}"),
            )
        })?;
        Ok(matched.0)
    }

    fn format_network_list_text(tab_id: i64, res: &Value) -> String {
        let recording = res
            .get("recording")
            .and_then(Value::as_bool)
            .unwrap_or(false);
        let total = res.get("total").and_then(Value::as_u64).unwrap_or(0);
        let dropped = res
            .get("droppedEntries")
            .and_then(Value::as_u64)
            .unwrap_or(0);
        let mut lines = vec![format!(
            "# network surface=tab:{tab_id} recording={recording} total={total} dropped={dropped}"
        )];
        if let Some(reqs) = res.get("requests").and_then(Value::as_array) {
            for r in reqs {
                let id = r.get("id").and_then(Value::as_str).unwrap_or("-");
                let method = r.get("method").and_then(Value::as_str).unwrap_or("GET");
                let status = r.get("status").and_then(Value::as_i64).unwrap_or(0);
                let time = r.get("time").and_then(Value::as_f64).unwrap_or(0.0);
                let url = r.get("url").and_then(Value::as_str).unwrap_or("");
                let incomplete = r
                    .get("incomplete")
                    .and_then(Value::as_bool)
                    .unwrap_or(false);
                let tag = if incomplete { " (pending)" } else { "" };
                lines.push(format!("- {id} {method} {status} {time:.0}ms{tag} {url}"));
            }
        }
        lines.join("\n")
    }

    fn format_network_detail_text(tab_id: i64, entry: &Value) -> String {
        let method = entry
            .get("request")
            .and_then(|r| r.get("method"))
            .and_then(Value::as_str)
            .unwrap_or("GET");
        let url = entry
            .get("request")
            .and_then(|r| r.get("url"))
            .and_then(Value::as_str)
            .unwrap_or("");
        let status = entry
            .get("response")
            .and_then(|r| r.get("status"))
            .and_then(Value::as_i64)
            .unwrap_or(0);
        let status_text = entry
            .get("response")
            .and_then(|r| r.get("statusText"))
            .and_then(Value::as_str)
            .unwrap_or("");
        let time = entry.get("time").and_then(Value::as_f64).unwrap_or(0.0);
        let err = entry.get("_error").and_then(Value::as_str).unwrap_or("");
        let mut lines = vec![
            format!("# network-detail surface=tab:{tab_id} {method} {status} {status_text} ({time:.0}ms)"),
            format!("url: {url}"),
        ];
        if !err.is_empty() {
            lines.push(format!("error: {err}"));
        }
        if let Some(hdrs) = entry
            .get("request")
            .and_then(|r| r.get("headers"))
            .and_then(Value::as_array)
            && !hdrs.is_empty()
        {
            lines.push("requestHeaders:".into());
            for h in hdrs {
                let n = h.get("name").and_then(Value::as_str).unwrap_or("");
                let v = h.get("value").and_then(Value::as_str).unwrap_or("");
                lines.push(format!("  {n}: {v}"));
            }
        }
        if let Some(hdrs) = entry
            .get("response")
            .and_then(|r| r.get("headers"))
            .and_then(Value::as_array)
            && !hdrs.is_empty()
        {
            lines.push("responseHeaders:".into());
            for h in hdrs {
                let n = h.get("name").and_then(Value::as_str).unwrap_or("");
                let v = h.get("value").and_then(Value::as_str).unwrap_or("");
                lines.push(format!("  {n}: {v}"));
            }
        }
        lines.join("\n")
    }

    fn format_console_logs_text(tab_id: i64, logs: &[Value], total: u64) -> String {
        let mut lines = vec![format!(
            "# console surface=tab:{tab_id} count={} total={total}",
            logs.len()
        )];
        for l in logs {
            let level = l.get("level").and_then(Value::as_str).unwrap_or("log");
            let source = l.get("source").and_then(Value::as_str).unwrap_or("console");
            let text = l.get("text").and_then(Value::as_str).unwrap_or("");
            let loc = match (
                l.get("url").and_then(Value::as_str),
                l.get("lineNumber").and_then(Value::as_u64),
            ) {
                (Some(u), Some(ln)) if !u.is_empty() => format!(" ({u}:{ln})"),
                (Some(u), None) if !u.is_empty() => format!(" ({u})"),
                _ => String::new(),
            };
            lines.push(format!("- [{level}] ({source}) {text}{loc}"));
        }
        lines.join("\n")
    }

    fn ax_network(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let tab_id = self.resolve_tab_id(params)?;
        let action = params
            .get("action")
            .and_then(Value::as_str)
            .unwrap_or("requests");
        match action {
            "start" => {
                let res = self.call_browser(|c| c.start_network_capture(tab_id))?;
                let tid = res.get("tabId").and_then(Value::as_i64).unwrap_or(tab_id);
                Ok(json!({
                    "ok": true,
                    "surface": format!("tab:{tid}"),
                    "action": "start",
                    "tabId": tid,
                    "text": format!("Network capture started on tab:{tid}"),
                }))
            }
            "stop" => {
                let res = self.call_browser(|c| c.stop_network_capture(tab_id))?;
                let log = res.get("log").cloned().unwrap_or(Value::Null);
                let count = log
                    .get("entries")
                    .and_then(Value::as_array)
                    .map(|a| a.len())
                    .unwrap_or(0);
                let dropped = log
                    .get("_droppedEntries")
                    .and_then(Value::as_u64)
                    .unwrap_or(0);
                Ok(json!({
                    "ok": true,
                    "surface": format!("tab:{tab_id}"),
                    "action": "stop",
                    "log": log,
                    "text": format!(
                        "Network capture stopped on tab:{tab_id}: entries={count} dropped={dropped}"
                    ),
                }))
            }
            "requests" | "search" | "list" => {
                let mut filters = serde_json::Map::new();
                if let Some(q) = params.get("query").and_then(Value::as_str) {
                    filters.insert("query".into(), json!(q));
                }
                if let Some(m) = params.get("method").and_then(Value::as_str) {
                    filters.insert("method".into(), json!(m));
                }
                if let Some(s) = params.get("status").and_then(Value::as_u64) {
                    filters.insert("status".into(), json!(s));
                }
                if let Some(o) = params.get("offset").and_then(Value::as_u64) {
                    filters.insert("offset".into(), json!(o));
                }
                if let Some(l) = params.get("limit").and_then(Value::as_u64) {
                    filters.insert("limit".into(), json!(l));
                }
                let res = self.call_browser(|c| c.search_network_requests(tab_id, filters.clone()))?;
                let text = Self::format_network_list_text(tab_id, &res);
                Ok(json!({
                    "ok": true,
                    "surface": format!("tab:{tab_id}"),
                    "requests": res.get("requests").cloned().unwrap_or_else(|| json!([])),
                    "total": res.get("total").cloned().unwrap_or_else(|| json!(0)),
                    "nextOffset": res.get("nextOffset").cloned().unwrap_or(Value::Null),
                    "recording": res.get("recording").cloned().unwrap_or_else(|| json!(false)),
                    "droppedEntries": res.get("droppedEntries").cloned().unwrap_or_else(|| json!(0)),
                    "text": text,
                }))
            }
            "get" | "detail" => {
                let id = params
                    .get("id")
                    .and_then(Value::as_str)
                    .filter(|s| !s.is_empty())
                    .ok_or_else(|| {
                        AxError::new(
                            AxErrorCode::InvalidArgs,
                            "ax/network get requires request id",
                        )
                    })?;
                let entry = self.call_browser(|c| c.get_network_request(tab_id, id))?;
                let text = Self::format_network_detail_text(tab_id, &entry);
                Ok(json!({
                    "ok": true,
                    "surface": format!("tab:{tab_id}"),
                    "entry": entry,
                    "text": text,
                }))
            }
            other => Err(AxError::new(
                AxErrorCode::InvalidArgs,
                format!(
                    "Unsupported ax/network action {other:?}; expected start, stop, requests, search, list, get"
                ),
            )),
        }
    }

    fn ax_console(self: &Arc<Self>, params: &Value) -> Result<Value, AxError> {
        let tab_id = self.resolve_tab_id(params)?;
        let action = params
            .get("action")
            .and_then(Value::as_str)
            .unwrap_or("logs");
        if !matches!(action, "logs" | "clear") {
            return Err(AxError::new(
                AxErrorCode::InvalidArgs,
                format!("Unsupported ax/console action {action:?}; expected logs or clear"),
            ));
        }
        let clear = action == "clear"
            || params
                .get("clear")
                .and_then(Value::as_bool)
                .unwrap_or(false);
        let filter = params
            .get("filter")
            .and_then(Value::as_str)
            .or_else(|| params.get("query").and_then(Value::as_str));
        let mut levels: Vec<String> = Vec::new();
        if let Some(arr) = params.get("levels").and_then(Value::as_array) {
            for item in arr {
                if let Some(s) = item.as_str()
                    && !s.trim().is_empty()
                {
                    levels.push(s.trim().to_string());
                }
            }
        } else if let Some(s) = params.get("level").and_then(Value::as_str) {
            for part in s.split(',') {
                if !part.trim().is_empty() {
                    levels.push(part.trim().to_string());
                }
            }
        }
        let limit = params.get("limit").and_then(Value::as_u64);
        let levels_opt = if levels.is_empty() {
            None
        } else {
            Some(levels.as_slice())
        };
        let res = self.call_browser(|c| c.get_dev_logs(tab_id, filter, levels_opt, limit, clear))?;
        let logs = res
            .get("logs")
            .and_then(Value::as_array)
            .cloned()
            .unwrap_or_default();
        let total = res
            .get("total")
            .and_then(Value::as_u64)
            .unwrap_or(logs.len() as u64);
        let cleared = res
            .get("cleared")
            .and_then(Value::as_bool)
            .unwrap_or(clear);
        let text = if clear {
            format!("Console logs cleared on tab:{tab_id}")
        } else {
            Self::format_console_logs_text(tab_id, &logs, total)
        };
        let mut out = serde_json::Map::new();
        out.insert("ok".into(), json!(true));
        out.insert("surface".into(), json!(format!("tab:{tab_id}")));
        out.insert("logs".into(), json!(logs));
        out.insert("total".into(), json!(total));
        if cleared {
            out.insert("cleared".into(), json!(true));
        }
        out.insert("text".into(), json!(text));
        Ok(Value::Object(out))
    }

    fn ax_picker_next(&self, params: &Value) -> Result<Value, AxError> {
        let Some(ref sock) = self.internal_wayland_sock else {
            return Err(AxError::new(
                AxErrorCode::BackgroundUnavailable,
                "Wayland daemon is unavailable",
            ));
        };
        let paths = params
            .get("paths")
            .and_then(Value::as_array)
            .ok_or_else(|| AxError::new(AxErrorCode::InvalidArgs, "ax/picker_next requires paths"))?;
        let strs: Vec<&str> = paths.iter().filter_map(Value::as_str).collect();
        if strs.is_empty() {
            return Err(AxError::new(
                AxErrorCode::InvalidArgs,
                "ax/picker_next requires non-empty paths",
            ));
        }
        let line = format!("picker next {}", strs.join(" "));
        let reply = send_wayland_ctl_line(sock, &line)
            .map_err(|e| AxError::new(AxErrorCode::BackgroundUnavailable, e))?;
        if let Some(err) = reply.strip_prefix("err ") {
            return Err(AxError::new(AxErrorCode::NotActionable, err.trim()));
        }
        Ok(json!({ "ok": true, "queued": strs }))
    }

    fn dispatch_request(self: &Arc<Self>, req: &Value) -> Value {
        let id = req.get("id").cloned().unwrap_or(Value::Null);
        let Some(method) = req.get("method").and_then(Value::as_str) else {
            return json!({
                "jsonrpc": "2.0",
                "id": Value::Null,
                "error": { "code": -32600, "message": "Invalid Request" },
            });
        };
        let params = req.get("params").cloned().unwrap_or_else(|| json!({}));

        // Legacy WayluseComputerUseIPC-1 requests: forward verbatim to internal wayland-use socket.
        if (method == "ping" || method == "request")
            && params.get("clientApiVersion").and_then(Value::as_str) == Some(LEGACY_API_VERSION)
        {
            if let Some(ref sock) = self.internal_wayland_sock {
                match forward_wayland_rpc(sock, req) {
                    Ok(v) => return v,
                    Err(e) => {
                        return json!({
                            "jsonrpc": "2.0",
                            "id": id,
                            "error": { "code": -32000, "message": e },
                        });
                    }
                }
            }
            if method == "ping" {
                return json!({
                    "jsonrpc": "2.0",
                    "id": id,
                    "result": { "serverApiVersion": LEGACY_API_VERSION },
                });
            }
            return json!({
                "jsonrpc": "2.0",
                "id": id,
                "error": { "code": -32000, "message": "Wayland proxy is disabled (--no-wayland)" },
            });
        }

        let result: Result<Value, (i32, String, Option<Value>)> = match method {
            "mcp/message" => match params.get("message").and_then(Value::as_str) {
                Some(message) if message.len() <= wayluse_mcp::MAX_MESSAGE_BYTES => {
                    Ok(self.handle_mcp(message.as_bytes()).unwrap_or(Value::Null))
                }
                _ => Err((-32602, "Expected an MCP message of at most 64 KiB".into(), None)),
            },
            "wayluse/hello" => {
                let browser_connected = self.ensure_browser().is_ok();
                let (atspi_available, atspi_backend) = self.atspi.backend_status();
                Ok(json!({
                    "version": DAEMON_VERSION,
                    "waylandAvailable": self.internal_wayland_sock.is_some(),
                    "browserConnected": browser_connected,
                    "atspiAvailable": atspi_available,
                    "atspiBackend": atspi_backend,
                    "socketPath": self.config.socket_path.to_string_lossy(),
                    "browserSocketPath": self.browser_socket_path.to_string_lossy(),
                }))
            }
            "wayluse/command" => {
                let line = params.get("line").and_then(Value::as_str).unwrap_or("");
                if let Some(ref sock) = self.internal_wayland_sock {
                    match send_wayland_ctl_line(sock, line) {
                        Ok(out) => {
                            if let Some(msg) = out.strip_prefix("err ") {
                                Err((-32000, msg.trim_end_matches('\n').to_string(), None))
                            } else {
                                Ok(json!({ "output": out }))
                            }
                        }
                        Err(e) => Err((-32000, e, None)),
                    }
                } else {
                    Err((
                        -32000,
                        "Wayland proxy is unavailable in headless/no-wayland mode".to_string(),
                        None,
                    ))
                }
            }
            "browser/status" => match self.ensure_browser() {
                Ok(client) => {
                    let info = client.get_info().ok();
                    Ok(json!({
                        "connected": true,
                        "socketPath": self.browser_socket_path.to_string_lossy(),
                        "info": info,
                    }))
                }
                Err(e) => Ok(json!({
                    "connected": false,
                    "socketPath": self.browser_socket_path.to_string_lossy(),
                    "error": e.message,
                })),
            },
            "browser/request" => {
                let b_method = params.get("method").and_then(Value::as_str).unwrap_or("");
                let b_params = params.get("params").cloned().unwrap_or_else(|| json!({}));
                let include_session = params
                    .get("includeSession")
                    .and_then(Value::as_bool)
                    .unwrap_or(true);
                self.call_browser(|c| c.request(b_method, b_params.clone(), include_session))
                    .map_err(|e| (-32000, e.message.clone(), Some(e.to_json())))
            }
            "browser/command" => {
                let cmd = params.get("command").cloned().unwrap_or_else(|| params.clone());
                self.call_browser(|c| c.send_command(cmd.clone()))
                    .map_err(|e| (-32000, e.message.clone(), Some(e.to_json())))
            }
            "ax/surfaces" => self
                .ax_surfaces()
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/open" => self
                .ax_open(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/snapshot" => self
                .ax_snapshot(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/click" => self
                .ax_click(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/fill" => self
                .ax_fill(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/type" | "ax/paste" => self
                .ax_type_or_paste(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/press" => self
                .ax_press(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/select" => self
                .ax_select(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/scroll" => self
                .ax_scroll(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/drag" => self
                .ax_drag(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/action" => self
                .ax_action(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/dialog" => self
                .ax_dialog(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/network" => self
                .ax_network(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/console" => self
                .ax_console(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/picker_next" => self
                .ax_picker_next(&params)
                .map_err(|e| (-32000, e.message.clone(), Some(e.to_json()))),
            "ax/batch" => {
                let steps = params
                    .get("steps")
                    .and_then(Value::as_array)
                    .cloned()
                    .unwrap_or_default();
                let mut results = Vec::new();
                let mut batch_err: Option<(i32, String, Option<Value>)> = None;
                for step in steps {
                    let sub_method = step.get("method").and_then(Value::as_str).unwrap_or("");
                    let sub_params = step.get("params").cloned().unwrap_or_else(|| json!({}));
                    let sub_req = json!({
                        "jsonrpc": "2.0",
                        "id": 1,
                        "method": sub_method,
                        "params": sub_params,
                    });
                    let sub_res = self.dispatch_request(&sub_req);
                    if let Some(err) = sub_res.get("error") {
                        batch_err = Some((
                            err.get("code").and_then(Value::as_i64).unwrap_or(-32000) as i32,
                            err.get("message")
                                .and_then(Value::as_str)
                                .unwrap_or("batch step failed")
                                .to_string(),
                            err.get("data").cloned(),
                        ));
                        break;
                    }
                    results.push(sub_res.get("result").cloned().unwrap_or(Value::Null));
                }
                match batch_err {
                    Some(e) => Err(e),
                    None => Ok(json!({ "ok": true, "results": results })),
                }
            }
            _ => Err((-32601, format!("Method not found: {method}"), None)),
        };

        match result {
            Ok(res) => json!({ "jsonrpc": "2.0", "id": id, "result": res }),
            Err((code, msg, data)) => {
                let mut err_obj = json!({ "code": code, "message": msg });
                if let Some(d) = data
                    && let Some(m) = err_obj.as_object_mut()
                {
                    m.insert("data".into(), d);
                }
                json!({ "jsonrpc": "2.0", "id": id, "error": err_obj })
            }
        }
    }
}

struct CleanupSocket(PathBuf);
impl Drop for CleanupSocket {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.0);
    }
}

pub fn run_daemon(config: DaemonConfig) -> Result<(), String> {
    run_daemon_with_ready(config, None)
}

pub fn run_daemon_with_ready(
    config: DaemonConfig,
    ready_tx: Option<mpsc::Sender<PathBuf>>,
) -> Result<(), String> {
    run_daemon_with_options(config, ready_tx, None, None)
}

fn run_daemon_with_options(
    config: DaemonConfig,
    ready_tx: Option<mpsc::Sender<PathBuf>>,
    mcp_port: Option<NonZeroU16>,
    tokens: Option<crate::mcp_tokens::TokenStore>,
) -> Result<(), String> {
    let mcp_listener = mcp_port
        .map(|port| {
            TcpListener::bind((Ipv4Addr::LOCALHOST, port.get()))
                .and_then(|listener| {
                    listener.set_nonblocking(true)?;
                    Ok(listener)
                })
                .map_err(|err| format!("failed to listen on 127.0.0.1:{port} for MCP: {err}"))
        })
        .transpose()?;
    let (wayland_exit_tx, wayland_exit_rx) = if mcp_listener.is_some() {
        let (tx, rx) = tokio::sync::oneshot::channel();
        (Some(tx), Some(rx))
    } else {
        (None, None)
    };

    if let Some(parent) = config.socket_path.parent() {
        fs::create_dir_all(parent)
            .map_err(|e| format!("failed creating socket dir {}: {e}", parent.display()))?;
    }
    if config.socket_path.exists() {
        if UnixStream::connect(&config.socket_path).is_ok() {
            return Err(format!(
                "wayluse daemon socket {} is already active",
                config.socket_path.display()
            ));
        }
        let _ = fs::remove_file(&config.socket_path);
    }

    let mut wayland_handle: Option<thread::JoinHandle<i32>> = None;
    let mut stop_notify = None;
    let internal_ctl_sock = if config.no_wayland {
        None
    } else if env::var_os("XDG_RUNTIME_DIR").is_some_and(|v| !v.is_empty()) {
        let mut wl_sock = config.socket_path.clone();
        wl_sock.set_extension("wl.ctl");
        if wl_sock == config.socket_path {
            wl_sock = PathBuf::from(format!("{}.wl.ctl", config.socket_path.display()));
        }
        let _ = fs::remove_file(&wl_sock);
        let (stop_read, stop_write) = UnixStream::pair()
            .map_err(|err| format!("failed to create stop notification socket: {err}"))?;
        stop_write
            .set_nonblocking(true)
            .map_err(|err| format!("failed to configure stop notification: {err}"))?;
        stop_notify = Some((stop_read, stop_write));
        match spawn_wayland_thread_with_exit(
            config.name.clone(),
            wl_sock.clone(),
            config.wayland_args.clone(),
            wayland_exit_tx,
        ) {
            Ok(handle) => {
                wayland_handle = Some(handle);
                Some(wl_sock)
            }
            Err(err) => {
                eprintln!("wayluse-daemon: starting without Wayland proxy: {err}");
                None
            }
        }
    } else {
        eprintln!("wayluse-daemon: XDG_RUNTIME_DIR unset; starting in browser/AX-only mode");
        None
    };

    let listener = UnixListener::bind(&config.socket_path).map_err(|e| {
        format!(
            "failed to bind daemon socket {}: {e}",
            config.socket_path.display()
        )
    })?;
    let _cleanup = CleanupSocket(config.socket_path.clone());
    eprintln!(
        "wayluse-daemon: listening on {} (browser={})",
        config.socket_path.display(),
        config.browser_socket_path.display()
    );
    if let Some(tx) = ready_tx {
        let _ = tx.send(config.socket_path.clone());
    }

    let daemon_socket_path = config.socket_path.clone();
    let state = DaemonState::new(config, internal_ctl_sock.clone());
    let shutdown = Arc::new(AtomicBool::new(false));

    let stop_monitor = if let Some((mut stop_read, mut stop_write)) = stop_notify {
        set_wayland_stop_notify_fd(stop_write.as_raw_fd());
        let shutdown_notify = Arc::clone(&shutdown);
        let wake_path = daemon_socket_path.clone();
        let wl_sock = internal_ctl_sock.clone();
        if wayland_stopped() {
            let _ = stop_write.write(&[0]);
        }
        let handle = thread::Builder::new()
            .name("daemon-stop-notify".into())
            .spawn(move || {
                let mut byte = [0u8; 1];
                if stop_read.read_exact(&mut byte).is_ok() {
                    shutdown_notify.store(true, Ordering::SeqCst);
                    if let Some(ref sock) = wl_sock {
                        let _ = UnixStream::connect(sock);
                    }
                    let _ = UnixStream::connect(wake_path);
                }
            })
            .map_err(|err| {
                set_wayland_stop_notify_fd(-1);
                format!("failed to spawn stop notification thread: {err}")
            })?;
        Some((stop_write, handle))
    } else {
        None
    };

    let result = if let Some(mcp_listener) = mcp_listener {
        let exit = wayland_exit_rx.filter(|_| wayland_handle.is_some());
        crate::mcp_http::run(listener, mcp_listener, exit, state, tokens)
            .map_err(|err| format!("MCP event loop: {err}"))
    } else {
        let monitor = wayland_handle.take().map(|handle| {
            let shutdown_notify = Arc::clone(&shutdown);
            let wake_path = daemon_socket_path;
            thread::spawn(move || {
                let _ = handle.join();
                shutdown_notify.store(true, Ordering::SeqCst);
                let _ = UnixStream::connect(wake_path);
            })
        });
        while !shutdown.load(Ordering::SeqCst) {
            match listener.accept() {
                Ok((stream, _)) => {
                    if shutdown.load(Ordering::SeqCst) {
                        break;
                    }
                    accept_unix(stream, &state);
                }
                Err(err) if err.kind() == io::ErrorKind::Interrupted => continue,
                Err(_) => break,
            }
        }
        if let Some(monitor) = monitor {
            let _ = monitor.join();
        }
        Ok(())
    };

    if result.is_ok() && let Some(handle) = wayland_handle {
        let _ = handle.join();
    }
    if let Some((stop_write, handle)) = stop_monitor {
        set_wayland_stop_notify_fd(-1);
        let _ = stop_write.shutdown(Shutdown::Write);
        let _ = handle.join();
    }
    result
}

pub(crate) fn accept_unix(stream: UnixStream, state: &Arc<DaemonState>) {
    let _ = stream.set_nonblocking(false);
    let state = Arc::clone(state);
    thread::spawn(move || handle_client(stream, state));
}

fn read_raw_frame<R: Read>(r: &mut R) -> io::Result<Option<Vec<u8>>> {
    let mut header = [0u8; 4];
    let mut read_so_far = 0;
    while read_so_far < 4 {
        match r.read(&mut header[read_so_far..]) {
            Ok(0) => {
                if read_so_far == 0 {
                    return Ok(None);
                }
                return Err(io::Error::new(
                    io::ErrorKind::UnexpectedEof,
                    "truncated 4-byte frame header",
                ));
            }
            Ok(n) => read_so_far += n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(e),
        }
    }
    let len = u32::from_le_bytes(header) as usize;
    if len == 0 || len > MAX_FRAME_BYTES {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            format!("invalid frame length: {len}"),
        ));
    }
    let mut body = vec![0u8; len];
    r.read_exact(&mut body)?;
    Ok(Some(body))
}

fn is_legacy_ipc_request(msg: &Value) -> bool {
    let method = msg.get("method").and_then(Value::as_str);
    matches!(method, Some("ping" | "request"))
        && msg
            .get("params")
            .and_then(|p| p.get("clientApiVersion"))
            .and_then(Value::as_str)
            == Some(LEGACY_API_VERSION)
}

fn handle_client(stream: UnixStream, state: Arc<DaemonState>) {
    let Ok(writer_stream) = stream.try_clone() else {
        return;
    };
    let (tx, rx) = mpsc::channel::<Value>();
    let sub_id = state.next_sub_id.fetch_add(1, Ordering::Relaxed);
    if let Ok(mut subs) = state.subscribers.lock() {
        subs.insert(sub_id, tx.clone());
    }

    // Dedicated writer thread serializing both RPC responses and pushed notifications.
    let writer_handle = thread::Builder::new()
        .name("daemon-client-writer".into())
        .spawn(move || {
            let mut w = writer_stream;
            while let Ok(msg) = rx.recv() {
                let Ok(bytes) = encode_frame(&msg) else {
                    continue;
                };
                if w.write_all(&bytes).is_err() || w.flush().is_err() {
                    break;
                }
            }
        })
        .ok();

    let mut reader = BufReader::new(stream);
    while let Ok(Some(body)) = read_raw_frame(&mut reader) {
        let msg: Value = match serde_json::from_slice(&body) {
            Ok(v) => v,
            Err(_) => {
                let _ = tx.send(json!({
                    "jsonrpc": "2.0",
                    "id": Value::Null,
                    "error": { "code": -32700, "message": "Parse error" },
                }));
                break;
            }
        };
        let one_shot = is_legacy_ipc_request(&msg);
        let reply = state.dispatch_request(&msg);
        if tx.send(reply).is_err() || one_shot {
            break;
        }
    }

    if let Ok(mut subs) = state.subscribers.lock() {
        subs.remove(&sub_id);
    }
    drop(tx);
    if let Some(h) = writer_handle {
        let _ = h.join();
    }
}

pub fn run_daemon_cli(args: &[String]) -> i32 {
    let mut cfg = DaemonConfig::default();
    let mut explicit_socket: Option<PathBuf> = None;
    let mut mcp_port = None;
    let mut token_path = None;

    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--socket" | "-s" => {
                if i + 1 >= args.len() {
                    eprintln!("wayluse daemon: --socket requires a path");
                    return 2;
                }
                explicit_socket = Some(PathBuf::from(&args[i + 1]));
                i += 2;
            }
            "-n" | "--name" => {
                if i + 1 >= args.len() {
                    eprintln!("wayluse daemon: -n requires a name");
                    return 2;
                }
                cfg.name = args[i + 1].clone();
                i += 2;
            }
            "--browser-socket" => {
                if i + 1 >= args.len() {
                    eprintln!("wayluse daemon: --browser-socket requires a path");
                    return 2;
                }
                cfg.browser_socket_path = PathBuf::from(&args[i + 1]);
                i += 2;
            }
            "--atspi-bus" => {
                if i + 1 >= args.len() {
                    eprintln!("wayluse daemon: --atspi-bus requires an address");
                    return 2;
                }
                cfg.atspi_bus_address = Some(args[i + 1].clone());
                i += 2;
            }
            "--mcp" => {
                let Some(port) = args.get(i + 1).and_then(|arg| arg.parse::<NonZeroU16>().ok())
                else {
                    eprintln!("wayluse daemon: --mcp requires a port from 1 to 65535");
                    return 2;
                };
                mcp_port = Some(port);
                i += 2;
            }
            "--mcp-token-store" => {
                let Some(path) = args.get(i + 1) else {
                    eprintln!("wayluse daemon: --mcp-token-store requires a directory");
                    return 2;
                };
                token_path = Some(PathBuf::from(path));
                i += 2;
            }
            "--no-atspi" => {
                cfg.no_atspi = true;
                i += 1;
            }
            "--no-wayland" => {
                cfg.no_wayland = true;
                i += 1;
            }
            "--help" | "-h" => {
                eprintln!(
                    "usage: wayluse daemon [-n <name>] [--socket <path>] [--browser-socket <path>] [--atspi-bus <addr>] [--no-atspi] [--no-wayland] [--mcp <port> [--mcp-token-store <directory>]] [wayland-use flags...]"
                );
                return 0;
            }
            "--" => {
                cfg.wayland_args.extend(args[i + 1..].iter().cloned());
                break;
            }
            other => {
                cfg.wayland_args.push(other.to_string());
                i += 1;
            }
        }
    }

    cfg.socket_path =
        explicit_socket.unwrap_or_else(|| default_daemon_socket_path(Some(&cfg.name)));

    if token_path.is_some() && mcp_port.is_none() {
        eprintln!("wayluse daemon: --mcp-token-store requires --mcp");
        return 2;
    }
    let tokens = match token_path.as_deref().map(crate::mcp_tokens::TokenStore::open).transpose() {
        Ok(tokens) => tokens,
        Err(err) => {
            eprintln!("wayluse daemon: cannot open MCP token store: {err}");
            return 2;
        }
    };
    match run_daemon_with_options(cfg, None, mcp_port, tokens) {
        Ok(()) => 0,
        Err(err) => {
            eprintln!("wayluse daemon: {err}");
            1
        }
    }
}
