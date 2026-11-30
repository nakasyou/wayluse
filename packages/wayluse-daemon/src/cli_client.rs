use crate::daemon::default_daemon_socket_path;
use base64::{Engine, engine::general_purpose::STANDARD};
use browser_extension_client::framing::{encode_frame, read_frame};
use serde_json::{Map, Value, json};
use std::io::{BufReader, Write};
use std::os::unix::net::UnixStream;
use std::path::Path;

pub(crate) fn daemon_rpc(sock: &Path, method: &str, params: Value) -> Result<Value, String> {
    let mut stream = UnixStream::connect(sock)
        .map_err(|e| format!("failed to connect to wayluse daemon {}: {e}", sock.display()))?;
    let req = json!({
        "jsonrpc": "2.0",
        "id": 1,
        "method": method,
        "params": params,
    });
    let bytes = encode_frame(&req).map_err(|e| e.to_string())?;
    stream
        .write_all(&bytes)
        .and_then(|()| stream.flush())
        .map_err(|e| format!("failed writing to daemon: {e}"))?;
    let mut reader = BufReader::new(stream);
    let reply = loop {
        let reply = read_frame(&mut reader)
            .map_err(|e| format!("failed reading daemon reply: {e}"))?
            .ok_or_else(|| "daemon closed connection without reply".to_string())?;
        if reply.get("id").is_some() {
            break reply;
        }
    };
    if let Some(err) = reply.get("error") {
        return Err(serde_json::to_string_pretty(err).unwrap_or_else(|_| err.to_string()));
    }
    Ok(reply.get("result").cloned().unwrap_or(Value::Null))
}

struct Flags {
    positionals: Vec<String>,
    target: Option<String>,
    interactive: bool,
    compact: bool,
    skeleton: Option<Value>,
    root: Option<String>,
    query: Option<String>,
    diff: bool,
    json: bool,
    right: bool,
    double: bool,
    deep: bool,
    synthetic: bool,
    pages: Option<f64>,
    px: Option<f64>,
    prompt: Option<String>,
    claim: Option<i64>,
    method: Option<String>,
    status: Option<u64>,
    limit: Option<u64>,
    offset: Option<u64>,
    levels: Vec<String>,
    clear: bool,
    capture_network: bool,
}

fn parse_flags(args: &[String]) -> Flags {
    let mut f = Flags {
        positionals: Vec::new(),
        target: None,
        interactive: false,
        compact: true,
        skeleton: None,
        root: None,
        query: None,
        diff: false,
        json: false,
        right: false,
        double: false,
        deep: false,
        synthetic: false,
        pages: None,
        px: None,
        prompt: None,
        claim: None,
        method: None,
        status: None,
        limit: None,
        offset: None,
        levels: Vec::new(),
        clear: false,
        capture_network: false,
    };
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "-t" | "--target" => {
                f.target = args.get(i + 1).cloned();
                i += 2;
            }
            "-i" | "--interactive" => {
                f.interactive = true;
                i += 1;
            }
            "-c" | "--compact" => {
                f.compact = true;
                i += 1;
            }
            "--no-compact" => {
                f.compact = false;
                i += 1;
            }
            "--skeleton" => {
                if let Some(next) = args.get(i + 1).and_then(|s| s.parse::<u64>().ok()) {
                    f.skeleton = Some(json!(next));
                    i += 2;
                } else {
                    f.skeleton = Some(json!(true));
                    i += 1;
                }
            }
            "--root" => {
                f.root = args.get(i + 1).cloned();
                i += 2;
            }
            "-q" | "--query" => {
                f.query = args.get(i + 1).cloned();
                i += 2;
            }
            "--diff" => {
                f.diff = true;
                i += 1;
            }
            "--json" => {
                f.json = true;
                i += 1;
            }
            "--right" => {
                f.right = true;
                i += 1;
            }
            "--double" => {
                f.double = true;
                i += 1;
            }
            "--deep" => {
                f.deep = true;
                i += 1;
            }
            "--synthetic" => {
                f.synthetic = true;
                i += 1;
            }
            "--pages" => {
                f.pages = args.get(i + 1).and_then(|s| s.parse().ok());
                i += 2;
            }
            "--px" => {
                f.px = args.get(i + 1).and_then(|s| s.parse().ok());
                i += 2;
            }
            "--prompt" => {
                f.prompt = args.get(i + 1).cloned();
                i += 2;
            }
            "--claim" => {
                f.claim = args.get(i + 1).and_then(|s| s.parse().ok());
                i += 2;
            }
            "--method" => {
                f.method = args.get(i + 1).cloned();
                i += 2;
            }
            "--status" => {
                f.status = args.get(i + 1).and_then(|s| s.parse().ok());
                i += 2;
            }
            "--limit" => {
                f.limit = args.get(i + 1).and_then(|s| s.parse().ok());
                i += 2;
            }
            "--offset" => {
                f.offset = args.get(i + 1).and_then(|s| s.parse().ok());
                i += 2;
            }
            "--level" | "--levels" => {
                if let Some(val) = args.get(i + 1) {
                    for part in val.split(',') {
                        if !part.trim().is_empty() {
                            f.levels.push(part.trim().to_string());
                        }
                    }
                }
                i += 2;
            }
            "--clear" => {
                f.clear = true;
                i += 1;
            }
            "--capture-network" => {
                f.capture_network = true;
                i += 1;
            }
            other => {
                f.positionals.push(other.to_string());
                i += 1;
            }
        }
    }
    f
}

