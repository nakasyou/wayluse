use serde_json::{Value, json};

pub const MAX_MESSAGE_BYTES: usize = 64 * 1024;

const PROTOCOL_VERSION: &str = "2025-11-25";
const STATUS_TOOL: &str = "daemon_status";

pub fn supports_version(version: &str) -> bool {
    matches!(version, PROTOCOL_VERSION | "2025-06-18")
}

pub fn handle(body: &[u8], server_version: &str, status: impl FnOnce() -> Value) -> Option<Value> {
    let Ok(message) = serde_json::from_slice::<Value>(body) else {
        return Some(error(&Value::Null, -32700, "Parse error"));
    };
    if message.get("jsonrpc").and_then(Value::as_str) != Some("2.0") {
        return Some(error(&Value::Null, -32600, "Invalid Request"));
    }

    let id = message.get("id");
    if id.is_some_and(|id| !valid_id(id)) {
        return Some(error(&Value::Null, -32600, "Invalid Request"));
    }

    let Some(method) = message.get("method").and_then(Value::as_str) else {
        if message.get("method").is_none()
            && id.is_some()
            && (message.get("result").is_some()
                ^ message.get("error").is_some_and(Value::is_object))
        {
            return None;
        }
        return Some(error(&Value::Null, -32600, "Invalid Request"));
    };
    let id = id?;
    let params = message.get("params");
    if params.is_some_and(|params| !params.is_object()) {
        return Some(error(id, -32602, "Invalid params"));
    }

    let result = match method {
        "initialize" => {
            let Some(version) = params
                .and_then(|params| params.get("protocolVersion"))
                .and_then(Value::as_str)
            else {
                return Some(error(id, -32602, "Expected protocolVersion"));
            };
            let protocol_version = if supports_version(version) {
                version
            } else {
                PROTOCOL_VERSION
            };
            json!({
                "protocolVersion": protocol_version,
                "capabilities": {"tools": {}},
                "serverInfo": {"name": "wayluse", "version": server_version}
            })
        }
        "ping" => json!({}),
        "tools/list" => json!({
            "tools": [{
                "name": STATUS_TOOL,
                "description": "Get the daemon version and whether its Wayland proxy is available.",
                "inputSchema": {"type": "object", "properties": {}, "additionalProperties": false},
                "annotations": {"readOnlyHint": true, "openWorldHint": false}
            }]
        }),
        "tools/call" => {
            let params = params.unwrap_or(&Value::Null);
            if params.get("name").and_then(Value::as_str) != Some(STATUS_TOOL) {
                return Some(error(id, -32602, "Unknown or missing tool name"));
            }
            if params
                .get("arguments")
                .is_some_and(|args| !args.as_object().is_some_and(|args| args.is_empty()))
            {
                return Some(error(id, -32602, "daemon_status takes no arguments"));
            }
            json!({"content": [{"type": "text", "text": status().to_string()}]})
        }
        _ => return Some(error(id, -32601, "Method not found")),
    };
    Some(json!({"jsonrpc": "2.0", "id": id, "result": result}))
}

fn valid_id(id: &Value) -> bool {
    id.is_string() || id.is_i64() || id.is_u64()
}

fn error(id: &Value, code: i32, message: &str) -> Value {
    json!({"jsonrpc": "2.0", "id": id, "error": {"code": code, "message": message}})
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn negotiates_supported_protocol_and_accepts_initialized_notification() {
        let reply = handle(
            br#"{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}}"#,
            "test-version",
            || panic!("initialize must not read daemon status"),
        )
        .unwrap();
        assert_eq!(reply["result"]["protocolVersion"], "2025-06-18");

        let reply = handle(
            br#"{"jsonrpc":"2.0","method":"notifications/initialized"}"#,
            "test-version",
            || panic!("notifications must not read daemon status"),
        );
        assert_eq!(reply, None);
    }

    #[test]
    fn calls_only_the_advertised_read_only_tool() {
        let reply = handle(
            br#"{"jsonrpc":"2.0","id":"status","method":"tools/call","params":{"name":"daemon_status"}}"#,
            "test-version",
            || json!({"waylandAvailable": false}),
        )
        .unwrap();
        assert_eq!(reply["id"], "status");
        assert_eq!(
            reply["result"]["content"][0]["text"],
            r#"{"waylandAvailable":false}"#
        );

        let reply = handle(
            br#"{"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"wayluse/command"}}"#,
            "test-version",
            || panic!("unknown tools must not read daemon status"),
        )
        .unwrap();
        assert_eq!(reply["error"]["code"], -32602);
    }
}
