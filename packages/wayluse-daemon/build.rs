use std::path::PathBuf;
use std::process::Command;
use std::{env, fs};

fn run(command: &mut Command) {
    let status = command.status().expect("could not start native build tool");
    assert!(status.success(), "{command:?} failed with {status}");
}

fn main() {
    const CORE: &str = "../wayland-use";
    for entry in fs::read_dir(CORE).expect("could not list native headers") {
        let path = entry.expect("could not read native directory entry").path();
        if path.extension().is_some_and(|ext| ext == "h") {
            println!("cargo:rerun-if-changed={}", path.display());
        }
    }
    println!("cargo:rerun-if-env-changed=CC");
    println!("cargo:rerun-if-env-changed=AR");

    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let cc = env::var_os("CC").unwrap_or_else(|| "cc".into());
    let ar = env::var_os("AR").unwrap_or_else(|| "ar".into());
    let sources = [
        "wayluse",
        "dump",
        "x11dump",
        "wayland_events",
        "wayland_requests",
        "wayland_bootstrap",
        "pointer_overlay",
        "pointer_sprite",
        "pointer_registry",
        "shot",
        "focus",
        "dmabuf_read",
        "dbus_wire",
        "dbus_proxy",
    ];
    let mut objects = Vec::new();
    for name in sources {
        let source = format!("{CORE}/{name}.c");
        println!("cargo:rerun-if-changed={source}");
        let object = out.join(format!("{name}.o"));
        let mut compile = Command::new(&cc);
        compile.args([
            "-O2",
            "-Wall",
            "-Wextra",
            "-Wpedantic",
            "-fPIC",
            "-DWAYLUSE_RUST_ENTRY",
            "-I",
            CORE,
        ]);
        run(compile.arg("-c").arg(source).arg("-o").arg(&object));
        objects.push(object);
    }

    let archive = out.join("libwayluse_native.a");
    match fs::remove_file(&archive) {
        Ok(()) => {}
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
        Err(error) => panic!("could not remove previous native archive: {error}"),
    }
    run(Command::new(&ar).arg("crs").arg(archive).args(objects));

    const ATSPI: &str = "../at-spi";
    for entry in fs::read_dir(ATSPI).expect("could not list at-spi headers") {
        let path = entry.expect("could not read at-spi directory entry").path();
        if path.extension().is_some_and(|ext| ext == "h") {
            println!("cargo:rerun-if-changed={}", path.display());
        }
    }
    let atspi_sources = [
        "atspi_bus",
        "atspi_role",
        "atspi_state",
        "atspi_error",
        "atspi_node",
        "atspi_dbus",
        "atspi_client",
        "atspi_convert",
    ];
    let mut atspi_objects = Vec::new();
    for name in atspi_sources {
        let source = format!("{ATSPI}/{name}.c");
        println!("cargo:rerun-if-changed={source}");
        let object = out.join(format!("{name}.o"));
        let mut compile = Command::new(&cc);
        compile.args(["-O2", "-Wall", "-Wextra", "-Wpedantic", "-fPIC", "-I", ATSPI]);
        run(compile.arg("-c").arg(source).arg("-o").arg(&object));
        atspi_objects.push(object);
    }
    let atspi_archive = out.join("libatspi_native.a");
    match fs::remove_file(&atspi_archive) {
        Ok(()) => {}
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => {}
        Err(error) => panic!("could not remove previous at-spi archive: {error}"),
    }
    run(Command::new(&ar).arg("crs").arg(atspi_archive).args(atspi_objects));

    println!("cargo:rustc-link-search=native={}", out.display());
    println!("cargo:rustc-link-lib=static=wayluse_native");
    println!("cargo:rustc-link-lib=static=atspi_native");
    println!("cargo:rustc-link-lib=m");
    println!("cargo:rustc-link-lib=dl");
}