pub fn run_ax_cli(sock_override: Option<&Path>, name_override: Option<&str>, args: &[String]) -> i32 {
    if args.is_empty() || args[0] == "--help" || args[0] == "-h" {
        eprintln!(
            "usage: wayluse <surfaces|open|snap|screenshot|click|fill|type|paste|key|select|scroll|drag|action|dialog|network|console|picker> [args...]"
        );
        return 0;
    }

    let (cmd, rest) = if args[0] == "ax" {
        if args.len() < 2 || args[1] == "--help" || args[1] == "-h" {
            eprintln!(
                "usage: wayluse ax <surfaces|open|snap|screenshot|click|fill|type|paste|key|select|scroll|drag|action|dialog|network|console|picker> [args...]"
            );
            return if args.len() >= 2 { 0 } else { 2 };
        }
        (args[1].as_str(), &args[2..])
    } else {
        (args[0].as_str(), &args[1..])
    };

    let flags = parse_flags(rest);
    let sock = sock_override
        .map(Path::to_path_buf)
        .unwrap_or_else(|| default_daemon_socket_path(name_override));

    let arg = |idx: usize| flags.positionals.get(idx).map(String::as_str);

    if cmd == "screenshot" {
        if matches!(rest, [flag] if flag == "--help" || flag == "-h") {
            println!("usage: wayluse screenshot -t tab:<id> <path.png>");
            return 0;
        }
        let tab_id = flags
            .target
            .as_deref()
            .and_then(|target| target.strip_prefix("tab:"))
            .and_then(|id| id.parse::<u32>().ok());
        let (Some(tab_id), [path]) = (tab_id, flags.positionals.as_slice()) else {
            eprintln!("usage: wayluse screenshot -t tab:<id> <path.png>");
            return 2;
        };
        return match save_tab_screenshot(&sock, tab_id, Path::new(path)) {
            Ok(()) => 0,
            Err(err) => {
                eprintln!("wayluse screenshot: {err}");
                1
            }
        };
    }

    let (method, params) = match cmd {
        "surfaces" => ("ax/surfaces", json!({})),
        "open" => {
            let Some(url) = arg(0) else {
                eprintln!("usage: wayluse open <url> [--claim <tabId>] [-i] [--capture-network] [--json]");
                return 2;
            };
            let mut m = Map::new();
            m.insert("url".into(), json!(url));
            m.insert("interactive".into(), json!(flags.interactive));
            m.insert("compact".into(), json!(flags.compact));
            if let Some(c) = flags.claim {
                m.insert("claimTabId".into(), json!(c));
            }
            if flags.capture_network {
                m.insert("captureNetwork".into(), json!(true));
            }
            ("ax/open", Value::Object(m))
        }
        "snap" | "snapshot" => {
            let mut m = Map::new();
            if let Some(ref t) = flags.target {
                m.insert("surface".into(), json!(t));
            }
            m.insert("interactive".into(), json!(flags.interactive));
            m.insert("compact".into(), json!(flags.compact));
            if let Some(ref s) = flags.skeleton {
                m.insert("skeleton".into(), s.clone());
            }
            if let Some(ref r) = flags.root {
                m.insert("root".into(), json!(r));
            }
            if let Some(ref q) = flags.query {
                m.insert("query".into(), json!(q));
            }
            m.insert("diff".into(), json!(flags.diff));
            if flags.deep {
                m.insert("deep".into(), json!(true));
            }
            ("ax/snapshot", Value::Object(m))
        }
        "click" => {
            let Some(target) = arg(0) else {
                eprintln!("usage: wayluse click <@ref|x,y|role:...> [-t <surface>]");
                return 2;
            };
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            m.insert("target".into(), json!(target));
            m.insert("button".into(), json!(if flags.right { "right" } else { "left" }));
            m.insert("count".into(), json!(if flags.double { 2 } else { 1 }));
            if flags.synthetic {
                m.insert("synthetic".into(), json!(true));
            }
            ("ax/click", Value::Object(m))
        }
        "fill" => {
            let (Some(target), Some(val)) = (arg(0), arg(1)) else {
                eprintln!("usage: wayluse fill <@ref> <text>");
                return 2;
            };
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            m.insert("target".into(), json!(target));
            m.insert("value".into(), json!(val));
            ("ax/fill", Value::Object(m))
        }
        "type" | "paste" => {
            let (Some(target), Some(text)) = (arg(0), arg(1)) else {
                eprintln!("usage: wayluse {cmd} <@ref|-> <text>");
                return 2;
            };
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            if target != "-" {
                m.insert("target".into(), json!(target));
            }
            m.insert("text".into(), json!(text));
            (if cmd == "paste" { "ax/paste" } else { "ax/type" }, Value::Object(m))
        }
        "key" | "press" => {
            let (Some(target), Some(k)) = (arg(0), arg(1)) else {
                eprintln!("usage: wayluse key <@ref|-> <chord>");
                return 2;
            };
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            if target != "-" {
                m.insert("target".into(), json!(target));
            }
            m.insert("key".into(), json!(k));
            ("ax/press", Value::Object(m))
        }
        "select" => {
            if flags.positionals.len() < 2 {
                eprintln!("usage: wayluse select <@ref> <value...>");
                return 2;
            }
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            m.insert("target".into(), json!(flags.positionals[0]));
            m.insert("value".into(), json!(flags.positionals[1..]));
            ("ax/select", Value::Object(m))
        }
        "scroll" => {
            let (Some(target), Some(dir)) = (arg(0), arg(1)) else {
                eprintln!("usage: wayluse scroll <@ref|-> <up|down|left|right>");
                return 2;
            };
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            if target != "-" {
                m.insert("target".into(), json!(target));
            }
            m.insert("direction".into(), json!(dir));
            if let Some(p) = flags.pages {
                m.insert("pages".into(), json!(p));
            }
            if let Some(px) = flags.px {
                m.insert("px".into(), json!(px));
            }
            ("ax/scroll", Value::Object(m))
        }
        "drag" => {
            let (Some(from), Some(to)) = (arg(0), arg(1)) else {
                eprintln!("usage: wayluse drag <from> <to>");
                return 2;
            };
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            m.insert("from".into(), json!(from));
            m.insert("to".into(), json!(to));
            ("ax/drag", Value::Object(m))
        }
        "action" => {
            let (Some(target), Some(act)) = (arg(0), arg(1)) else {
                eprintln!("usage: wayluse action <@ref> <actionName>");
                return 2;
            };
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            m.insert("target".into(), json!(target));
            m.insert("action".into(), json!(act));
            ("ax/action", Value::Object(m))
        }
        "dialog" => {
            let Some(act) = arg(0) else {
                eprintln!("usage: wayluse dialog <accept|dismiss> [--prompt <text>] -t <tab:...>");
                return 2;
            };
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            m.insert("action".into(), json!(act));
            if let Some(ref p) = flags.prompt {
                m.insert("promptText".into(), json!(p));
            }
            ("ax/dialog", Value::Object(m))
        }
        "network" => {
            let sub = arg(0).unwrap_or("requests");
            if !matches!(sub, "start" | "stop" | "requests" | "search" | "list" | "get" | "detail") {
                eprintln!(
                    "usage: wayluse network <start|stop|requests|search|list|get> [id] [-t <surface>] [-q <query>] [--method <M>] [--status <N>] [--limit <N>] [--offset <N>] [--json]"
                );
                return 2;
            }
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            m.insert("action".into(), json!(sub));
            if matches!(sub, "get" | "detail") {
                let Some(id) = arg(1) else {
                    eprintln!("usage: wayluse network get <id> [-t <surface>]");
                    return 2;
                };
                m.insert("id".into(), json!(id));
            }
            if let Some(ref q) = flags.query {
                m.insert("query".into(), json!(q));
            }
            if let Some(ref method) = flags.method {
                m.insert("method".into(), json!(method));
            }
            if let Some(status) = flags.status {
                m.insert("status".into(), json!(status));
            }
            if let Some(limit) = flags.limit {
                m.insert("limit".into(), json!(limit));
            }
            if let Some(offset) = flags.offset {
                m.insert("offset".into(), json!(offset));
            }
            ("ax/network", Value::Object(m))
        }
        "console" => {
            let sub = arg(0).unwrap_or("logs");
            if !matches!(sub, "logs" | "clear") {
                eprintln!(
                    "usage: wayluse console [logs|clear] [-t <surface>] [-q <filter>] [--level <l1,l2>] [--limit <N>] [--clear] [--json]"
                );
                return 2;
            }
            let mut m = Map::new();
            if let Some(ref s) = flags.target {
                m.insert("surface".into(), json!(s));
            }
            m.insert("action".into(), json!(sub));
            if let Some(ref q) = flags.query {
                m.insert("filter".into(), json!(q));
            }
            if !flags.levels.is_empty() {
                m.insert("levels".into(), json!(flags.levels));
            }
            if let Some(limit) = flags.limit {
                m.insert("limit".into(), json!(limit));
            }
            if flags.clear || sub == "clear" {
                m.insert("clear".into(), json!(true));
            }
            ("ax/console", Value::Object(m))
        }
        "picker" => {
            if arg(0) != Some("next") || flags.positionals.len() < 2 {
                eprintln!("usage: wayluse picker next <path...>");
                return 2;
            }
            ("ax/picker_next", json!({ "paths": flags.positionals[1..] }))
        }
        other => {
            eprintln!("wayluse ax: unknown subcommand {other}");
            return 2;
        }
    };

    match daemon_rpc(&sock, method, params) {
        Ok(res) => {
            if !flags.json
                && let Some(text) = res.get("text").and_then(Value::as_str)
            {
                println!("{text}");
            } else {
                println!(
                    "{}",
                    serde_json::to_string_pretty(&res).unwrap_or_else(|_| res.to_string())
                );
            }
            0
        }
        Err(err) => {
            eprintln!("{err}");
            1
        }
    }
}

fn save_tab_screenshot(sock: &Path, tab_id: u32, path: &Path) -> Result<(), String> {
    let result = daemon_rpc(
        sock,
        "browser/command",
        json!({
            "type": "tab_screenshot",
            "tab_id": tab_id.to_string(),
            "browser_id": "default",
        }),
    )?;
    let encoded = result
        .get("data")
        .and_then(Value::as_str)
        .ok_or("browser did not return screenshot data")?;
    let png = STANDARD
        .decode(encoded)
        .map_err(|err| format!("invalid screenshot data: {err}"))?;
    if !png.starts_with(b"\x89PNG\r\n\x1a\n") {
        return Err("browser screenshot is not a PNG".into());
    }
    std::fs::write(path, png).map_err(|err| format!("cannot write {}: {err}", path.display()))
}
