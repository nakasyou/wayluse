use browser_extension_client::ax::{AxBounds, AxError, AxErrorCode, UnifiedAxNode};
use std::ffi::{CStr, CString};
use std::os::raw::{c_char, c_double, c_int, c_uint};
use std::ptr;
use std::sync::Mutex;

#[repr(C)]
struct AtspiClientOpaque {
    _private: [u8; 0],
}

#[repr(C)]
#[derive(Clone, Copy)]
struct AtspiRect {
    x: i32,
    y: i32,
    width: i32,
    height: i32,
}

#[repr(C)]
struct AtspiNodeC {
    id: *mut c_char,
    role: c_uint,
    bus_name: *mut c_char,
    path: *mut c_char,
    name: *mut c_char,
    description: *mut c_char,
    value: *mut c_char,
    states: *mut c_uint,
    nstates: usize,
    cap_states: usize,
    actions: *mut *mut c_char,
    nactions: usize,
    cap_actions: usize,
    children: *mut *mut AtspiNodeC,
    nchildren: usize,
    cap_children: usize,
    role_name: *mut c_char,
    bounds: AtspiRect,
    has_bounds: c_int,
}

#[repr(C)]
struct AtspiAppInfoC {
    bus_name: *mut c_char,
    path: *mut c_char,
    name: *mut c_char,
    pid: u32,
}

#[repr(C)]
struct AtspiAppListC {
    apps: *mut AtspiAppInfoC,
    count: usize,
}

#[repr(C)]
struct AtspiWalkOptsC {
    max_nodes: usize,
    max_depth: usize,
    prune_web_documents: c_int,
}

unsafe extern "C" {
    fn atspi_client_connect(bus_addr: *const c_char) -> *mut AtspiClientOpaque;
    fn atspi_client_free(client: *mut AtspiClientOpaque);
    fn atspi_client_backend(client: *const AtspiClientOpaque) -> *const c_char;
    fn atspi_client_list_apps(
        client: *mut AtspiClientOpaque,
        out_list: *mut AtspiAppListC,
    ) -> c_uint;
    fn atspi_app_list_free(list: *mut AtspiAppListC);
    fn atspi_client_snapshot_window(
        client: *mut AtspiClientOpaque,
        pid: u32,
        app_id: *const c_char,
        title: *const c_char,
        opts: *const AtspiWalkOptsC,
        out_root: *mut *mut AtspiNodeC,
    ) -> c_uint;
    fn atspi_client_do_action(
        client: *mut AtspiClientOpaque,
        bus_name: *const c_char,
        path: *const c_char,
        action_name: *const c_char,
    ) -> c_uint;
    fn atspi_client_set_text(
        client: *mut AtspiClientOpaque,
        bus_name: *const c_char,
        path: *const c_char,
        text: *const c_char,
    ) -> c_uint;
    fn atspi_client_set_value(
        client: *mut AtspiClientOpaque,
        bus_name: *const c_char,
        path: *const c_char,
        value: c_double,
    ) -> c_uint;
    fn atspi_client_grab_focus(
        client: *mut AtspiClientOpaque,
        bus_name: *const c_char,
        path: *const c_char,
    ) -> c_uint;
    fn atspi_client_select_child(
        client: *mut AtspiClientOpaque,
        bus_name: *const c_char,
        path: *const c_char,
        child_index: i32,
    ) -> c_uint;
    fn atspi_client_get_extents(
        client: *mut AtspiClientOpaque,
        bus_name: *const c_char,
        path: *const c_char,
        out_rect: *mut AtspiRect,
    ) -> c_uint;
    fn atspi_node_free(node: *mut AtspiNodeC);
    fn atspi_role_name(role: c_uint) -> *const c_char;
    fn atspi_state_name(state: c_uint) -> *const c_char;
    fn atspi_err_message(err: c_uint) -> *const c_char;
}

const ATSPI_OK: c_uint = 0;
const ATSPI_ERR_UNAVAILABLE: c_uint = 1;
const ATSPI_ERR_TIMEOUT: c_uint = 2;
const ATSPI_ERR_NOT_FOUND: c_uint = 3;

struct SendClient(*mut AtspiClientOpaque);
unsafe impl Send for SendClient {}

impl Drop for SendClient {
    fn drop(&mut self) {
        if !self.0.is_null() {
            unsafe { atspi_client_free(self.0) };
            self.0 = ptr::null_mut();
        }
    }
}

