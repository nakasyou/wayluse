use std::process;

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let code = wayluse_daemon::run_daemon_cli(&args);
    process::exit(code);
}
