//! Generate the Rust Plugin Host panel for the web dashboard.
//! rustup target add wasm32-unknown-unknown
//! cargo install wasm-bindgen-cli --version 0.2.131 --locked
//! cargo run --locked --example web_bundle [-- --check | --out-dir <dir>]
use std::env;
use std::error::Error;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::process::Command;

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const TARGET: &str = "wasm32-unknown-unknown";

fn run(c: &mut Command) -> Result<()> {
    let code = c.status()?;
    if code.success() {
        Ok(())
    } else {
        Err(format!("{} exited with {code}", c.get_program().to_string_lossy()).into())
    }
}

fn main() -> Result<()> {
    let base = Path::new(env!("CARGO_MANIFEST_DIR"));
    let root = base.ancestors().nth(2).ok_or("missing project root")?;
    let manifest = base.join("Cargo.toml");
    let mut args = env::args_os().skip(1);
    let mut output = root.join("daemon/web_ui");
    let mut check = false;
    if let Some(flag) = args.next() {
        if flag == "--check" {
            check = true;
        } else if flag == "--out-dir" {
            output = PathBuf::from(args.next().ok_or("missing --out-dir")?);
        } else {
            return Err("expected --check or --out-dir <dir>".into());
        }
    }
    if args.next().is_some() {
        return Err("unexpected arguments".into());
    }
    let bin = Command::new("wasm-bindgen").arg("--version").output()?;
    let version = String::from_utf8(bin.stdout)?;
    if !bin.status.success() || version.trim() != "wasm-bindgen 0.2.131" {
        return Err("install wasm-bindgen-cli 0.2.131 using cargo install --locked".into());
    }
    let target = env::var_os("CARGO_TARGET_DIR").map_or_else(|| base.join("target"), PathBuf::from);
    let target = env::current_dir()?.join(target);
    let out = target.join("panel-bindings");
    fs::create_dir_all(&out)?;
    let mut flags: Vec<String> = Vec::new();
    for var in ["USERPROFILE", "HOME", "RUSTUP_HOME", "CARGO_HOME"] {
        if let Some(path) = env::var_os(var).filter(|s| !s.is_empty()) {
            flags.push(format!(
                "--remap-path-prefix={}=/rust",
                path.to_string_lossy()
            ));
        }
    }
    flags.push(format!(
        "--remap-path-prefix={}=/openstation",
        root.display()
    ));
    let mut cargo = Command::new(env::var_os("CARGO").unwrap_or_else(|| "cargo".into()));
    run(cargo
        .current_dir(base)
        .arg("build")
        .arg("--locked")
        .arg("--lib")
        .arg("--release")
        .args(["--target", TARGET])
        .arg("--manifest-path")
        .arg(manifest)
        .arg("--target-dir")
        .arg(&target)
        .env("CARGO_ENCODED_RUSTFLAGS", flags.join("\x1f"))
        .env("CARGO_PROFILE_RELEASE_STRIP", "none"))?;
    run(Command::new("wasm-bindgen")
        .args([
            "--target",
            "web",
            "--no-typescript",
            "--remove-name-section",
            "--remove-producers-section",
            "--out-name",
            "plugin-panel",
            "--out-dir",
        ])
        .arg(&out)
        .arg(
            target
                .join(TARGET)
                .join("release/openstation_plugin_panel.wasm"),
        ))?;
    let files = ["plugin-panel_bg.wasm", "plugin-panel.js"];
    if !check {
        fs::create_dir_all(&output)?;
    }
    for name in files {
        let mut data = fs::read(out.join(name))?;
        // The HTML includes this generated module directly. The start
        // function, view registration and all behavior live in Rust.
        if name.ends_with(".js") {
            if !data
                .windows(b"function __wbg_init(".len())
                .any(|x| x == b"function __wbg_init(")
            {
                return Err("unexpected wasm-bindgen loader".into());
            }
            data.extend_from_slice(b"\n__wbg_init();\n");
        }
        let path = output.join(name);
        if name.ends_with(".wasm") && !data.starts_with(b"\0asm\x01\0\0\0") {
            return Err("invalid web bundle".into());
        }
        match fs::read(&path) {
            Ok(b) if b == data => {}
            Err(e) if e.kind() != io::ErrorKind::NotFound => return Err(e.into()),
            _ if check => return Err(format!("{} is stale", path.display()).into()),
            _ => fs::write(&path, &data)?,
        }
        println!("{name}  {} bytes", data.len());
    }
    Ok(())
}