#[derive(Debug, Clone)]
pub struct AtspiAppSummary {
    pub bus_name: String,
    pub path: String,
    pub name: String,
    pub pid: u32,
}

pub fn parse_atspi_native_id(native_id: &str) -> Option<(&str, &str)> {
    let rest = native_id.strip_prefix("atspi:")?;
    let (bus, path) = rest.split_once('|')?;
    if bus.is_empty() || path.is_empty() {
        return None;
    }
    Some((bus, path))
}

unsafe fn cstr_opt(p: *const c_char) -> Option<String> {
    if p.is_null() {
        return None;
    }
    let s = unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned();
    if s.is_empty() { None } else { Some(s) }
}

fn map_atspi_err(code: c_uint, context: &str) -> AxError {
    let msg = unsafe {
        cstr_opt(atspi_err_message(code)).unwrap_or_else(|| format!("AT-SPI error {code}"))
    };
    let ax_code = match code {
        ATSPI_ERR_UNAVAILABLE => AxErrorCode::BackgroundUnavailable,
        ATSPI_ERR_NOT_FOUND => AxErrorCode::SurfaceNotFound,
        _ => AxErrorCode::NotActionable,
    };
    AxError::new(ax_code, format!("{context}: {msg}"))
}

fn convert_node(raw: &AtspiNodeC, geom_offset: (i32, i32)) -> UnifiedAxNode {
    let enum_role = unsafe { cstr_opt(atspi_role_name(raw.role)) };
    let role_raw = match enum_role.as_deref() {
        Some("unknown") | None => unsafe { cstr_opt(raw.role_name) }
            .map(|r| r.to_ascii_lowercase().replace([' ', '-'], "_"))
            .unwrap_or_else(|| "unknown".to_string()),
        Some(other) => other.to_string(),
    };
    let role = match role_raw.as_str() {
        "document_web" | "web_document" => "web_document".to_string(),
        other => other.to_string(),
    };

    let name = unsafe { cstr_opt(raw.name) };
    let value = unsafe { cstr_opt(raw.value) };
    let description = unsafe { cstr_opt(raw.description) };

    let mut states = Vec::new();
    if !raw.states.is_null() && raw.nstates > 0 {
        let slice = unsafe { std::slice::from_raw_parts(raw.states, raw.nstates) };
        for &st in slice {
            if let Some(sn) = unsafe { cstr_opt(atspi_state_name(st)) }
                && sn != "invalid"
            {
                states.push(sn);
            }
        }
    }

    let mut actions = Vec::new();
    if !raw.actions.is_null() && raw.nactions > 0 {
        let slice = unsafe { std::slice::from_raw_parts(raw.actions, raw.nactions) };
        for &ap in slice {
            if let Some(act) = unsafe { cstr_opt(ap) } {
                actions.push(act);
            }
        }
    }

    let bounds = if raw.has_bounds != 0 && (raw.bounds.width > 0 || raw.bounds.height > 0) {
        Some(AxBounds {
            x: (raw.bounds.x + geom_offset.0) as f64,
            y: (raw.bounds.y + geom_offset.1) as f64,
            width: raw.bounds.width as f64,
            height: raw.bounds.height as f64,
        })
    } else {
        None
    };

    let bus_name = unsafe { cstr_opt(raw.bus_name) };
    let obj_path = unsafe { cstr_opt(raw.path) };
    let native_id = match (bus_name, obj_path) {
        (Some(b), Some(p)) => Some(format!("atspi:{b}|{p}")),
        _ => None,
    };

    let mut children = Vec::new();
    if !raw.children.is_null() && raw.nchildren > 0 {
        let slice = unsafe { std::slice::from_raw_parts(raw.children, raw.nchildren) };
        for &cp in slice {
            if !cp.is_null() {
                children.push(convert_node(unsafe { &*cp }, geom_offset));
            }
        }
    }

    UnifiedAxNode {
        ref_id: None,
        role,
        name,
        value,
        description,
        level: None,
        bounds,
        states,
        actions,
        subsurface: None,
        frame_id: None,
        backend_dom_node_id: None,
        native_id,
        children,
        omitted_children: None,
        diff: None,
    }
}

pub struct AtspiBridge {
    bus_addr: Option<String>,
    disabled: bool,
    client: Mutex<Option<SendClient>>,
}

