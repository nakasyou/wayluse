use serde_json::{Value, json};
use std::collections::{HashMap, HashSet, VecDeque};
use std::sync::atomic::{AtomicU64, Ordering};

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum AxErrorCode {
    StaleRef,
    StaleEpoch,
    AmbiguousTarget,
    NotActionable,
    InterruptedByModal,
    UnsupportedSemanticAction,
    BackgroundUnavailable,
    SurfaceNotFound,
    InvalidArgs,
}

impl AxErrorCode {
    pub fn as_str(&self) -> &'static str {
        match self {
            Self::StaleRef => "STALE_REF",
            Self::StaleEpoch => "STALE_EPOCH",
            Self::AmbiguousTarget => "AMBIGUOUS_TARGET",
            Self::NotActionable => "NOT_ACTIONABLE",
            Self::InterruptedByModal => "INTERRUPTED_BY_MODAL",
            Self::UnsupportedSemanticAction => "UNSUPPORTED_SEMANTIC_ACTION",
            Self::BackgroundUnavailable => "BACKGROUND_UNAVAILABLE",
            Self::SurfaceNotFound => "SURFACE_NOT_FOUND",
            Self::InvalidArgs => "INVALID_ARGS",
        }
    }
}

#[derive(Debug, Clone)]
pub struct AxError {
    pub code: AxErrorCode,
    pub message: String,
    pub retryable: bool,
    pub action_may_have_fired: bool,
}

impl AxError {
    pub fn new(code: AxErrorCode, message: impl Into<String>) -> Self {
        let retryable = matches!(code, AxErrorCode::StaleRef | AxErrorCode::StaleEpoch);
        Self {
            code,
            message: message.into(),
            retryable,
            action_may_have_fired: false,
        }
    }

    pub fn with_flags(mut self, retryable: bool, action_may_have_fired: bool) -> Self {
        self.retryable = retryable;
        self.action_may_have_fired = action_may_have_fired;
        self
    }

    pub fn to_json(&self) -> Value {
        json!({
            "code": self.code.as_str(),
            "message": self.message,
            "retryable": self.retryable,
            "action_may_have_fired": self.action_may_have_fired,
        })
    }
}

#[derive(Debug, Clone)]
pub struct AxBounds {
    pub x: f64,
    pub y: f64,
    pub width: f64,
    pub height: f64,
}

impl AxBounds {
    pub fn to_json(&self) -> Value {
        json!({
            "x": self.x,
            "y": self.y,
            "width": self.width,
            "height": self.height,
        })
    }
}

#[derive(Debug, Clone)]
pub struct JsDialogInfo {
    pub id: String,
    pub dialog_type: String,
    pub message: Option<String>,
    pub default_prompt: Option<String>,
}

#[derive(Debug, Clone)]
pub struct UnifiedAxNode {
    pub ref_id: Option<String>,
    pub role: String,
    pub name: Option<String>,
    pub value: Option<String>,
    pub description: Option<String>,
    pub level: Option<u32>,
    pub bounds: Option<AxBounds>,
    pub states: Vec<String>,
    pub actions: Vec<String>,
    pub subsurface: Option<String>,
    pub frame_id: Option<String>,
    pub backend_dom_node_id: Option<i64>,
    pub native_id: Option<String>,
    pub children: Vec<UnifiedAxNode>,
    pub omitted_children: Option<usize>,
    pub diff: Option<String>,
}

impl UnifiedAxNode {
    pub fn to_json(&self) -> Value {
        let mut obj = serde_json::Map::new();
        if let Some(ref r) = self.ref_id {
            obj.insert("ref".into(), Value::String(r.clone()));
        }
        obj.insert("role".into(), Value::String(self.role.clone()));
        if let Some(ref n) = self.name {
            obj.insert("name".into(), Value::String(n.clone()));
        }
        if let Some(ref v) = self.value {
            obj.insert("value".into(), Value::String(v.clone()));
        }
        if let Some(ref d) = self.description {
            obj.insert("description".into(), Value::String(d.clone()));
        }
        if let Some(l) = self.level {
            obj.insert("level".into(), json!(l));
        }
        if let Some(ref b) = self.bounds {
            obj.insert("bounds".into(), b.to_json());
        }
        if !self.states.is_empty() {
            obj.insert("states".into(), json!(self.states));
        }
        if !self.actions.is_empty() {
            obj.insert("actions".into(), json!(self.actions));
        }
        if let Some(ref s) = self.subsurface {
            obj.insert("subsurface".into(), Value::String(s.clone()));
        }
        if let Some(ref f) = self.frame_id {
            obj.insert("frameId".into(), Value::String(f.clone()));
        }
        if let Some(b) = self.backend_dom_node_id {
            obj.insert("backendDOMNodeId".into(), json!(b));
        }
        if let Some(ref nid) = self.native_id {
            obj.insert("nativeId".into(), Value::String(nid.clone()));
        }
        if !self.children.is_empty() {
            obj.insert(
                "children".into(),
                Value::Array(self.children.iter().map(Self::to_json).collect()),
            );
        }
        if let Some(omitted) = self.omitted_children {
            obj.insert("omitted_children".into(), json!(omitted));
        }
        if let Some(ref diff) = self.diff {
            obj.insert("diff".into(), Value::String(diff.clone()));
        }
        Value::Object(obj)
    }
}

