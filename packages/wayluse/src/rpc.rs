use serde_json::{Value, json};
use std::ffi::{CStr, c_char};
use std::slice;

const VERSION: &str = "WayluseComputerUseIPC-1";

fn response(id: Value, result: Result<Value, (i32, &str)>) -> Value {
    match result {
        Ok(result) => json!({"jsonrpc": "2.0", "id": id, "result": result}),
        Err((code, message)) => {
            json!({"jsonrpc": "2.0", "id": id, "error": {"code": code, "message": message}})
        }
    }
}

fn frame(message: &Value, out: &mut [u8]) -> usize {
    let body = message.to_string();
    let len = body.len() + 4;
    if len > out.len() {
        return 0;
    }
    out[..4].copy_from_slice(&(body.len() as u32).to_le_bytes());
    out[4..len].copy_from_slice(body.as_bytes());
    len
}

fn copy_c_string(value: &str, out: &mut [u8]) -> usize {
    if value.len() >= out.len() || value.contains('\0') {
        return 0;
    }
    out[..value.len()].copy_from_slice(value.as_bytes());
    out[value.len()] = 0;
    value.len()
}

fn word(value: &Value) -> Option<&str> {
    value
        .as_str()
        .filter(|s| !s.is_empty() && !s.contains(char::is_whitespace))
}

fn point(value: &Value) -> Option<(i32, i32)> {
    let [x, y] = value.as_array()?.as_slice() else {
        return None;
    };
    let coord = |v: &Value| {
        let n = v.as_f64()?.round();
        (n >= f64::from(i32::MIN) && n <= f64::from(i32::MAX)).then_some(n as i32)
    };
    Some((coord(x)?, coord(y)?))
}

fn action(request: &Value) -> Option<String> {
    let app = word(&request["app"])?;
    let action = request["action"].as_object()?;
    if action.len() != 1 {
        return None;
    }
    let (kind, value) = action.iter().next()?;
    match kind.as_str() {
        "click" => {
            let (x, y) = point(&value["at"]["coordinate"]["_0"])?;
            let button = ["left", "right", "middle"].get(value["mouseButton"].as_u64()? as usize)?;
            let verb = match value["clickCount"].as_u64()? {
                1 => "click",
                2 => "doubleclick",
                _ => return None,
            };
            Some(format!("{verb} {app} {x} {y} {button}"))
        }
        "drag" => {
            let (x, y) = point(&value["from"])?;
            let (tx, ty) = point(&value["to"])?;
            Some(format!("dnd {app} {x} {y} {tx} {ty}"))
        }
        "scroll" => {
            let (x, y) = point(&value["at"]["coordinate"]["_0"])?;
            let pixels = (value["pages"].as_f64()? * 300.0).round();
            if pixels <= 0.0 || pixels > f64::from(i32::MAX) {
                return None;
            }
            let pixels = pixels as i32;
            let (dx, dy) = match value["direction"].as_str()? {
                "up" => (0, -pixels),
                "down" => (0, pixels),
                "left" => (-pixels, 0),
                "right" => (pixels, 0),
                _ => return None,
            };
            Some(format!("scroll {app} {x} {y} {dx} {dy}"))
        }
        "pressKey" => Some(format!("key {app} {}", word(&value["_0"])?)),
        "type" => Some(format!("type {app} {}", value["_0"].as_str()?)),
        _ => None,
    }
}

fn dispatch(message: &Value) -> Result<Result<String, Value>, (i32, &'static str)> {
    if message["jsonrpc"] != "2.0"
        || !message
            .get("id")
            .is_some_and(|id| id.is_null() || id.is_i64() || id.is_u64() || id.is_string())
    {
        return Err((-32600, "Invalid Request"));
    }
    let method = message["method"]
        .as_str()
        .ok_or((-32600, "Invalid Request"))?;
    if method != "ping" && method != "request" {
        return Err((-32601, "Method not found"));
    }
    let params = &message["params"];
    if params["clientApiVersion"] != VERSION {
        return Err((-32602, "Unsupported clientApiVersion"));
    }
    if method == "ping" {
        return Ok(Err(json!({"serverApiVersion": VERSION})));
    }
    let request = &params["request"];
    if !request.is_object() {
        return Err((-32602, "Invalid request payload"));
    }
    let command = match params["requestType"].as_str() {
        Some("WayluseIPCCommandRequest") => {
            let command = word(&request["command"]);
            let args = request["arguments"]
                .as_array()
                .and_then(|args| args.iter().map(Value::as_str).collect::<Option<Vec<_>>>());
            command.zip(args).map(|(command, args)| {
                if args.is_empty() {
                    command.to_owned()
                } else {
                    format!("{command} {}", args.join(" "))
                }
            })
        }
        Some("WayluseIPCListWindowsRequest")
            if request.as_object().is_some_and(|r| r.is_empty()) =>
        {
            Some("list".into())
        }
        Some("ComputerUseIPCAppPerformActionRequest") => action(request),
        _ => return Err((-32601, "Unknown requestType")),
    };
    command
        .filter(|line| !line.contains(['\n', '\r', '\0']))
        .map(Ok)
        .ok_or((-32602, "Invalid request payload"))
}