impl AtspiBridge {
    pub fn new(bus_addr: Option<String>, disabled: bool) -> Self {
        Self {
            bus_addr,
            disabled,
            client: Mutex::new(None),
        }
    }

    fn connect_fresh(&self) -> Result<SendClient, AxError> {
        if self.disabled {
            return Err(AxError::new(
                AxErrorCode::BackgroundUnavailable,
                "AT-SPI is disabled (--no-atspi)",
            ));
        }
        let c_addr = match self.bus_addr.as_deref().filter(|s| !s.is_empty()) {
            Some(a) => Some(
                CString::new(a)
                    .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI bus address"))?,
            ),
            None => None,
        };
        let ptr = unsafe {
            atspi_client_connect(c_addr.as_ref().map_or(ptr::null(), |s| s.as_ptr()))
        };
        if ptr.is_null() {
            return Err(AxError::new(
                AxErrorCode::BackgroundUnavailable,
                "failed allocating AT-SPI client",
            ));
        }
        let backend = unsafe { cstr_opt(atspi_client_backend(ptr)) }.unwrap_or_default();
        if backend != "dbus" {
            unsafe { atspi_client_free(ptr) };
            return Err(AxError::new(
                AxErrorCode::BackgroundUnavailable,
                "AT-SPI bus unavailable",
            ));
        }
        Ok(SendClient(ptr))
    }

    fn with_client<F, R>(&self, mut op: F) -> Result<R, AxError>
    where
        F: FnMut(*mut AtspiClientOpaque) -> Result<R, (c_uint, AxError)>,
    {
        let mut guard = self
            .client
            .lock()
            .map_err(|_| AxError::new(AxErrorCode::BackgroundUnavailable, "AT-SPI lock poisoned"))?;
        if guard.is_none() {
            *guard = Some(self.connect_fresh()?);
        }
        let raw_ptr = guard.as_ref().unwrap().0;
        match op(raw_ptr) {
            Ok(v) => Ok(v),
            Err((code, _err)) if code == ATSPI_ERR_UNAVAILABLE || code == ATSPI_ERR_TIMEOUT => {
                *guard = None;
                let fresh = self.connect_fresh()?;
                *guard = Some(fresh);
                let retry_ptr = guard.as_ref().unwrap().0;
                op(retry_ptr).map_err(|(_, e)| e)
            }
            Err((_, err)) => Err(err),
        }
    }

    pub fn backend_status(&self) -> (bool, &'static str) {
        if self.disabled {
            return (false, "disabled");
        }
        match self.with_client(|_| Ok(())) {
            Ok(()) => (true, "dbus"),
            Err(_) => (false, "unavailable"),
        }
    }

    pub fn list_apps(&self) -> Result<Vec<AtspiAppSummary>, AxError> {
        self.with_client(|cli| {
            let mut list = AtspiAppListC {
                apps: ptr::null_mut(),
                count: 0,
            };
            let code = unsafe { atspi_client_list_apps(cli, &mut list) };
            if code != ATSPI_OK {
                return Err((code, map_atspi_err(code, "AT-SPI list_apps failed")));
            }
            let mut out = Vec::with_capacity(list.count);
            if !list.apps.is_null() && list.count > 0 {
                let slice = unsafe { std::slice::from_raw_parts(list.apps, list.count) };
                for item in slice {
                    out.push(AtspiAppSummary {
                        bus_name: unsafe { cstr_opt(item.bus_name) }.unwrap_or_default(),
                        path: unsafe { cstr_opt(item.path) }.unwrap_or_default(),
                        name: unsafe { cstr_opt(item.name) }.unwrap_or_default(),
                        pid: item.pid,
                    });
                }
            }
            unsafe { atspi_app_list_free(&mut list) };
            Ok(out)
        })
    }

    pub fn snapshot_window(
        &self,
        pid: u32,
        app_id: &str,
        title: &str,
        geom_offset: (i32, i32),
        prune_web: bool,
    ) -> Result<UnifiedAxNode, AxError> {
        let c_app = CString::new(app_id)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid app_id"))?;
        let c_title = CString::new(title)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid window title"))?;
        let opts = AtspiWalkOptsC {
            max_nodes: 1024,
            max_depth: 24,
            prune_web_documents: if prune_web { 1 } else { 0 },
        };

        self.with_client(|cli| {
            let mut root: *mut AtspiNodeC = ptr::null_mut();
            let code = unsafe {
                atspi_client_snapshot_window(
                    cli,
                    pid,
                    c_app.as_ptr(),
                    c_title.as_ptr(),
                    &opts,
                    &mut root,
                )
            };
            if code != ATSPI_OK || root.is_null() {
                return Err((code, map_atspi_err(code, "AT-SPI snapshot_window failed")));
            }
            let unified = convert_node(unsafe { &*root }, geom_offset);
            unsafe { atspi_node_free(root) };
            Ok(unified)
        })
    }