#[derive(Debug, Clone)]
pub struct SurfaceInfo {
    pub id: String,
    pub kind: String,
    pub backend: String,
    pub title: String,
    pub app: Option<String>,
    pub url: Option<String>,
    pub viewport_width: u32,
    pub viewport_height: u32,
    pub epoch: String,
}

impl SurfaceInfo {
    pub fn to_json(&self) -> Value {
        let mut obj = serde_json::Map::new();
        obj.insert("id".into(), Value::String(self.id.clone()));
        obj.insert("kind".into(), Value::String(self.kind.clone()));
        obj.insert("backend".into(), Value::String(self.backend.clone()));
        obj.insert("title".into(), Value::String(self.title.clone()));
        if let Some(ref a) = self.app {
            obj.insert("app".into(), Value::String(a.clone()));
        }
        if let Some(ref u) = self.url {
            obj.insert("url".into(), Value::String(u.clone()));
        }
        obj.insert(
            "viewport".into(),
            json!({ "width": self.viewport_width, "height": self.viewport_height }),
        );
        obj.insert("epoch".into(), Value::String(self.epoch.clone()));
        Value::Object(obj)
    }
}

#[derive(Debug, Clone)]
pub struct SnapshotEnvelope {
    pub surface: SurfaceInfo,
    pub snapshot_id: String,
    pub diff_from: Option<String>,
    pub modals: Vec<UnifiedAxNode>,
    pub tree: UnifiedAxNode,
}

impl SnapshotEnvelope {
    pub fn to_json(&self) -> Value {
        let mut obj = serde_json::Map::new();
        obj.insert("ok".into(), Value::Bool(true));
        obj.insert("surface".into(), self.surface.to_json());
        obj.insert("snapshot_id".into(), Value::String(self.snapshot_id.clone()));
        if let Some(ref df) = self.diff_from {
            obj.insert("diff_from".into(), Value::String(df.clone()));
        }
        obj.insert(
            "modals".into(),
            Value::Array(self.modals.iter().map(UnifiedAxNode::to_json).collect()),
        );
        obj.insert("tree".into(), self.tree.to_json());
        Value::Object(obj)
    }
}

#[derive(Debug, Clone, Default)]
pub struct SnapshotOptions {
    pub interactive: bool,
    pub compact: bool,
    pub skeleton_depth: Option<usize>,
    pub root: Option<String>,
    pub query: Option<String>,
    pub diff: bool,
    pub disable_diffing: bool,
    pub deep: bool,
}

impl SnapshotOptions {
    pub fn from_json(v: &Value) -> Self {
        let skeleton_depth = match v.get("skeleton") {
            Some(Value::Bool(true)) => Some(3),
            Some(Value::Number(n)) => n.as_u64().map(|d| d as usize),
            _ => None,
        };
        Self {
            interactive: v.get("interactive").and_then(Value::as_bool).unwrap_or(false),
            compact: v.get("compact").and_then(Value::as_bool).unwrap_or(true),
            skeleton_depth,
            root: v.get("root").and_then(Value::as_str).map(str::to_string),
            query: v.get("query").and_then(Value::as_str).map(str::to_string),
            diff: v.get("diff").and_then(Value::as_bool).unwrap_or(false),
            disable_diffing: v
                .get("disableDiffing")
                .and_then(Value::as_bool)
                .unwrap_or(false),
            deep: v.get("deep").and_then(Value::as_bool).unwrap_or(false),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParsedRef {
    pub snapshot_id: Option<String>,
    pub node_id: String,
    pub raw: String,
}

pub fn parse_ref(input: &str) -> Option<ParsedRef> {
    let trimmed = input.trim();
    let body = trimmed.strip_prefix('@').unwrap_or(trimmed);
    if body.is_empty() {
        return None;
    }
    if let Some((snap, id)) = body.split_once(':') {
        if snap.is_empty()
            || id.is_empty()
            || snap.chars().any(char::is_whitespace)
            || id.chars().any(char::is_whitespace)
        {
            return None;
        }
        return Some(ParsedRef {
            snapshot_id: Some(snap.to_string()),
            node_id: id.to_string(),
            raw: trimmed.to_string(),
        });
    }
    if body
        .chars()
        .all(|c| c.is_ascii_alphanumeric() || c == '_' || c == '-')
    {
        return Some(ParsedRef {
            snapshot_id: None,
            node_id: body.to_string(),
            raw: trimmed.to_string(),
        });
    }
    None
}

fn interactive_roles() -> HashSet<&'static str> {
    HashSet::from([
        "button",
        "link",
        "textbox",
        "searchbox",
        "textarea",
        "combobox",
        "listbox",
        "option",
        "checkbox",
        "radio",
        "switch",
        "slider",
        "spinbutton",
        "tab",
        "menuitem",
        "menuitemcheckbox",
        "menuitemradio",
        "treeitem",
        "gridcell",
        "push_button",
        "toggle_button",
        "check_box",
        "radio_button",
        "text",
        "entry",
        "password_text",
        "combo_box",
        "menu_item",
        "page_tab",
        "spin_button",
        "tree_item",
        "list_item",
    ])
}

fn context_roles() -> HashSet<&'static str> {
    HashSet::from([
        "heading",
        "dialog",
        "alertdialog",
        "window",
        "frame",
        "main",
        "navigation",
        "banner",
        "form",
        "search",
        "iframe",
        "document",
        "web_document",
        "document_web",
        "document_frame",
        "html_container",
        "embedded",
    ])
}

pub fn is_web_container_role(role: &str) -> bool {
    matches!(
        role.to_ascii_lowercase().as_str(),
        "web_document" | "document_web" | "document_frame" | "html_container" | "embedded"
    )
}

fn compactable_roles() -> HashSet<&'static str> {
    HashSet::from([
        "generic",
        "group",
        "panel",
        "section",
        "none",
        "presentation",
        "div",
        "span",
        "filler",
    ])
}