// C supplies valid, non-overlapping buffers for the indicated lengths.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wayluse_rpc_decode(
    input: *const u8,
    len: usize,
    command: *mut u8,
    command_cap: usize,
    reply: *mut u8,
    reply_cap: usize,
) -> usize {
    let body = unsafe { slice::from_raw_parts(input, len) };
    let command = unsafe { slice::from_raw_parts_mut(command, command_cap) };
    let out = unsafe { slice::from_raw_parts_mut(reply, reply_cap) };
    let message: Value = match serde_json::from_slice(body) {
        Ok(message) => message,
        Err(_) => return frame(&response(Value::Null, Err((-32700, "Parse error"))), out),
    };
    let id = message["id"].clone();
    let result = match dispatch(&message) {
        Ok(Ok(line)) if copy_c_string(&line, command) > 0 => return 0,
        Ok(Ok(_)) => Err((-32602, "Command too long")),
        Ok(Err(result)) => Ok(result),
        Err(error) => Err(error),
    };
    let id = if result
        .as_ref()
        .err()
        .is_some_and(|(code, _)| *code == -32600)
    {
        Value::Null
    } else {
        id
    };
    frame(&response(id, result), out)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn wayluse_rpc_reply(
    input: *const u8,
    len: usize,
    output: *const c_char,
    reply: *mut u8,
    reply_cap: usize,
) -> usize {
    let body = unsafe { slice::from_raw_parts(input, len) };
    let id = serde_json::from_slice::<Value>(body).unwrap_or_default()["id"].clone();
    let output = unsafe { CStr::from_ptr(output) }.to_string_lossy();
    let result = if let Some(message) = output.strip_prefix("err ") {
        Err((-32000, message.trim_end_matches('\n')))
    } else {
        Ok(json!({"output": output}))
    };
    frame(&response(id, result), unsafe {
        slice::from_raw_parts_mut(reply, reply_cap)
    })
}

// Use Sky's action shape when it represents the command without dropping flags.
fn shared_action(command: &str, args: &[&str]) -> Option<Value> {
    let (app, args) = args.split_first()?;
    if app.is_empty() || app.contains(char::is_whitespace) {
        return None;
    }
    let point = |x: &str, y: &str| Some([x.parse::<i32>().ok()?, y.parse::<i32>().ok()?]);
    let action = match (command, args) {
        ("click" | "doubleclick", [x, y] | [x, y, _]) => {
            let mouse_button = match args.get(2).map(|s| s.to_ascii_lowercase()).as_deref() {
                None | Some("left") => 0,
                Some("right") => 1,
                Some("middle") => 2,
                _ => return None,
            };
            json!({"click": {"at": {"coordinate": {"_0": point(x, y)?}},
                "clickCount": if command == "click" { 1 } else { 2 }, "mouseButton": mouse_button}})
        }
        ("dnd", [x, y, tx, ty]) => json!({"drag": {"from": point(x, y)?, "to": point(tx, ty)?}}),
        ("key", [key]) if !key.is_empty() && !key.contains(char::is_whitespace) => {
            json!({"pressKey": {"_0": key}})
        }
        ("type", [_, ..]) => json!({"type": {"_0": args.join(" ")}}),
        _ => return None,
    };
    Some(json!({"app": app, "action": action}))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn wayluse_rpc_encode_command(
    line: *const c_char,
    reply: *mut u8,
    reply_cap: usize,
) -> usize {
    let line = unsafe { CStr::from_ptr(line) }.to_string_lossy();
    let line = line.strip_suffix('\n').unwrap_or(&line);
    let mut tokens = line.split(' ');
    let command = tokens.next().unwrap_or_default();
    let args: Vec<_> = tokens.collect();
    let (request_type, request) = if line == "list" {
        ("WayluseIPCListWindowsRequest", json!({}))
    } else if let Some(action) = shared_action(command, &args) {
        ("ComputerUseIPCAppPerformActionRequest", action)
    } else {
        (
            "WayluseIPCCommandRequest",
            json!({"command": command, "arguments": args}),
        )
    };
    frame(
        &json!({"jsonrpc": "2.0", "id": 1, "method": "request", "params": {
            "clientApiVersion": VERSION, "requestType": request_type, "request": request,
        }}),
        unsafe { slice::from_raw_parts_mut(reply, reply_cap) },
    )
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn wayluse_rpc_decode_reply(
    input: *const u8,
    len: usize,
    output: *mut u8,
    output_cap: usize,
) -> usize {
    let body = unsafe { slice::from_raw_parts(input, len) };
    let Ok(message) = serde_json::from_slice::<Value>(body) else {
        return 0;
    };
    if message["jsonrpc"] != "2.0" || message["id"] != 1 {
        return 0;
    }
    let out = unsafe { slice::from_raw_parts_mut(output, output_cap) };
    if let Some(error) = message["error"]["message"].as_str() {
        copy_c_string(&format!("err {error}\n"), out)
    } else if let Some(output) = message["result"]["output"].as_str() {
        if output.is_empty() && !out.is_empty() {
            out[0] = 0;
            1
        } else {
            copy_c_string(output, out)
        }
    } else {
        0
    }
}
