use crate::cli_client::daemon_rpc;
use crate::daemon::default_daemon_socket_path;
use serde_json::json;
use std::io::{self, BufRead, Read, Write};
use std::os::unix::net::UnixStream;
use std::path::Path;
use wayluse_mcp::MAX_MESSAGE_BYTES;

pub fn run_mcp_cli(socket: Option<&Path>, name: Option<&str>, args: &[String]) -> i32 {
    if matches!(args, [flag] if flag == "-h" || flag == "--help") {
        println!("usage: wayluse [-s <socket>] [-n <name>] mcp");
        return 0;
    }
    if !args.is_empty() {
        eprintln!("usage: wayluse [-s <socket>] [-n <name>] mcp");
        return 2;
    }
    let socket = socket.map_or_else(|| default_daemon_socket_path(name), Path::to_path_buf);
    match serve(&socket, io::stdin().lock(), io::stdout().lock()) {
        Ok(()) => 0,
        Err(err) => {
            eprintln!("wayluse mcp: {err}");
            1
        }
    }
}

fn serve(socket: &Path, mut input: impl BufRead, mut output: impl Write) -> Result<(), String> {
    UnixStream::connect(socket).map_err(|err| {
        format!(
            "failed to connect to the running wayluse daemon at {}: {err}",
            socket.display()
        )
    })?;
    let mut line = Vec::new();
    loop {
        line.clear();
        let read = (&mut input)
            .take((MAX_MESSAGE_BYTES + 2) as u64)
            .read_until(b'\n', &mut line)
            .map_err(|err| format!("failed reading stdin: {err}"))?;
        if read == 0 {
            return Ok(());
        }
        let message = line.strip_suffix(b"\n").unwrap_or(&line);
        let message = message.strip_suffix(b"\r").unwrap_or(message);
        if message.len() > MAX_MESSAGE_BYTES {
            return Err("MCP message exceeds 64 KiB".into());
        }
        let message = std::str::from_utf8(message).unwrap_or("");
        let reply = daemon_rpc(socket, "mcp/message", json!({"message": message}))?;
        if !reply.is_null() {
            writeln!(output, "{reply}")
                .and_then(|()| output.flush())
                .map_err(|err| format!("failed writing stdout: {err}"))?;
        }
    }
}