pub fn is_interactive_node(node: &UnifiedAxNode) -> bool {
    let role = node.role.to_ascii_lowercase();
    if interactive_roles().contains(role.as_str()) {
        return true;
    }
    if !node.actions.is_empty() {
        return true;
    }
    node.states.iter().any(|s| s == "editable" || s == "focusable")
}

fn is_context_node(node: &UnifiedAxNode) -> bool {
    let role = node.role.to_ascii_lowercase();
    context_roles().contains(role.as_str()) || node.subsurface.is_some()
}

fn is_compactable_wrapper(node: &UnifiedAxNode) -> bool {
    let role = node.role.to_ascii_lowercase();
    if !compactable_roles().contains(role.as_str()) {
        return false;
    }
    if node.name.as_deref().is_some_and(|n| !n.trim().is_empty()) {
        return false;
    }
    if node.value.as_deref().is_some_and(|v| !v.trim().is_empty()) {
        return false;
    }
    node.actions.is_empty() && node.subsurface.is_none()
}

fn filter_interactive(node: &UnifiedAxNode, is_root: bool) -> Option<UnifiedAxNode> {
    let children: Vec<UnifiedAxNode> = node
        .children
        .iter()
        .filter_map(|c| filter_interactive(c, false))
        .collect();
    let keep = is_root || is_interactive_node(node) || is_context_node(node) || !children.is_empty();
    if !keep {
        return None;
    }
    let mut copy = node.clone();
    copy.children = children;
    Some(copy)
}

fn compact_wrappers(node: &UnifiedAxNode, is_root: bool) -> Vec<UnifiedAxNode> {
    let mut compacted = Vec::new();
    for child in &node.children {
        compacted.extend(compact_wrappers(child, false));
    }
    if !is_root && is_compactable_wrapper(node) {
        return compacted;
    }
    let mut copy = node.clone();
    copy.children = compacted;
    vec![copy]
}

fn count_descendants(node: &UnifiedAxNode) -> usize {
    node.children
        .iter()
        .map(|c| 1 + count_descendants(c))
        .sum()
}

fn apply_skeleton(node: &UnifiedAxNode, max_depth: usize, depth: usize) -> UnifiedAxNode {
    if depth >= max_depth && !node.children.is_empty() {
        let mut copy = node.clone();
        copy.omitted_children = Some(count_descendants(node));
        copy.children = Vec::new();
        return copy;
    }
    let mut copy = node.clone();
    copy.children = node
        .children
        .iter()
        .map(|c| apply_skeleton(c, max_depth, depth + 1))
        .collect();
    copy
}

fn node_matches_query(node: &UnifiedAxNode, q: &str) -> bool {
    [
        node.name.as_deref(),
        Some(node.role.as_str()),
        node.value.as_deref(),
        node.description.as_deref(),
        node.subsurface.as_deref(),
    ]
    .into_iter()
    .flatten()
    .any(|f| f.to_ascii_lowercase().contains(q))
}

fn subtree_matches_query(node: &UnifiedAxNode, q: &str) -> bool {
    node_matches_query(node, q)
        || node
            .children
            .iter()
            .any(|c| subtree_matches_query(c, q))
}

fn apply_query(node: &UnifiedAxNode, q: &str) -> UnifiedAxNode {
    if node_matches_query(node, q) {
        return node.clone();
    }
    let mut copy = node.clone();
    copy.children = node
        .children
        .iter()
        .filter(|c| subtree_matches_query(c, q))
        .map(|c| apply_query(c, q))
        .collect();
    copy
}

fn find_node_by_ref<'a>(node: &'a UnifiedAxNode, ref_or_id: &str) -> Option<&'a UnifiedAxNode> {
    let target_id = parse_ref(ref_or_id)
        .map(|p| p.node_id)
        .unwrap_or_else(|| ref_or_id.to_string());
    if let Some(ref r) = node.ref_id {
        if r == ref_or_id || parse_ref(r).is_some_and(|p| p.node_id == target_id) {
            return Some(node);
        }
    }
    for child in &node.children {
        if let Some(found) = find_node_by_ref(child, ref_or_id) {
            return Some(found);
        }
    }
    None
}

fn node_signature(node: &UnifiedAxNode) -> String {
    format!(
        "{}|{}|{}|{}",
        node.role,
        node.name.as_deref().unwrap_or(""),
        node.value.as_deref().unwrap_or(""),
        node.states.join(","),
    )
}