    pub fn do_action(&self, bus_name: &str, path: &str, action: &str) -> Result<(), AxError> {
        let c_bus = CString::new(bus_name)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI bus name"))?;
        let c_path = CString::new(path)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI path"))?;
        let c_act = CString::new(action)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid action name"))?;
        self.with_client(|cli| {
            let code =
                unsafe { atspi_client_do_action(cli, c_bus.as_ptr(), c_path.as_ptr(), c_act.as_ptr()) };
            if code != ATSPI_OK {
                return Err((code, map_atspi_err(code, "AT-SPI DoAction failed")));
            }
            Ok(())
        })
    }

    pub fn set_text(&self, bus_name: &str, path: &str, text: &str) -> Result<(), AxError> {
        let c_bus = CString::new(bus_name)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI bus name"))?;
        let c_path = CString::new(path)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI path"))?;
        let c_text = CString::new(text)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid text"))?;
        self.with_client(|cli| {
            let code =
                unsafe { atspi_client_set_text(cli, c_bus.as_ptr(), c_path.as_ptr(), c_text.as_ptr()) };
            if code != ATSPI_OK {
                return Err((code, map_atspi_err(code, "AT-SPI SetTextContents failed")));
            }
            Ok(())
        })
    }

    pub fn set_value(&self, bus_name: &str, path: &str, value: f64) -> Result<(), AxError> {
        let c_bus = CString::new(bus_name)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI bus name"))?;
        let c_path = CString::new(path)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI path"))?;
        self.with_client(|cli| {
            let code =
                unsafe { atspi_client_set_value(cli, c_bus.as_ptr(), c_path.as_ptr(), value) };
            if code != ATSPI_OK {
                return Err((code, map_atspi_err(code, "AT-SPI SetValue failed")));
            }
            Ok(())
        })
    }

    pub fn grab_focus(&self, bus_name: &str, path: &str) -> Result<(), AxError> {
        let c_bus = CString::new(bus_name)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI bus name"))?;
        let c_path = CString::new(path)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI path"))?;
        self.with_client(|cli| {
            let code = unsafe { atspi_client_grab_focus(cli, c_bus.as_ptr(), c_path.as_ptr()) };
            if code != ATSPI_OK {
                return Err((code, map_atspi_err(code, "AT-SPI GrabFocus failed")));
            }
            Ok(())
        })
    }

    pub fn select_child(&self, bus_name: &str, path: &str, index: i32) -> Result<(), AxError> {
        let c_bus = CString::new(bus_name)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI bus name"))?;
        let c_path = CString::new(path)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI path"))?;
        self.with_client(|cli| {
            let code =
                unsafe { atspi_client_select_child(cli, c_bus.as_ptr(), c_path.as_ptr(), index) };
            if code != ATSPI_OK {
                return Err((code, map_atspi_err(code, "AT-SPI SelectChild failed")));
            }
            Ok(())
        })
    }

    pub fn get_extents(
        &self,
        bus_name: &str,
        path: &str,
        geom_offset: (i32, i32),
    ) -> Result<AxBounds, AxError> {
        let c_bus = CString::new(bus_name)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI bus name"))?;
        let c_path = CString::new(path)
            .map_err(|_| AxError::new(AxErrorCode::InvalidArgs, "invalid AT-SPI path"))?;
        self.with_client(|cli| {
            let mut rect = AtspiRect {
                x: 0,
                y: 0,
                width: 0,
                height: 0,
            };
            let code = unsafe {
                atspi_client_get_extents(cli, c_bus.as_ptr(), c_path.as_ptr(), &mut rect)
            };
            if code != ATSPI_OK || (rect.width <= 0 && rect.height <= 0) {
                return Err((code, map_atspi_err(code, "AT-SPI GetExtents failed")));
            }
            Ok(AxBounds {
                x: (rect.x + geom_offset.0) as f64,
                y: (rect.y + geom_offset.1) as f64,
                width: rect.width as f64,
                height: rect.height as f64,
            })
        })
    }
}
