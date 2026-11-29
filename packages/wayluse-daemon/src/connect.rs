use browser_extension_client::framing::{encode_frame, read_frame};
use serde_json::Value;
use std::env;
use std::io::{self, BufRead, BufReader, BufWriter, Write};
use std::os::unix::net::UnixStream;
use std::path::PathBuf;
use std::thread;

fn resolve_daemon_socket(explicit: Option<PathBuf>, name: Option<&str>) -> PathBuf {
    if let Some(p) = explicit {
        return p;
    }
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

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum ConnectFraming {
    Ndjson,
    Framed,
}

pub fn run_connect(sock_path: PathBuf, framing: ConnectFraming) -> Result<(), String> {
    let stream = UnixStream::connect(&sock_path)
        .map_err(|e| format!("failed to connect to daemon {}: {e}", sock_path.display()))?;
    let mut sock_reader = BufReader::new(
        stream
            .try_clone()
            .map_err(|e| format!("failed to clone daemon stream: {e}"))?,
    );
    let mut sock_writer = stream;

    // Socket -> stdout pump
    let reader_handle = thread::Builder::new()
        .name("wayluse-connect-out".into())
        .spawn(move || {
            let stdout = io::stdout();
            let mut out = BufWriter::new(stdout.lock());
            while let Ok(Some(msg)) = read_frame(&mut sock_reader) {
                match framing {
                    ConnectFraming::Ndjson => {
                        let Ok(line) = serde_json::to_string(&msg) else {
                            continue;
                        };
                        if out.write_all(line.as_bytes()).is_err()
                            || out.write_all(b"\n").is_err()
                            || out.flush().is_err()
                        {
                            break;
                        }
                    }
                    ConnectFraming::Framed => {
                        let Ok(bytes) = encode_frame(&msg) else {
                            continue;
                        };
                        if out.write_all(&bytes).is_err() || out.flush().is_err() {
                            break;
                        }
                    }
                }
            }
        })
        .map_err(|e| format!("failed to spawn stdout pump: {e}"))?;

    // stdin -> socket pump
    let stdin = io::stdin();
    let mut in_reader = BufReader::new(stdin.lock());
    match framing {
        ConnectFraming::Ndjson => {
            let mut line = String::new();
            loop {
                line.clear();
                match in_reader.read_line(&mut line) {
                    Ok(0) => break,
                    Ok(_) => {
                        let trimmed = line.trim();
                        if trimmed.is_empty() {
                            continue;
                        }
                        let msg: Value = match serde_json::from_str(trimmed) {
                            Ok(v) => v,
                            Err(err) => {
                                eprintln!("wayluse connect: invalid JSON on stdin: {err}");
                                continue;
                            }
                        };
                        let Ok(frame) = encode_frame(&msg) else {
                            continue;
                        };
                        if sock_writer.write_all(&frame).is_err() || sock_writer.flush().is_err() {
                            break;
                        }
                    }
                    Err(_) => break,
                }
            }
        }
        ConnectFraming::Framed => loop {
            match read_frame(&mut in_reader) {
                Ok(Some(msg)) => {
                    let Ok(frame) = encode_frame(&msg) else {
                        continue;
                    };
                    if sock_writer.write_all(&frame).is_err() || sock_writer.flush().is_err() {
                        break;
                    }
                }
                Ok(None) | Err(_) => break,
            }
        },
    }

    let _ = sock_writer.shutdown(std::net::Shutdown::Both);
    let _ = reader_handle.join();
    Ok(())
}

pub fn run_connect_cli(args: &[String]) -> i32 {
    let mut explicit_sock: Option<PathBuf> = None;
    let mut name: Option<String> = None;
    let mut framing = ConnectFraming::Ndjson;

    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--socket" | "-s" => {
                if i + 1 >= args.len() {
                    eprintln!("wayluse connect: --socket requires a path");
                    return 2;
                }
                explicit_sock = Some(PathBuf::from(&args[i + 1]));
                i += 2;
            }
            "--name" | "-n" => {
                if i + 1 >= args.len() {
                    eprintln!("wayluse connect: -n requires a name");
                    return 2;
                }
                name = Some(args[i + 1].clone());
                i += 2;
            }
            "--framing" => {
                if i + 1 >= args.len() {
                    eprintln!("wayluse connect: --framing requires ndjson or framed");
                    return 2;
                }
                framing = match args[i + 1].as_str() {
                    "ndjson" => ConnectFraming::Ndjson,
                    "framed" => ConnectFraming::Framed,
                    other => {
                        eprintln!("wayluse connect: unsupported framing {other:?}");
                        return 2;
                    }
                };
                i += 2;
            }
            "--help" | "-h" => {
                eprintln!(
                    "usage: wayluse connect [--socket <path>] [-n <name>] [--framing ndjson|framed]"
                );
                return 0;
            }
            other => {
                eprintln!("wayluse connect: unknown argument {other}");
                return 2;
            }
        }
    }

    let sock = resolve_daemon_socket(explicit_sock, name.as_deref());
    match run_connect(sock, framing) {
        Ok(()) => 0,
        Err(err) => {
            eprintln!("wayluse connect: {err}");
            1
        }
    }
}
