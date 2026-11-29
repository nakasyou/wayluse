pub mod atspi_ffi;
pub mod cli_client;
pub mod connect;
pub mod daemon;
mod mcp_http;
mod mcp_stdio;
mod mcp_tokens;
pub mod rpc;
pub mod service;
pub mod wayland_ffi;

pub use cli_client::run_ax_cli;
pub use connect::run_connect_cli;
pub use daemon::{DaemonConfig, default_daemon_socket_path, run_daemon, run_daemon_cli};
pub use mcp_stdio::run_mcp_cli;
pub use mcp_tokens::run_mcp_token_cli;
pub use service::run_service_cli;