fn compute_diff_tree(
    current: &UnifiedAxNode,
    previous: Option<&UnifiedAxNode>,
    is_root: bool,
) -> Option<UnifiedAxNode> {
    let Some(prev) = previous else {
        let mut copy = current.clone();
        copy.diff = Some("added".into());
        return Some(copy);
    };

    let mut diff_children = Vec::new();
    for (idx, curr_child) in current.children.iter().enumerate() {
        let prev_child = prev
            .children
            .iter()
            .find(|p| {
                p.role == curr_child.role
                    && p.name.as_deref().unwrap_or("") == curr_child.name.as_deref().unwrap_or("")
                    && p.native_id.as_deref().unwrap_or("")
                        == curr_child.native_id.as_deref().unwrap_or("")
            })
            .or_else(|| prev.children.get(idx));
        if let Some(cd) = compute_diff_tree(curr_child, prev_child, false) {
            diff_children.push(cd);
        }
    }

    let self_changed = node_signature(current) != node_signature(prev);
    if !is_root && !self_changed && diff_children.is_empty() {
        return None;
    }

    let mut copy = current.clone();
    if self_changed {
        copy.diff = Some("changed".into());
    }
    copy.children = diff_children;
    Some(copy)
}

pub fn assign_snapshot_refs(
    node: &UnifiedAxNode,
    snapshot_id: &str,
    counter: &mut usize,
) -> UnifiedAxNode {
    let should_ref = is_interactive_node(node)
        || node.role == "heading"
        || node.role == "dialog"
        || node.role == "alertdialog"
        || node.subsurface.is_some();

    let mut copy = node.clone();
    if should_ref {
        copy.ref_id = Some(format!("@{snapshot_id}:{}", *counter));
        *counter += 1;
    }
    copy.children = node
        .children
        .iter()
        .map(|c| assign_snapshot_refs(c, snapshot_id, counter))
        .collect();
    copy
}

pub fn transform_tree(
    raw_tree: &UnifiedAxNode,
    options: &SnapshotOptions,
    previous_tree: Option<&UnifiedAxNode>,
) -> Result<UnifiedAxNode, AxError> {
    let mut tree = raw_tree.clone();

    if let Some(ref root_ref) = options.root {
        let sub = find_node_by_ref(&tree, root_ref).ok_or_else(|| {
            AxError::new(
                AxErrorCode::StaleRef,
                format!("Root ref {root_ref} not found in snapshot"),
            )
        })?;
        tree = sub.clone();
    }

    if let Some(ref q) = options.query {
        let trimmed = q.trim().to_ascii_lowercase();
        if !trimmed.is_empty() {
            tree = apply_query(&tree, &trimmed);
        }
    }

    if options.interactive {
        tree = filter_interactive(&tree, true).unwrap_or_else(|| {
            let mut copy = tree.clone();
            copy.children.clear();
            copy
        });
    }

    if options.compact {
        if let Some(first) = compact_wrappers(&tree, true).into_iter().next() {
            tree = first;
        }
    }

    if let Some(depth) = options.skeleton_depth {
        tree = apply_skeleton(&tree, depth, 0);
    }

    if options.diff
        && !options.disable_diffing
        && let Some(prev) = previous_tree
    {
        tree = compute_diff_tree(&tree, Some(prev), true).unwrap_or_else(|| {
            let mut copy = tree.clone();
            copy.children.clear();
            copy
        });
    }

    Ok(tree)
}

pub fn format_unified_node(node: &UnifiedAxNode, indent: usize) -> String {
    let pad = "  ".repeat(indent);
    let prefix = match node.diff.as_deref() {
        Some("added") => "+ ",
        Some("changed") => "~ ",
        _ => "- ",
    };
    let mut parts = vec![format!("{pad}{prefix}{}", node.role)];
    if let Some(ref n) = node.name
        && !n.is_empty()
    {
        parts.push(serde_json::to_string(n).unwrap_or_else(|_| format!("\"{n}\"")));
    }
    if let Some(ref r) = node.ref_id {
        parts.push(format!("[{r}]"));
    }
    if let Some(lvl) = node.level {
        parts.push(format!("[lvl={lvl}]"));
    }
    if !node.states.is_empty() {
        parts.push(format!("({})", node.states.join(", ")));
    }
    if let Some(ref v) = node.value
        && !v.is_empty()
    {
        parts.push(format!(
            "val={}",
            serde_json::to_string(v).unwrap_or_else(|_| format!("\"{v}\""))
        ));
    }
    if !node.actions.is_empty() {
        parts.push(format!("{{{}}}", node.actions.join(", ")));
    }
    if let Some(ref sub) = node.subsurface {
        parts.push(format!("[subsurface={sub}]"));
    }
    if let Some(omitted) = node.omitted_children
        && omitted > 0
    {
        parts.push(format!("[+{omitted} children]"));
    }

    let mut lines = vec![parts.join(" ")];
    for child in &node.children {
        lines.push(format_unified_node(child, indent + 1));
    }
    lines.join("\n")
}

pub fn format_snapshot_envelope(env: &SnapshotEnvelope) -> String {
    let mut header = vec![
        format!("# surface={}", env.surface.id),
        format!("snap={}", env.snapshot_id),
        format!("epoch={}", env.surface.epoch),
    ];
    if let Some(ref url) = env.surface.url {
        header.push(format!(
            "url={}",
            serde_json::to_string(url).unwrap_or_default()
        ));
    }
    header.push(format!(
        "title={}",
        serde_json::to_string(&env.surface.title).unwrap_or_default()
    ));
    header.push(format!(
        "viewport={}x{}",
        env.surface.viewport_width, env.surface.viewport_height
    ));
    if let Some(ref df) = env.diff_from {
        header.push(format!("diff_from={df}"));
    }

    let mut lines = vec![header.join(" ")];
    for modal in &env.modals {
        let rendered = format_unified_node(modal, 0);
        let stripped = rendered.strip_prefix("- ").unwrap_or(&rendered);
        lines.push(format!("! modal {stripped}"));
    }
    lines.push(format_unified_node(&env.tree, 0));
    lines.join("\n")
}

