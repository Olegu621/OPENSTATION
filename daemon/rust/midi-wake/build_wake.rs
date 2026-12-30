//! Host tool for the two glibc children. No target C compiler, sysroot or Cargo network access.
//! Invoked by CMake with rustc and the output directory. In linker mode rustc passes
//! clang-style arguments to this executable and it forwards them to Zig.
use std::{env, path::PathBuf, process::Command};

fn run(child: &mut Command) {
    let code = child
        .status()
        .unwrap_or_else(|e| panic!("cannot run {:?}: {e}", child.get_program()));
    if !code.success() {
        std::process::exit(code.code().unwrap_or(1));
    }
}

fn main() {
    if let Some(target) = env::var_os("OPENSTATION_WAKE_LINK_TARGET") {
        let zig = env::var_os("OPENSTATION_ZIG").unwrap_or_else(|| "zig".into());
        run(Command::new(zig).arg("cc").arg("-target").arg(target).args(
            env::args_os()
                .skip(1)
                .filter(|a| a != "-mfix-cortex-a53-843419"),
        ));
        return;
    }
    let mut args = env::args_os().skip(1);
    let compiler = args.next().expect("rustc");
    let out = PathBuf::from(args.next().expect("output directory"));
    let me = env::current_exe().unwrap();
    let mut linker = std::ffi::OsString::from("linker=");
    linker.push(&me);
    let remap = env::var_os("USERPROFILE")
        .or_else(|| env::var_os("HOME"))
        .filter(|home| !home.is_empty())
        .map(|home| {
            let mut prefix = std::ffi::OsString::from("--remap-path-prefix=");
            prefix.push(home);
            prefix.push("=/build");
            prefix
        });
    for (rust, zig, name) in [
        (
            "armv7-unknown-linux-gnueabihf",
            "arm-linux-gnueabihf.2.28",
            "midi_alice_wake",
        ),
        (
            "aarch64-unknown-linux-gnu",
            "aarch64-linux-gnu.2.28",
            "midi_alice_wake_aarch64",
        ),
    ] {
        run(Command::new(&compiler)
            .env("OPENSTATION_WAKE_LINK_TARGET", zig)
            .args([
                "--edition=2024",
                "--crate-name",
                "midi_alice_wake",
                "--target",
                rust,
                "-Copt-level=3",
                "-Cpanic=abort",
                "-Clto=fat",
                "-Ccodegen-units=1",
                "-Cstrip=symbols",
                "-Clinker-flavor=gcc",
                "-C",
            ])
            .arg(&linker)
            .args(remap.iter())
            .arg("-o")
            .arg(out.join(name))
            .arg("main.rs"));
    }
}
