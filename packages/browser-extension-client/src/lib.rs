pub mod ax;
pub mod client;
pub mod framing;
pub mod host;

pub use ax::{
    AxBounds, AxError, AxErrorCode, JsDialogInfo, SnapshotEnvelope, SnapshotOptions, SnapshotStore,
    SurfaceInfo, UnifiedAxNode, assign_snapshot_refs, build_js_dialog_modal,
    build_unified_tree_from_cdp, format_snapshot_envelope, next_snapshot_id, parse_ref,
    transform_tree,
};
pub use client::BrowserExtensionClient;
pub use framing::{MAX_FRAME_BYTES, encode_frame, read_frame, write_frame};
pub use host::{default_socket_path, run_native_host, run_native_host_cli};