// ---- CDP AX tree conversion ----

fn normalize_cdp_role(raw: Option<&str>) -> String {
    let Some(r) = raw else {
        return "generic".to_string();
    };
    match r {
        "RootWebArea" => "document".to_string(),
        "GenericContainer" => "generic".to_string(),
        "LayoutTable" => "table".to_string(),
        "LayoutTableRow" => "row".to_string(),
        "LayoutTableCell" => "cell".to_string(),
        "StaticText" | "LineBreak" => "static_text".to_string(),
        "TextField" => "textbox".to_string(),
        "SearchBox" => "searchbox".to_string(),
        "ComboBoxGrouping" | "ComboBoxMenuButton" | "TextFieldWithComboBox" | "PopUpButton" => {
            "combobox".to_string()
        }
        "CheckBox" => "checkbox".to_string(),
        "RadioButton" => "radio".to_string(),
        "ToggleButton" => "switch".to_string(),
        "MenuListPopup" | "ListBox" => "listbox".to_string(),
        "MenuListOption" | "ListBoxOption" => "option".to_string(),
        "ListItem" => "listitem".to_string(),
        "DisclosureTriangle" => "button".to_string(),
        "Iframe" => "iframe".to_string(),
        other => {
            let mut chars = other.chars();
            match chars.next() {
                Some(first) => format!("{}{}", first.to_ascii_lowercase(), chars.as_str()),
                None => "generic".to_string(),
            }
        }
    }
}

fn cdp_ax_str(v: Option<&Value>) -> Option<String> {
    let val = v?.get("value")?;
    if val.is_null() {
        return None;
    }
    let s = if let Some(s) = val.as_str() {
        s.to_string()
    } else if val.is_number() || val.is_boolean() {
        val.to_string()
    } else {
        serde_json::to_string(val).ok()?
    };
    if s.is_empty() { None } else { Some(s) }
}

fn cdp_prop_bool(props: Option<&Vec<Value>>, name: &str) -> Option<bool> {
    let p = props?
        .iter()
        .find(|p| p.get("name").and_then(Value::as_str) == Some(name))?;
    let val = p.get("value")?.get("value")?;
    if let Some(b) = val.as_bool() {
        return Some(b);
    }
    match val.as_str() {
        Some("true") => Some(true),
        Some("false") => Some(false),
        _ => None,
    }
}

fn cdp_prop_u32(props: Option<&Vec<Value>>, name: &str) -> Option<u32> {
    let p = props?
        .iter()
        .find(|p| p.get("name").and_then(Value::as_str) == Some(name))?;
    p.get("value")?.get("value")?.as_u64().map(|n| n as u32)
}

