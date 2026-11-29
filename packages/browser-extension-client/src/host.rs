use crate::framing::{encode_frame, read_frame};
use serde_json::{Value, json};
use std::collections::HashMap;
use std::env;
use std::fs;
use std::io::{self, BufReader, BufWriter, Read, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::thread;

const HOST_PROTOCOL_VERSION: u32 = 2;
const HOST_VERSION: &str = "0.1.0";

pub fn default_socket_path() -> PathBuf {
    if let Some(override_path) = env::var_os("WAYLUSE_BROWSER_SOCK")
        && !override_path.is_empty()
    {
        return PathBuf::from(override_path);
    }
    let runtime = env::var_os("XDG_RUNTIME_DIR")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/tmp"));
    runtime.join("wayluse-browser").join("host.sock")
}

struct HostClients {
    next_id: u64,
    writers: HashMap<u64, Arc<Mutex<UnixStream>>>,
}

impl HostClients {
    fn new() -> Self {
        Self {
            next_id: 1,
            writers: HashMap::new(),
        }
    }

    fn insert(&mut self, stream: UnixStream) -> u64 {
        let id = self.next_id;
        self.next_id += 1;
        self.writers.insert(id, Arc::new(Mutex::new(stream)));
        id
    }

    fn remove(&mut self, id: u64) {
        self.writers.remove(&id);
    }

    fn count(&self) -> usize {
        self.writers.len()
    }

    fn broadcast(&mut self, msg: &Value) {
        let Ok(bytes) = encode_frame(msg) else {
            return;
        };
        let mut dead = Vec::new();
        for (&id, writer) in &self.writers {
            let ok = if let Ok(mut w) = writer.lock() {
                w.write_all(&bytes).and_then(|()| w.flush()).is_ok()
            } else {
                false
            };
            if !ok {
                dead.push(id);
            }
        }
        for id in dead {
            self.writers.remove(&id);
        }
    }
}

fn handle_local_method(
    method: &str,
    sock_path: &Path,
    clients: &Arc<Mutex<HostClients>>,
) -> Option<Value> {
    match method {
        "wayluseRuntime/hello" | "codexRuntime/hello" => Some(json!({
            "protocolVersion": HOST_PROTOCOL_VERSION,
            "version": HOST_VERSION,
        })),
        "wayluseRuntime/status" | "codexRuntime/status" => {
            let count = clients.lock().map(|c| c.count()).unwrap_or(0);
            Some(json!({
                "state": "ready",
                "socketPath": sock_path.to_string_lossy(),
                "clients": count,
            }))
        }
        _ => None,
    }
}

fn bind_socket(primary: &Path) -> io::Result<(UnixListener, PathBuf)> {
    let state_dir = primary
        .parent()
        .map(Path::to_path_buf)
        .unwrap_or_else(|| PathBuf::from("/tmp"));
    fs::create_dir_all(&state_dir)?;

    let target_path = if primary.exists() {
        match UnixStream::connect(primary) {
            Ok(_) => state_dir.join(format!("browser-{}.sock", std::process::id())),
            Err(_) => {
                let _ = fs::remove_file(primary);
                primary.to_path_buf()
            }
        }
    } else {
        primary.to_path_buf()
    };

    let listener = UnixListener::bind(&target_path)?;
    Ok((listener, target_path))
}

struct SocketCleanup(PathBuf);
impl Drop for SocketCleanup {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.0);
    }
}

/// Core native host loop parameterized by input/output streams for testability.
pub fn run_native_host_with_io<R, W>(
    ext_in: R,
    ext_out: W,
    sock_path: Option<PathBuf>,
) -> io::Result<()>
where
    R: Read + Send + 'static,
    W: Write + Send + 'static,
{
    let requested = sock_path.unwrap_or_else(default_socket_path);
    let (listener, bound_path) = bind_socket(&requested)?;
    let _cleanup = SocketCleanup(bound_path.clone());

    eprintln!(
        "wayluse-browser-host listening on {}",
        bound_path.display()
    );

    let clients = Arc::new(Mutex::new(HostClients::new()));
    let ext_writer = Arc::new(Mutex::new(BufWriter::new(ext_out)));

    // Accept loop for Unix socket clients -> extension stdout.
    let accept_clients = Arc::clone(&clients);
    let accept_ext_writer = Arc::clone(&ext_writer);
    let accept_sock_path = bound_path.clone();
    thread::spawn(move || {
        for stream in listener.incoming() {
            let Ok(stream) = stream else {
                break;
            };
            let Ok(writer_clone) = stream.try_clone() else {
                continue;
            };
            let client_id = accept_clients.lock().unwrap().insert(writer_clone);
            let c_clients = Arc::clone(&accept_clients);
            let c_ext_writer = Arc::clone(&accept_ext_writer);
            let c_sock_path = accept_sock_path.clone();

            thread::spawn(move || {
                let mut reader = BufReader::new(stream);
                while let Ok(Some(msg)) = read_frame(&mut reader) {
                    if let (Some(method), Some(id)) = (
                        msg.get("method").and_then(Value::as_str),
                        msg.get("id").filter(|v| !v.is_null()),
                    ) && let Some(result) = handle_local_method(method, &c_sock_path, &c_clients)
                    {
                        let reply = json!({
                            "jsonrpc": "2.0",
                            "id": id,
                            "result": result,
                        });
                        if let Ok(bytes) = encode_frame(&reply)
                            && let Ok(guard) = c_clients.lock()
                            && let Some(w) = guard.writers.get(&client_id).cloned()
                        {
                            drop(guard);
                            if let Ok(mut sock_w) = w.lock() {
                                let _ = sock_w.write_all(&bytes).and_then(|()| sock_w.flush());
                            }
                        }
                        continue;
                    }

                    if let Ok(bytes) = encode_frame(&msg)
                        && let Ok(mut out) = c_ext_writer.lock()
                    {
                        if out.write_all(&bytes).and_then(|()| out.flush()).is_err() {
                            break;
                        }
                    }
                }
                if let Ok(mut guard) = c_clients.lock() {
                    guard.remove(client_id);
                }
            });
        }
    });

    // Extension stdin -> fan out to all connected Unix socket clients.
    let mut reader = BufReader::new(ext_in);
    loop {
        match read_frame(&mut reader) {
            Ok(Some(msg)) => {
                if let Ok(mut guard) = clients.lock() {
                    guard.broadcast(&msg);
                }
            }
            Ok(None) => break,
            Err(err) => {
                eprintln!("wayluse-browser-host stdin read error: {err}");
                return Err(err);
            }
        }
    }

    Ok(())
}

pub fn run_native_host(sock_path: Option<PathBuf>) -> io::Result<()> {
    let stdin = io::stdin();
    let stdout = io::stdout();
    run_native_host_with_io(stdin, stdout, sock_path)
}

pub fn run_native_host_cli(args: &[String]) -> i32 {
    let mut sock_path: Option<PathBuf> = None;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--socket" | "-s" => {
                if i + 1 >= args.len() {
                    eprintln!("wayluse browser-host: --socket requires a path");
                    return 2;
                }
                sock_path = Some(PathBuf::from(&args[i + 1]));
                i += 2;
            }
            "--help" | "-h" => {
                eprintln!("usage: wayluse browser-host [--socket <path>]");
                return 0;
            }
            _ => i += 1,
        }
    }
    match run_native_host(sock_path) {
        Ok(()) => 0,
        Err(err) => {
            eprintln!("wayluse browser-host: {err}");
            1
        }
    }
}
