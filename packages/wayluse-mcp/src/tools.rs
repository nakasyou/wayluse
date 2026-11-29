use serde_json::{Map, Value, json};

mod ax_tools;
mod native_tools;

pub enum Call {
    Status,
    Rpc { method: &'static str, params: Value },
    Native(String),
}

enum Route {
    Status,
    Rpc(&'static str),
    Action(&'static str, &'static str),
    Browser(&'static str, bool),
    Native(&'static str),
}

struct Tool {
    name: &'static str,
    description: &'static str,
    read_only: bool,
    route: Route,
    fields: &'static [Field],
}

#[derive(Clone, Copy)]
enum Kind {
    String,
    Token,
    Line,
    Integer,
    Unsigned,
    Number,
    Boolean,
    Strings,
    Tokens,
    Target,
    Choice(&'static [&'static str]),
    Skeleton,
    SelectValue,
}

struct Field {
    name: &'static str,
    kind: Kind,
    required: bool,
    flag: Option<&'static str>,
}

impl Field {
    const fn required(name: &'static str, kind: Kind) -> Self {
        Self {
            name,
            kind,
            required: true,
            flag: None,
        }
    }

    const fn optional(name: &'static str, kind: Kind) -> Self {
        Self {
            name,
            kind,
            required: false,
            flag: None,
        }
    }

    const fn flag(name: &'static str, kind: Kind, flag: &'static str) -> Self {
        Self {
            flag: Some(flag),
            ..Self::optional(name, kind)
        }
    }
}

impl Kind {
    fn schema(self) -> Value {
        match self {
            Self::String | Self::Token | Self::Line => json!({"type": "string"}),
            Self::Integer => json!({"type": "integer"}),
            Self::Unsigned => json!({"type": "integer", "minimum": 0}),
            Self::Number => json!({"type": "number"}),
            Self::Boolean => json!({"type": "boolean"}),
            Self::Strings | Self::Tokens => json!({"type": "array", "items": {"type": "string"}}),
            Self::Target => json!({"type": ["string", "object"]}),
            Self::Choice(values) => json!({"type": "string", "enum": values}),
            Self::Skeleton => json!({"type": ["boolean", "integer"]}),
            Self::SelectValue => json!({"anyOf": [Self::String.schema(), Self::Strings.schema()]}),
        }
    }

    fn accepts(self, value: &Value) -> bool {
        let token =
            |s: &str| !s.is_empty() && !s.chars().any(|c| c.is_whitespace() || c.is_control());
        match self {
            Self::String => value.is_string(),
            Self::Token => value.as_str().is_some_and(token),
            Self::Line => value
                .as_str()
                .is_some_and(|s| !s.is_empty() && !s.contains(['\0', '\r', '\n'])),
            Self::Integer => value.is_i64(),
            Self::Unsigned => value.is_u64(),
            Self::Number => value.is_number(),
            Self::Boolean => value.is_boolean(),
            Self::Strings => value
                .as_array()
                .is_some_and(|items| items.iter().all(Value::is_string)),
            Self::Tokens => value.as_array().is_some_and(|items| {
                !items.is_empty() && items.iter().all(|item| item.as_str().is_some_and(token))
            }),
            Self::Target => value.is_string() || value.is_object(),
            Self::Choice(values) => value.as_str().is_some_and(|value| values.contains(&value)),
            Self::Skeleton => value.is_boolean() || value.is_u64(),
            Self::SelectValue => Self::String.accepts(value) || Self::Strings.accepts(value),
        }
    }
}

const STATUS: Tool = Tool {
    name: "daemon_status",
    description: "Get the daemon version and whether its Wayland proxy is available.",
    read_only: true,
    route: Route::Status,
    fields: &[],
};

fn catalog() -> impl Iterator<Item = &'static Tool> {
    std::iter::once(&STATUS)
        .chain(native_tools::TOOLS)
        .chain(ax_tools::TOOLS)
}

pub(super) fn list() -> Vec<Value> {
    catalog().map(|tool| {
        let properties: Map<String, Value> = tool.fields.iter()
            .map(|field| (field.name.into(), field.kind.schema())).collect();
        let required: Vec<_> = tool.fields.iter().filter(|field| field.required)
            .map(|field| field.name).collect();
        json!({
            "name": tool.name,
            "description": tool.description,
            "inputSchema": {"type": "object", "properties": properties, "required": required, "additionalProperties": false},
            "annotations": {"readOnlyHint": tool.read_only, "openWorldHint": tool.name != STATUS.name}
        })
    }).collect()
}

pub(super) fn parse(params: &Value) -> Result<Call, String> {
    let tool = catalog()
        .find(|tool| params["name"].as_str() == Some(tool.name))
        .ok_or("Unknown or missing tool name")?;
    let mut args = match params.get("arguments") {
        Some(Value::Object(args)) => args.clone(),
        None => Map::new(),
        _ => return Err("Expected arguments object".into()),
    };
    for (key, value) in &args {
        if !tool
            .fields
            .iter()
            .any(|field| field.name == key && field.kind.accepts(value))
        {
            return Err(format!("Unknown or invalid argument: {key}"));
        }
    }
    for field in tool.fields.iter().filter(|field| field.required) {
        if !args.contains_key(field.name) {
            return Err(format!("Missing argument: {}", field.name));
        }
    }
    match tool.route {
        Route::Status => Ok(Call::Status),
        Route::Rpc(method) => Ok(Call::Rpc {
            method,
            params: Value::Object(args),
        }),
        Route::Action(method, action) => {
            args.insert("action".into(), json!(action));
            Ok(Call::Rpc {
                method,
                params: Value::Object(args),
            })
        }
        Route::Browser(method, include_session) => Ok(Call::Rpc {
            method: "browser/request",
            params: json!({"method": method, "params": args, "includeSession": include_session}),
        }),
        Route::Native(command) => native_tools::command(tool, command, &args).map(Call::Native),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashSet;

    #[test]
    fn catalog_routes_only_declared_tools_and_arguments() {
        let entries = list();
        let names = entries
            .iter()
            .map(|entry| entry["name"].as_str().unwrap())
            .collect::<HashSet<_>>();
        assert_eq!(entries.len(), names.len());
        assert!(matches!(
            parse(&json!({"name": "pointer_create", "arguments": {"id": 7, "label": "test pointer"}})),
            Ok(Call::Native(line)) if line == "pointer create --id 7 --label test pointer"
        ));
        assert!(matches!(
            parse(&json!({"name": "ax_network_get", "arguments": {"tabId": 1, "id": "r1"}})),
            Ok(Call::Rpc { method: "ax/network", params })
                if params == json!({"action": "get", "tabId": 1, "id": "r1"})
        ));
        for invalid in [
            json!({"name": "ax_console_logs", "arguments": {"clear": true}}),
            json!({"name": "up", "arguments": {"selector": "1", "y": 1}}),
            json!({"name": "click", "arguments": {"selector": "1 --pointer 2", "x": 0, "y": 1}}),
            json!({"name": "wayluse/command", "arguments": {"line": "list"}}),
        ] {
            assert!(parse(&invalid).is_err(), "{invalid}");
        }
    }
}
