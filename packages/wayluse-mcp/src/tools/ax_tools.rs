use super::{Field, Kind, Route, Tool};

const SURFACE: Field = Field::optional("surface", Kind::String);
const TAB: Field = Field::optional("tabId", Kind::Integer);
const TARGET: Field = Field::required("target", Kind::Target);
const OPTIONAL_TARGET: Field = Field::optional("target", Kind::Target);
const INTERACTIVE: Field = Field::optional("interactive", Kind::Boolean);
const COMPACT: Field = Field::optional("compact", Kind::Boolean);
const SKELETON: Field = Field::optional("skeleton", Kind::Skeleton);
const ROOT: Field = Field::optional("root", Kind::String);
const QUERY: Field = Field::optional("query", Kind::String);
const DIFF: Field = Field::optional("diff", Kind::Boolean);
const DEEP: Field = Field::optional("deep", Kind::Boolean);
const DISABLE_DIFFING: Field = Field::optional("disableDiffing", Kind::Boolean);

const fn tool(
    name: &'static str,
    description: &'static str,
    read_only: bool,
    route: Route,
    fields: &'static [Field],
) -> Tool {
    Tool {
        name,
        description,
        read_only,
        route,
        fields,
    }
}

pub(super) const TOOLS: &[Tool] = &[
    tool(
        "ax_surfaces",
        "List desktop accessibility surfaces and browser tabs.",
        true,
        Route::Rpc("ax/surfaces"),
        &[],
    ),
    tool(
        "ax_open",
        "Open a URL in a new or claimed browser tab and snapshot it.",
        false,
        Route::Rpc("ax/open"),
        &[
            Field::required("url", Kind::String),
            Field::optional("claimTabId", Kind::Integer),
            Field::optional("captureNetwork", Kind::Boolean),
            INTERACTIVE,
            COMPACT,
            SKELETON,
            ROOT,
            QUERY,
            DIFF,
            DEEP,
            DISABLE_DIFFING,
        ],
    ),
    tool(
        "ax_snapshot",
        "Read a surface's accessibility tree and assign element references. Use surface win:… or tab:…, or a full snapshot reference as root.",
        true,
        Route::Rpc("ax/snapshot"),
        &[
            SURFACE,
            INTERACTIVE,
            COMPACT,
            SKELETON,
            ROOT,
            QUERY,
            DIFF,
            DEEP,
            DISABLE_DIFFING,
        ],
    ),
    tool(
        "ax_click",
        "Click an element reference or a point on an accessibility surface.",
        false,
        Route::Rpc("ax/click"),
        &[
            TARGET,
            SURFACE,
            Field::optional("button", Kind::Choice(&["left", "middle", "right"])),
            Field::optional("count", Kind::Unsigned),
            Field::optional("synthetic", Kind::Boolean),
        ],
    ),
    tool(
        "ax_fill",
        "Replace the value of an accessibility element.",
        false,
        Route::Rpc("ax/fill"),
        &[TARGET, SURFACE, Field::required("value", Kind::String)],
    ),
    tool(
        "ax_type",
        "Enter text on a surface. Omit target to use the focused element.",
        false,
        Route::Rpc("ax/type"),
        &[
            OPTIONAL_TARGET,
            SURFACE,
            Field::required("text", Kind::String),
        ],
    ),
    tool(
        "ax_paste",
        "Paste text on a surface. Omit target to use the focused element.",
        false,
        Route::Rpc("ax/paste"),
        &[
            OPTIONAL_TARGET,
            SURFACE,
            Field::required("text", Kind::String),
        ],
    ),
    tool(
        "ax_press",
        "Press a key or chord. Omit target to use the focused element.",
        false,
        Route::Rpc("ax/press"),
        &[
            OPTIONAL_TARGET,
            SURFACE,
            Field::required("key", Kind::String),
        ],
    ),
    tool(
        "ax_select",
        "Select one or more values in an accessibility element.",
        false,
        Route::Rpc("ax/select"),
        &[TARGET, SURFACE, Field::required("value", Kind::SelectValue)],
    ),
    tool(
        "ax_scroll",
        "Scroll a surface or target by pages or pixels. Pixels take precedence.",
        false,
        Route::Rpc("ax/scroll"),
        &[
            OPTIONAL_TARGET,
            SURFACE,
            Field::required("direction", Kind::Choice(&["up", "down", "left", "right"])),
            Field::optional("pages", Kind::Number),
            Field::optional("px", Kind::Number),
        ],
    ),
    tool(
        "ax_drag",
        "Drag between element references or points on a surface.",
        false,
        Route::Rpc("ax/drag"),
        &[
            Field::required("from", Kind::Target),
            Field::required("to", Kind::Target),
            SURFACE,
        ],
    ),
    tool(
        "ax_action",
        "Run a named accessibility action on an element.",
        false,
        Route::Rpc("ax/action"),
        &[TARGET, SURFACE, Field::required("action", Kind::String)],
    ),
    tool(
        "ax_dialog",
        "Accept or dismiss the active JavaScript dialog on a tab.",
        false,
        Route::Rpc("ax/dialog"),
        &[
            Field::required("surface", Kind::String),
            Field::required("action", Kind::Choice(&["accept", "dismiss"])),
            Field::optional("promptText", Kind::String),
        ],
    ),
    tool(
        "ax_network_start",
        "Start recording network requests for a tab. Specify tabId or surface.",
        false,
        Route::Action("ax/network", "start"),
        &[TAB, SURFACE],
    ),
    tool(
        "ax_network_stop",
        "Stop recording network requests for a tab and return the capture. Specify tabId or surface.",
        false,
        Route::Action("ax/network", "stop"),
        &[TAB, SURFACE],
    ),
    tool(
        "ax_network_requests",
        "List or search captured network requests. Specify tabId or surface.",
        true,
        Route::Action("ax/network", "requests"),
        &[
            TAB,
            SURFACE,
            QUERY,
            Field::optional("method", Kind::String),
            Field::optional("status", Kind::Unsigned),
            Field::optional("offset", Kind::Unsigned),
            Field::optional("limit", Kind::Unsigned),
        ],
    ),
    tool(
        "ax_network_get",
        "Read a captured request by ID. Specify tabId or surface.",
        true,
        Route::Action("ax/network", "get"),
        &[TAB, SURFACE, Field::required("id", Kind::String)],
    ),
    tool(
        "ax_console_logs",
        "Read captured console messages. Specify tabId or surface.",
        true,
        Route::Action("ax/console", "logs"),
        &[
            TAB,
            SURFACE,
            Field::optional("filter", Kind::String),
            Field::optional("levels", Kind::Strings),
            Field::optional("limit", Kind::Unsigned),
        ],
    ),
    tool(
        "ax_console_clear",
        "Clear captured console messages. Specify tabId or surface.",
        false,
        Route::Action("ax/console", "clear"),
        &[
            TAB,
            SURFACE,
            Field::optional("filter", Kind::String),
            Field::optional("levels", Kind::Strings),
            Field::optional("limit", Kind::Unsigned),
        ],
    ),
    tool(
        "browser_status",
        "Read the browser extension connection status.",
        true,
        Route::Rpc("browser/status"),
        &[],
    ),
    tool(
        "browser_get_tabs",
        "List tabs in the current browser bridge session.",
        true,
        Route::Browser("getTabs", true),
        &[],
    ),
    tool(
        "browser_get_user_tabs",
        "List user tabs available to claim in the browser bridge.",
        true,
        Route::Browser("getUserTabs", false),
        &[],
    ),
    tool(
        "browser_create_tab",
        "Create a tab in the current browser bridge session.",
        false,
        Route::Browser("createTab", true),
        &[Field::optional("preferredWindowId", Kind::Integer)],
    ),
    tool(
        "browser_claim_user_tab",
        "Claim a user tab for the current browser bridge session.",
        false,
        Route::Browser("claimUserTab", true),
        &[Field::required("tabId", Kind::Integer)],
    ),
    tool(
        "browser_move_mouse",
        "Move the browser bridge pointer in a tab.",
        false,
        Route::Browser("moveMouse", true),
        &[
            Field::required("tabId", Kind::Integer),
            Field::required("x", Kind::Number),
            Field::required("y", Kind::Number),
            Field::optional("waitForArrival", Kind::Boolean),
        ],
    ),
];