pub fn build_unified_tree_from_cdp(nodes: &[Value]) -> UnifiedAxNode {
    if nodes.is_empty() {
        return UnifiedAxNode {
            ref_id: None,
            role: "document".into(),
            name: None,
            value: None,
            description: None,
            level: None,
            bounds: None,
            states: Vec::new(),
            actions: Vec::new(),
            subsurface: None,
            frame_id: None,
            backend_dom_node_id: None,
            native_id: None,
            children: Vec::new(),
            omitted_children: None,
            diff: None,
        };
    }

    let mut by_id: HashMap<&str, &Value> = HashMap::new();
    for n in nodes {
        if let Some(nid) = n.get("nodeId").and_then(Value::as_str) {
            by_id.insert(nid, n);
        }
    }

    let root = nodes
        .iter()
        .find(|n| {
            n.get("parentId")
                .and_then(Value::as_str)
                .is_none_or(|pid| !by_id.contains_key(pid))
        })
        .unwrap_or(&nodes[0]);

    let clickable = HashSet::from([
        "button",
        "link",
        "checkbox",
        "radio",
        "switch",
        "tab",
        "menuitem",
        "menuitemcheckbox",
        "menuitemradio",
        "option",
        "treeitem",
        "combobox",
    ]);
    let editable = HashSet::from(["textbox", "searchbox", "textarea", "combobox", "spinbutton"]);

    fn convert<'a>(
        cdp_node: &'a Value,
        by_id: &HashMap<&'a str, &'a Value>,
        clickable: &HashSet<&'static str>,
        editable: &HashSet<&'static str>,
    ) -> Vec<UnifiedAxNode> {
        let raw_role = cdp_node
            .get("role")
            .and_then(|r| r.get("value"))
            .and_then(Value::as_str);
        if matches!(raw_role, Some("InlineTextBox") | Some("Ignored")) {
            return Vec::new();
        }

        let mut children = Vec::new();
        if let Some(cids) = cdp_node.get("childIds").and_then(Value::as_array) {
            for cid in cids {
                if let Some(cid_str) = cid.as_str()
                    && let Some(child) = by_id.get(cid_str)
                {
                    children.extend(convert(child, by_id, clickable, editable));
                }
            }
        }

        if cdp_node
            .get("ignored")
            .and_then(Value::as_bool)
            .unwrap_or(false)
        {
            return children;
        }

        let role = normalize_cdp_role(raw_role);
        let name = cdp_ax_str(cdp_node.get("name"));
        let value = cdp_ax_str(cdp_node.get("value"));
        let description = cdp_ax_str(cdp_node.get("description"));
        let props = cdp_node.get("properties").and_then(Value::as_array);
        let level = cdp_prop_u32(props, "level");

        if role == "static_text" && name.is_none() && value.is_none() {
            return children;
        }

        let mut states = Vec::new();
        if cdp_prop_bool(props, "focused") == Some(true) {
            states.push("focused".into());
        }
        if cdp_prop_bool(props, "focusable") == Some(true) {
            states.push("focusable".into());
        }
        if cdp_prop_bool(props, "editable") == Some(true) || editable.contains(role.as_str()) {
            states.push("editable".into());
        }
        let disabled = cdp_prop_bool(props, "disabled") == Some(true);
        if disabled {
            states.push("disabled".into());
        } else {
            states.push("enabled".into());
        }
        if cdp_prop_bool(props, "checked") == Some(true) {
            states.push("checked".into());
        }
        if cdp_prop_bool(props, "expanded") == Some(true) {
            states.push("expanded".into());
        }
        if cdp_prop_bool(props, "selected") == Some(true) {
            states.push("selected".into());
        }
        if cdp_prop_bool(props, "required") == Some(true) {
            states.push("required".into());
        }
        if cdp_prop_bool(props, "readonly") == Some(true) {
            states.push("readonly".into());
        }

        let mut actions = Vec::new();
        if !disabled {
            if clickable.contains(role.as_str()) {
                actions.push("click".into());
            }
            if editable.contains(role.as_str()) && !states.iter().any(|s| s == "readonly") {
                actions.push("set_value".into());
            }
            if role == "checkbox" || role == "switch" {
                actions.push("toggle".into());
            }
            if role == "combobox" || role == "listbox" {
                actions.push("select".into());
            }
        }

        vec![UnifiedAxNode {
            ref_id: None,
            role,
            name,
            value,
            description,
            level,
            bounds: None,
            states,
            actions,
            subsurface: None,
            frame_id: cdp_node
                .get("frameId")
                .and_then(Value::as_str)
                .map(str::to_string),
            backend_dom_node_id: cdp_node.get("backendDOMNodeId").and_then(Value::as_i64),
            native_id: None,
            children,
            omitted_children: None,
            diff: None,
        }]
    }

    let mut roots = convert(root, &by_id, &clickable, &editable);
    if roots.len() == 1 {
        roots.pop().unwrap()
    } else {
        UnifiedAxNode {
            ref_id: None,
            role: "document".into(),
            name: None,
            value: None,
            description: None,
            level: None,
            bounds: None,
            states: Vec::new(),
            actions: Vec::new(),
            subsurface: None,
            frame_id: None,
            backend_dom_node_id: None,
            native_id: None,
            children: roots,
            omitted_children: None,
            diff: None,
        }
    }
}

pub fn build_js_dialog_modal(dialog: &JsDialogInfo, snapshot_id: &str) -> UnifiedAxNode {
    let mut children = Vec::new();
    if dialog.dialog_type == "prompt" {
        children.push(UnifiedAxNode {
            ref_id: Some(format!("@{snapshot_id}:d_input")),
            role: "textbox".into(),
            name: Some("Prompt input".into()),
            value: Some(dialog.default_prompt.clone().unwrap_or_default()),
            description: None,
            level: None,
            bounds: None,
            states: vec!["editable".into(), "enabled".into(), "focused".into()],
            actions: vec!["set_value".into()],
            subsurface: None,
            frame_id: None,
            backend_dom_node_id: None,
            native_id: Some(format!("js-dialog:{}:prompt", dialog.id)),
            children: Vec::new(),
            omitted_children: None,
            diff: None,
        });
    }
    if matches!(
        dialog.dialog_type.as_str(),
        "confirm" | "prompt" | "beforeunload"
    ) {
        children.push(UnifiedAxNode {
            ref_id: Some(format!("@{snapshot_id}:d_cancel")),
            role: "button".into(),
            name: Some("Cancel".into()),
            value: None,
            description: None,
            level: None,
            bounds: None,
            states: vec!["enabled".into()],
            actions: vec!["click".into()],
            subsurface: None,
            frame_id: None,
            backend_dom_node_id: None,
            native_id: Some(format!("js-dialog:{}:dismiss", dialog.id)),
            children: Vec::new(),
            omitted_children: None,
            diff: None,
        });
    }
    children.push(UnifiedAxNode {
        ref_id: Some(format!("@{snapshot_id}:d_ok")),
        role: "button".into(),
        name: Some("OK".into()),
        value: None,
        description: None,
        level: None,
        bounds: None,
        states: vec!["enabled".into()],
        actions: vec!["click".into()],
        subsurface: None,
        frame_id: None,
        backend_dom_node_id: None,
        native_id: Some(format!("js-dialog:{}:accept", dialog.id)),
        children: Vec::new(),
        omitted_children: None,
        diff: None,
    });

    UnifiedAxNode {
        ref_id: Some(format!("@{snapshot_id}:d0")),
        role: "dialog".into(),
        name: Some(
            dialog
                .message
                .clone()
                .unwrap_or_else(|| format!("JavaScript {}", dialog.dialog_type)),
        ),
        value: None,
        description: None,
        level: None,
        bounds: None,
        states: vec!["blocking".into(), "enabled".into()],
        actions: Vec::new(),
        subsurface: None,
        frame_id: None,
        backend_dom_node_id: None,
        native_id: Some(format!("js-dialog:{}", dialog.id)),
        children,
        omitted_children: None,
        diff: None,
    }
}

