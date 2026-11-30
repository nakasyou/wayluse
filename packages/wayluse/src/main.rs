use std::ffi::OsString;
use std::path::PathBuf;
use std::process;
use wayluse_rpc as _;

fn is_ax_target_action(sub: &str, rest: &[String]) -> bool {
    if !matches!(
        sub,
        "click" | "type" | "paste" | "key" | "select" | "scroll" | "drag" | "action"
    ) {
        return false;
    }
    rest.iter().any(|a| a == "-t" || a == "--target")
        || rest
            .iter()
            .find(|a| !a.starts_with('-'))
            .is_some_and(|first| first.starts_with('@') || first.starts_with("role:"))
}

fn main() {
    let raw_os: Vec<OsString> = std::env::args_os().collect();
    let args: Vec<String> = raw_os
        .iter()
        .skip(1)
        .map(|s| s.to_string_lossy().into_owned())
        .collect();

    let mut sock_arg: Option<String> = None;
    let mut name_arg: Option<String> = None;
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "-s" | "-n" => {
                if i + 1 >= args.len() {
                    let status = wayluse_daemon::wayland_ffi::run_legacy_cli(&raw_os);
                    process::exit(status);
                }
                if args[i] == "-s" {
                    sock_arg = Some(args[i + 1].clone());
                } else {
                    name_arg = Some(args[i + 1].clone());
                }
                i += 2;
            }
            _ => break,
        }
    }

    if i >= args.len() {
        let status = wayluse_daemon::wayland_ffi::run_legacy_cli(&raw_os);
        process::exit(status);
    }

    let sub = args[i].as_str();
    let tail = &args[i + 1..];

    let status = match sub {
        "daemon" | "deamon" => {
            let mut forward = Vec::new();
            if let Some(ref s) = sock_arg {
                forward.push("--socket".into());
                forward.push(s.clone());
            }
            if let Some(ref n) = name_arg {
                forward.push("-n".into());
                forward.push(n.clone());
            }
            forward.extend(tail.iter().cloned());
            wayluse_daemon::run_daemon_cli(&forward)
        }
        "mcp-token" => wayluse_daemon::run_mcp_token_cli(tail),
        "mcp" => wayluse_daemon::run_mcp_cli(
            sock_arg.as_deref().map(std::path::Path::new),
            name_arg.as_deref(),
            tail,
        ),
        "connect" => {
            let mut forward = Vec::new();
            if let Some(ref s) = sock_arg {
                forward.push("--socket".into());
                forward.push(s.clone());
            }
            if let Some(ref n) = name_arg {
                forward.push("-n".into());
                forward.push(n.clone());
            }
            forward.extend(tail.iter().cloned());
            wayluse_daemon::run_connect_cli(&forward)
        }
        "browser-host" => browser_extension_client::host::run_native_host_cli(tail),
        "service" => {
            if sock_arg.is_some() || name_arg.is_some() {
                eprintln!(
                    "wayluse service manages only the default daemon; global -n/-s are not supported"
                );
                2
            } else {
                wayluse_daemon::run_service_cli(tail)
            }
        }
        "surfaces" | "snap" | "snapshot" | "screenshot" | "open" | "fill" | "dialog"
        | "network" | "console" | "ax" => {
            let sock_path = sock_arg.as_deref().map(PathBuf::from);
            wayluse_daemon::cli_client::run_ax_cli(
                sock_path.as_deref(),
                name_arg.as_deref(),
                &args[i..],
            )
        }
        other if is_ax_target_action(other, tail) => {
            let sock_path = sock_arg.as_deref().map(PathBuf::from);
            wayluse_daemon::cli_client::run_ax_cli(
                sock_path.as_deref(),
                name_arg.as_deref(),
                &args[i..],
            )
        }
        _ => wayluse_daemon::wayland_ffi::run_legacy_cli(&raw_os),
    };

    process::exit(status);
}
