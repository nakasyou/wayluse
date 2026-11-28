use std::ffi::{CString, c_char, c_int};
use std::os::unix::ffi::OsStrExt;
use std::process;
use wayluse_rpc as _;

unsafe extern "C" {
    fn wayland_use_run(argc: c_int, argv: *mut *mut c_char) -> c_int;
}

fn main() {
    // Keep writable, NUL-terminated C arguments alive for the entire call.
    let mut args: Vec<_> = std::env::args_os()
        .map(|arg| CString::new(arg.as_bytes()).unwrap().into_bytes_with_nul())
        .collect();
    let argc = c_int::try_from(args.len()).expect("argument count exceeds C int");
    let mut argv: Vec<*mut c_char> = args.iter_mut().map(|arg| arg.as_mut_ptr().cast()).collect();
    argv.push(std::ptr::null_mut());

    // The C entry point finishes before the argument storage is dropped.
    let status = unsafe { wayland_use_run(argc, argv.as_mut_ptr()) };
    process::exit(status);
}
