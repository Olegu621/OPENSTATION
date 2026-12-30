//! Build a separately distributable manifest, binary and owner pin.
//! cargo run --locked --example package -- /path/to/virtual-monitord /new/package/dir
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::env;
use std::error::Error;
use std::fs;
use std::path::PathBuf;
const BINARY: &str = "virtual-monitord";
fn manifest(data: &[u8]) -> Result<(Value, String), Box<dyn Error>> {
    if data.len() < 64
        || data.len() > 16 * 1024 * 1024
        || !data.starts_with(b"\x7fELF\x02\x01")
        || data[16..20] != [3, 0, 183, 0]
    {
        return Err("expected a 64-bit ARM Android PIE release executable".into());
    }
    let sha = format!("{:x}", Sha256::digest(data));
    let mut m: Value = serde_json::from_str(include_str!("../plugin.template.json"))?;
    if m["version"] != env!("CARGO_PKG_VERSION")
        || m["pluginHost"]["service"]["executable"] != BINARY
    {
        return Err("manifest is out of sync".into());
    }
    m["files"] = json!([{"path":BINARY,"sha256":sha}]);
    Ok((m, sha))
}
fn main() -> Result<(), Box<dyn Error>> {
    let mut args = env::args_os().skip(1);
    let source = PathBuf::from(args.next().ok_or("missing binary")?);
    let output = PathBuf::from(args.next().ok_or("missing package directory")?);
    if args.next().is_some() {
        return Err("unexpected arguments".into());
    }
    let bytes = fs::read(source)?;
    let (meta, sha) = manifest(&bytes)?;
    let json = serde_json::to_string_pretty(&meta)? + "\n";
    // Never implicitly reuse an existing directory or replace the owner pin.
    fs::create_dir(&output)?;
    fs::write(output.join(BINARY), bytes)?;
    fs::write(output.join("plugin.json"), &json)?;
    fs::write(output.join("virtual-monitor.sha256"), format!("{sha}\n"))?;
    println!("plugin.json {:x}", Sha256::digest(json.as_bytes()));
    println!("{BINARY} {sha}");
    Ok(())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rejects_wrong_arch_and_hashes_the_exact_artifact() {
        let mut data = [0; 64];
        data[..6].copy_from_slice(b"\x7fELF\x02\x01");
        assert!(manifest(&data).is_err());
        data[16..20].copy_from_slice(&[3, 0, 183, 0]);
        let (m, pin) = manifest(&data).unwrap();
        assert_eq!(m["files"][0]["sha256"], pin);
        data[63] = 1;
        assert_ne!(manifest(&data).unwrap().1, pin);
        assert!(manifest(&data[..63]).is_err());
    }
}
