use super::{
    Field,
    Kind::{Integer, Line, Token, Tokens, Unsigned},
    Route, Tool,
};
use serde_json::{Map, Value};

const SELECTOR: Field = Field::required("selector", Token);
const X: Field = Field::required("x", Integer);
const Y: Field = Field::required("y", Integer);
const BUTTON: Field = Field::optional("button", Token);
const POINTER: Field = Field::flag("pointer", Unsigned, "--pointer");
const POINTER_ID: Field = Field::required("id", Unsigned);
const KEY: Field = Field::required("key", Token);
const POINT_BUTTON: &[Field] = &[SELECTOR, X, Y, BUTTON, POINTER];

macro_rules! native {
    ($name:literal, $description:literal, $read_only:literal, $command:literal, $fields:expr) => {
        Tool {
            name: $name,
            description: $description,
            read_only: $read_only,
            route: Route::Native($command),
            fields: $fields,
        }
    };
}

pub(super) const TOOLS: &[Tool] = &[
    native!(
        "display",
        "Show Wayland and managed X11 displays.",
        true,
        "display",
        &[]
    ),
    native!("list", "List injectable windows.", true, "list", &[]),
    native!(
        "toplevels",
        "List compositor toplevel windows.",
        true,
        "toplevels",
        &[]
    ),
    native!(
        "focus",
        "Read the currently focused window.",
        true,
        "focus",
        &[]
    ),
    native!(
        "focus_window",
        "Move focus to a window by selector.",
        false,
        "focus",
        &[SELECTOR]
    ),
    native!(
        "focus_back",
        "Restore the previous focus.",
        false,
        "focus back",
        &[]
    ),
    native!(
        "pointer_list",
        "List registered pointer IDs and labels.",
        true,
        "pointer list",
        &[]
    ),
    native!(
        "pointer_create",
        "Register a pointer.",
        false,
        "pointer create",
        &[
            Field::flag("id", Unsigned, "--id"),
            Field::flag("label", Line, "--label"),
        ]
    ),
    native!(
        "pointer_hide",
        "Hide a registered pointer.",
        false,
        "pointer hide",
        &[POINTER_ID]
    ),
    native!(
        "pointer_delete",
        "Remove a registered pointer.",
        false,
        "pointer delete",
        &[POINTER_ID]
    ),
    native!(
        "type",
        "Type text into a window by selector.",
        false,
        "type",
        &[SELECTOR, Field::required("text", Line)]
    ),
    native!(
        "key",
        "Press and release an evdev key.",
        false,
        "key",
        &[SELECTOR, KEY]
    ),
    native!(
        "press",
        "Press and hold an evdev key.",
        false,
        "press",
        &[SELECTOR, KEY]
    ),
    native!(
        "release",
        "Release an evdev key.",
        false,
        "release",
        &[SELECTOR, KEY]
    ),
    native!(
        "click",
        "Click at window coordinates.",
        false,
        "click",
        POINT_BUTTON
    ),
    native!(
        "doubleclick",
        "Double-click at window coordinates.",
        false,
        "doubleclick",
        POINT_BUTTON
    ),
    native!(
        "down",
        "Press a pointer button at window coordinates.",
        false,
        "down",
        POINT_BUTTON
    ),
    native!(
        "up",
        "Release a pointer button. Supply both coordinates or neither.",
        false,
        "up",
        &[
            SELECTOR,
            Field::optional("x", Integer),
            Field::optional("y", Integer),
            BUTTON,
            POINTER,
        ]
    ),
    native!(
        "dnd",
        "Drag a pointer between window coordinates.",
        false,
        "dnd",
        &[
            SELECTOR,
            Field::required("fromX", Integer),
            Field::required("fromY", Integer),
            Field::required("toX", Integer),
            Field::required("toY", Integer),
            BUTTON,
            POINTER,
        ]
    ),
    native!(
        "move",
        "Move a pointer to window coordinates.",
        false,
        "move",
        &[SELECTOR, X, Y, POINTER]
    ),
    native!(
        "scroll",
        "Scroll at window coordinates by pixel deltas.",
        false,
        "scroll",
        &[
            SELECTOR,
            X,
            Y,
            Field::required("dx", Integer),
            Field::required("dy", Integer),
        ]
    ),
    native!(
        "picker_list",
        "List queued file-picker answers.",
        true,
        "picker list",
        &[]
    ),
    native!(
        "picker_clear",
        "Clear queued file-picker answers.",
        false,
        "picker clear",
        &[]
    ),
    native!(
        "picker_cancel",
        "Queue cancellation of the next file picker.",
        false,
        "picker next --cancel",
        &[]
    ),
    native!(
        "picker_next",
        "Queue paths for the next file picker.",
        false,
        "picker next",
        &[Field::required("paths", Tokens)]
    ),
];

pub(super) fn command(
    tool: &Tool,
    prefix: &str,
    args: &Map<String, Value>,
) -> Result<String, String> {
    if tool.name == "up" && args.contains_key("x") != args.contains_key("y") {
        return Err("Supply both x and y, or omit both".into());
    }
    if tool.name == "picker_next"
        && args["paths"]
            .as_array()
            .unwrap()
            .iter()
            .any(|path| path == "--cancel")
    {
        return Err("Use picker_cancel to cancel the next picker".into());
    }
    let mut line = prefix.to_owned();
    for field in tool.fields {
        let Some(value) = args.get(field.name) else {
            continue;
        };
        if let Some(flag) = field.flag {
            line.push(' ');
            line.push_str(flag);
        }
        if let Some(items) = value.as_array() {
            for item in items {
                line.push(' ');
                line.push_str(item.as_str().unwrap());
            }
        } else {
            line.push(' ');
            match value.as_str() {
                Some(text) => line.push_str(text),
                None => line.push_str(&value.to_string()),
            }
        }
    }
    Ok(line)
}