// ---- SnapshotStore & target resolution ----

static SNAP_SEQ: AtomicU64 = AtomicU64::new(1);

pub fn next_snapshot_id() -> String {
    let n = SNAP_SEQ.fetch_add(1, Ordering::Relaxed);
    format!("s{n:03}")
}

#[derive(Debug, Clone)]
pub struct StoredNodeEntry {
    pub node: UnifiedAxNode,
    pub surface_id: String,
    pub snapshot_id: String,
    pub epoch: String,
}

#[derive(Debug, Clone)]
pub struct StoredSnapshot {
    pub snapshot_id: String,
    pub surface_id: String,
    pub epoch: String,
    pub tree: UnifiedAxNode,
    pub modals: Vec<UnifiedAxNode>,
    pub nodes_by_id: HashMap<String, StoredNodeEntry>,
}

#[derive(Debug, Clone)]
pub enum ResolvedTarget {
    Node(StoredNodeEntry),
    Point { x: f64, y: f64 },
}

pub struct SnapshotStore {
    by_snap_id: HashMap<String, StoredSnapshot>,
    order: VecDeque<String>,
    latest_by_surface: HashMap<String, String>,
    max_snapshots: usize,
}

impl Default for SnapshotStore {
    fn default() -> Self {
        Self::new(64)
    }
}

impl SnapshotStore {
    pub fn new(max_snapshots: usize) -> Self {
        Self {
            by_snap_id: HashMap::new(),
            order: VecDeque::new(),
            latest_by_surface: HashMap::new(),
            max_snapshots,
        }
    }

    pub fn record(
        &mut self,
        surface: &SurfaceInfo,
        snapshot_id: &str,
        tree: &UnifiedAxNode,
        modals: &[UnifiedAxNode],
    ) {
        let mut nodes_by_id = HashMap::new();
        fn index_node(
            node: &UnifiedAxNode,
            surface_id: &str,
            snapshot_id: &str,
            epoch: &str,
            out: &mut HashMap<String, StoredNodeEntry>,
        ) {
            if let Some(ref r) = node.ref_id
                && let Some(parsed) = parse_ref(r)
            {
                out.insert(
                    parsed.node_id,
                    StoredNodeEntry {
                        node: node.clone(),
                        surface_id: surface_id.to_string(),
                        snapshot_id: snapshot_id.to_string(),
                        epoch: epoch.to_string(),
                    },
                );
            }
            for child in &node.children {
                index_node(child, surface_id, snapshot_id, epoch, out);
            }
        }
        for modal in modals {
            index_node(modal, &surface.id, snapshot_id, &surface.epoch, &mut nodes_by_id);
        }
        index_node(tree, &surface.id, snapshot_id, &surface.epoch, &mut nodes_by_id);

        let entry = StoredSnapshot {
            snapshot_id: snapshot_id.to_string(),
            surface_id: surface.id.clone(),
            epoch: surface.epoch.clone(),
            tree: tree.clone(),
            modals: modals.to_vec(),
            nodes_by_id,
        };
        if !self.by_snap_id.contains_key(snapshot_id) {
            self.order.push_back(snapshot_id.to_string());
        }
        self.by_snap_id.insert(snapshot_id.to_string(), entry);
        self.latest_by_surface
            .insert(surface.id.clone(), snapshot_id.to_string());

        while self.by_snap_id.len() > self.max_snapshots {
            if let Some(oldest) = self.order.pop_front()
                && oldest != snapshot_id
            {
                self.by_snap_id.remove(&oldest);
            }
        }
    }

    pub fn latest_for_surface(&self, surface_id: &str) -> Option<&StoredSnapshot> {
        let sid = self.latest_by_surface.get(surface_id)?;
        self.by_snap_id.get(sid)
    }

    pub fn surface_for_snapshot(&self, snapshot_id: &str) -> Option<&str> {
        self.by_snap_id
            .get(snapshot_id)
            .map(|s| s.surface_id.as_str())
    }

    pub fn resolve_ref(
        &self,
        ref_str: &str,
        surface_id: Option<&str>,
        current_epoch: Option<&str>,
    ) -> Result<StoredNodeEntry, AxError> {
        let parsed = parse_ref(ref_str).ok_or_else(|| {
            AxError::new(
                AxErrorCode::InvalidArgs,
                format!("Invalid ref syntax: {ref_str:?}"),
            )
        })?;
        let snap = if let Some(ref sid) = parsed.snapshot_id {
            self.by_snap_id.get(sid).ok_or_else(|| {
                AxError::new(
                    AxErrorCode::StaleRef,
                    format!("Snapshot {sid} not found or expired"),
                )
            })?
        } else if let Some(surf) = surface_id {
            self.latest_for_surface(surf).ok_or_else(|| {
                AxError::new(
                    AxErrorCode::StaleRef,
                    format!("No snapshot recorded for surface {surf}"),
                )
            })?
        } else {
            return Err(AxError::new(
                AxErrorCode::InvalidArgs,
                format!("Cannot resolve bare ref {ref_str} without target surface"),
            ));
        };

        if let Some(expected_surf) = surface_id
            && snap.surface_id != expected_surf
        {
            return Err(AxError::new(
                AxErrorCode::StaleRef,
                format!("Ref {ref_str} belongs to surface {}, not {expected_surf}", snap.surface_id),
            ));
        }

        if let Some(epoch) = current_epoch
            && snap.epoch != epoch
        {
            return Err(AxError::new(
                AxErrorCode::StaleEpoch,
                format!(
                    "Snapshot {} epoch ({}) no longer matches current epoch ({epoch}); re-snapshot before acting",
                    snap.snapshot_id, snap.epoch
                ),
            ));
        }

        snap.nodes_by_id
            .get(&parsed.node_id)
            .cloned()
            .ok_or_else(|| {
                AxError::new(
                    AxErrorCode::StaleRef,
                    format!("Element {ref_str} not found in snapshot {}", snap.snapshot_id),
                )
            })
    }

