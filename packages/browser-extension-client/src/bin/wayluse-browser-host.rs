use std::process;

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let code = browser_extension_client::host::run_native_host_cli(&args);
    process::exit(code);
}
