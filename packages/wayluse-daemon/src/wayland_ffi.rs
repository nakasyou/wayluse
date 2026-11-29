use browser_extension_client::framing::{encode_frame, read_frame};
use serde_json::{Value, json};
use std::ffi::{CString, OsString, c_char, c_int};
use std::io::Write;
use std::os::unix::ffi::OsStrExt;
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::thread;
use std::time::Duration;

const LEGACY_API_VERSION: &str = "WayluseComputerUseIPC-1";

unsafe extern "C" {
    fn wayland_use_run(argc: c_int, argv: *mut *mut c_char) -> c_int;
    fn wayluse_c_stopped() -> c_int;
    fn wayluse_c_set_stop_notify_fd(fd: c_int);
}

pub fn wayland_stopped() -> bool {
    unsafe { wayluse_c_stopped() != 0 }
}

pub fn set_wayland_stop_notify_fd(fd: c_int) {
    unsafe { wayluse_c_set_stop_notify_fd(fd) }
}

pub fn run_legacy_cli(args: &[OsString]) -> i32 {
    let mut c_args: Vec<Vec<u8>> = args
        .iter()
        .map(|arg| CString::new(arg.as_bytes()).unwrap().into_bytes_with_nul())
        .collect();
    let argc = c_int::try_from(c_args.len()).expect("argument count exceeds C int");
    let mut argv: Vec<*mut c_char> = c_args.iter_mut().map(|arg| arg.as_mut_ptr().cast()).collect();
    argv.push(std::ptr::null_mut());
    unsafe { wayland_use_run(argc, argv.as_mut_ptr()) }
}

pub fn spawn_wayland_thread(
    name: String,
    internal_ctl_sock: PathBuf,
    extra_args: Vec<String>,
) -> Result<thread::JoinHandle<i32>, String> {
    spawn_wayland_thread_with_exit(name, internal_ctl_sock, extra_args, None)
}

pub(crate) fn spawn_wayland_thread_with_exit(
    name: String,
    internal_ctl_sock: PathBuf,
    extra_args: Vec<String>,
    notify_exit: Option<tokio::sync::oneshot::Sender<()>>,
) -> Result<thread::JoinHandle<i32>, String> {
    unsafe {
        std::env::set_var("WAYLUSE_INTERNAL_CTL_SOCK", &internal_ctl_sock);
    }

    let handle = thread::Builder::new()
        .name("wayland-use".into())
        .spawn(move || {
            let mut argv: Vec<OsString> = vec![
                OsString::from("wayluse"),
                OsString::from("daemon"),
                OsString::from("-n"),
                OsString::from(&name),
            ];
            for a in extra_args {
                argv.push(OsString::from(a));
            }
            let _notify_on_exit = notify_exit;
            run_legacy_cli(&argv)
        })
        .map_err(|e| format!("failed to spawn wayland-use thread: {e}"))?;

    for _ in 0..80 {
        if internal_ctl_sock.exists() && UnixStream::connect(&internal_ctl_sock).is_ok() {
            return Ok(handle);
        }
        if handle.is_finished() {
            return Err("internal wayland-use thread exited early".to_string());
        }
        thread::sleep(Duration::from_millis(25));
    }
    Err(format!(
        "timed out waiting for internal wayland-use control socket at {}",
        internal_ctl_sock.display()
    ))
}

pub fn forward_wayland_rpc(sock: &Path, request: &Value) -> Result<Value, String> {
    let mut stream = UnixStream::connect(sock)
        .map_err(|e| format!("failed to connect to internal wayland socket {}: {e}", sock.display()))?;
    let _ = stream.set_read_timeout(Some(Duration::from_secs(30)));
    let frame = encode_frame(request).map_err(|e| e.to_string())?;
    stream
        .write_all(&frame)
        .and_then(|()| stream.flush())
        .map_err(|e| format!("failed writing to internal wayland socket: {e}"))?;
    match read_frame(&mut stream) {
        Ok(Some(v)) => Ok(v),
        Ok(None) => Err("internal wayland socket closed without reply".to_string()),
        Err(e) => Err(format!("failed reading internal wayland reply: {e}")),
    }
}

pub fn send_wayland_ctl_line(sock: &Path, line: &str) -> Result<String, String> {
    let trimmed = line.trim_end_matches('\n');
    let req = if trimmed == "list" {
        json!({
            "jsonrpc": "2.0",
            "id": 1,
            "method": "request",
            "params": {
                "clientApiVersion": LEGACY_API_VERSION,
                "requestType": "WayluseIPCListWindowsRequest",
                "request": {},
            }
        })
    } else {
        let mut parts = trimmed.split(' ');
        let command = parts.next().unwrap_or_default();
        let arguments: Vec<&str> = if trimmed.is_empty() {
            Vec::new()
        } else {
            parts.collect()
        };
        json!({
            "jsonrpc": "2.0",
            "id": 1,
            "method": "request",
            "params": {
                "clientApiVersion": LEGACY_API_VERSION,
                "requestType": "WayluseIPCCommandRequest",
                "request": {
                    "command": command,
                    "arguments": arguments,
                }
            }
        })
    };

    let reply = forward_wayland_rpc(sock, &req)?;
    if let Some(err) = reply.get("error").and_then(|e| e.get("message")).and_then(Value::as_str) {
        return Ok(format!("err {err}\n"));
    }
    if let Some(out) = reply
        .get("result")
        .and_then(|r| r.get("output"))
        .and_then(Value::as_str)
    {
        return Ok(out.to_string());
    }
    Err(format!("unexpected internal wayland reply: {reply}"))
}