    pub fn resolve_target(
        &self,
        target: &Value,
        surface_id: &str,
        current_epoch: Option<&str>,
    ) -> Result<ResolvedTarget, AxError> {
        if let Some(arr) = target.as_array()
            && arr.len() == 2
            && let (Some(x), Some(y)) = (arr[0].as_f64(), arr[1].as_f64())
        {
            return Ok(ResolvedTarget::Point { x, y });
        }
        if let Some(num) = target.as_u64() {
            return Ok(ResolvedTarget::Node(self.resolve_ref(
                &format!("@{num}"),
                Some(surface_id),
                current_epoch,
            )?));
        }
        if let Some(s) = target.as_str() {
            let trimmed = s.trim();
            if let Some((lx, ly)) = trimmed.split_once(',')
                && let (Ok(x), Ok(y)) = (lx.trim().parse::<f64>(), ly.trim().parse::<f64>())
            {
                return Ok(ResolvedTarget::Point { x, y });
            }
            if let Some(rest) = trimmed.strip_prefix("role:") {
                let (role, name) = if let Some((r, cond)) = rest.split_once("[name=") {
                    let clean_name = cond
                        .trim_end_matches(']')
                        .trim()
                        .trim_matches('"')
                        .trim_matches('\'');
                    (r.trim(), Some(clean_name))
                } else {
                    (rest.trim(), None)
                };
                return self.resolve_role(surface_id, current_epoch, role, name, false);
            }
            return Ok(ResolvedTarget::Node(self.resolve_ref(
                trimmed,
                Some(surface_id),
                current_epoch,
            )?));
        }
        if let Some(obj) = target.as_object()
            && let Some(role) = obj.get("role").and_then(Value::as_str)
        {
            let name = obj.get("name").and_then(Value::as_str);
            let exact = obj.get("exact").and_then(Value::as_bool).unwrap_or(false);
            return self.resolve_role(surface_id, current_epoch, role, name, exact);
        }
        Err(AxError::new(
            AxErrorCode::InvalidArgs,
            format!("Unsupported target format: {target}"),
        ))
    }

    fn resolve_role(
        &self,
        surface_id: &str,
        current_epoch: Option<&str>,
        role: &str,
        name: Option<&str>,
        exact: bool,
    ) -> Result<ResolvedTarget, AxError> {
        let snap = self.latest_for_surface(surface_id).ok_or_else(|| {
            AxError::new(
                AxErrorCode::StaleRef,
                format!("No snapshot available for surface {surface_id}"),
            )
        })?;
        if let Some(epoch) = current_epoch
            && snap.epoch != epoch
        {
            return Err(AxError::new(
                AxErrorCode::StaleEpoch,
                format!("Snapshot {} is stale; take a fresh snapshot", snap.snapshot_id),
            ));
        }

        fn collect<'a>(
            node: &'a UnifiedAxNode,
            role: &str,
            name: Option<&str>,
            exact: bool,
            out: &mut Vec<&'a UnifiedAxNode>,
        ) {
            if node.role.eq_ignore_ascii_case(role) {
                let matched = match name {
                    None => true,
                    Some(q) => {
                        let actual = node.name.as_deref().unwrap_or("");
                        if exact {
                            actual == q
                        } else {
                            actual.to_ascii_lowercase().contains(&q.to_ascii_lowercase())
                        }
                    }
                };
                if matched {
                    out.push(node);
                }
            }
            for child in &node.children {
                collect(child, role, name, exact, out);
            }
        }

        let mut matches = Vec::new();
        for m in &snap.modals {
            collect(m, role, name, exact, &mut matches);
        }
        collect(&snap.tree, role, name, exact, &mut matches);

        if matches.is_empty() {
            return Err(AxError::new(
                AxErrorCode::StaleRef,
                format!("No element matched role={role}"),
            ));
        }
        if matches.len() > 1 {
            let preview: Vec<String> = matches
                .iter()
                .take(4)
                .map(|m| {
                    m.ref_id
                        .clone()
                        .or_else(|| m.name.clone())
                        .unwrap_or_else(|| m.role.clone())
                })
                .collect();
            return Err(AxError::new(
                AxErrorCode::AmbiguousTarget,
                format!(
                    "Locator role={role} matched {} elements ({}); use a specific @ref",
                    matches.len(),
                    preview.join(", ")
                ),
            ));
        }
        let matched = matches[0];
        let ref_str = matched.ref_id.as_deref().ok_or_else(|| {
            AxError::new(
                AxErrorCode::NotActionable,
                format!("Matched {} has no addressable ref", matched.role),
            )
        })?;
        Ok(ResolvedTarget::Node(self.resolve_ref(
            ref_str,
            Some(surface_id),
            current_epoch,
        )?))
    }
}
