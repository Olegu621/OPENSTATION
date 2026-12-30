//! Use Android Build Tools on the original, unmodified file. No app is run.
use anyhow::{Context, Result, ensure};
use sha2::{Digest, Sha256};
use std::collections::BTreeSet;
use std::fs::File;
use std::io;
use std::path::Path;
use std::process::Command;

#[derive(Debug)]
pub struct Apk {
    pub package: String,
    pub version: String,
    pub code: u64,
    pub sdk: u64,
    pub bytes: u64,
    pub sha: String,
    pub signers: BTreeSet<String>,
    pub tv: bool,
    pub abis: BTreeSet<String>,
}

fn run(cmd: &mut Command) -> Result<String> {
    let output = cmd.output().with_context(|| format!("running {cmd:?}"))?;
    ensure!(
        output.status.success(),
        "{cmd:?} failed: {}",
        String::from_utf8_lossy(&output.stderr)
            .chars()
            .take(500)
            .collect::<String>()
    );
    Ok(String::from_utf8_lossy(&output.stdout).into_owned())
}

fn attribute(line: &str, name: &str) -> Result<String> {
    let (_, tail) = line
        .split_once(&format!("{name}'"))
        .with_context(|| format!("missing {name}"))?;
    let (value, _) = tail.split_once('\'').context("unclosed attribute")?;
    Ok(value.to_string())
}

pub fn digest(text: &str) -> bool {
    text.len() == 64 && text.bytes().all(|b| b.is_ascii_hexdigit())
}

fn signers(report: &str) -> Result<BTreeSet<String>> {
    let mut keys = BTreeSet::new();
    for line in report.lines() {
        let Some(signer) = line.strip_prefix("Signer #") else {
            continue;
        };
        let Some((index, fingerprint)) = signer.split_once(" certificate SHA-256 digest: ") else {
            continue;
        };
        if index.parse::<u32>().is_ok() {
            ensure!(digest(fingerprint), "invalid signer fingerprint");
            keys.insert(fingerprint.to_ascii_lowercase());
        }
    }
    ensure!(!keys.is_empty(), "no signing certificate");
    Ok(keys)
}

impl Apk {
    pub fn inspect(tools: &Path, path: &Path) -> Result<Self> {
        let mut file = File::open(path)?;
        let bytes = file.metadata()?.len();
        ensure!(
            (1..=512 * 1024 * 1024).contains(&bytes),
            "size outside Market limits"
        );
        let mut hash = Sha256::new();
        ensure!(io::copy(&mut file, &mut hash)? == bytes, "file changed");
        let sha = format!("{:x}", hash.finalize());
        let aapt = tools.join(if cfg!(windows) { "aapt.exe" } else { "aapt" });
        // aapt 1 aborts on resource-valued android:name in START's manifest.
        let aapt2 = tools.join(if cfg!(windows) { "aapt2.exe" } else { "aapt2" });
        let info = run(Command::new(&aapt2).args(["dump", "badging"]).arg(path))?;
        let package_line = info
            .lines()
            .find(|l| l.starts_with("package: "))
            .context("missing package")?;
        ensure!(!package_line.contains(" split="), "split APK");
        let package = attribute(package_line, " name=")?;
        let code = attribute(package_line, " versionCode=")?.parse()?;
        let version = attribute(package_line, " versionName=")?;
        let sdk: u64 = attribute(
            info.lines()
                .find(|l| l.starts_with("sdkVersion:"))
                .context("missing minSdk")?,
            "sdkVersion:",
        )?
        .parse()?;
        ensure!((1..=28).contains(&sdk), "requires SDK {sdk}");
        if let Some(line) = info.lines().find(|l| l.starts_with("maxSdkVersion:")) {
            ensure!(
                attribute(line, "maxSdkVersion:")?.parse::<u64>()? >= 28,
                "Android 9 excluded"
            );
        }
        let abis: BTreeSet<_> = info
            .lines()
            .filter_map(|l| l.strip_prefix("native-code:"))
            .flat_map(str::split_ascii_whitespace)
            .map(|s| s.trim_matches('\'').to_string())
            .collect();
        ensure!(
            abis.is_empty() || abis.contains("arm64-v8a") || abis.contains("armeabi-v7a"),
            "no ARM build"
        );
        // Activity aliases are absent from 'badging' for a number of TV packages.
        let manifest = run(Command::new(&aapt)
            .args(["dump", "xmltree"])
            .arg(path)
            .arg("AndroidManifest.xml"))?;
        let tv = manifest.contains("\"android.intent.category.LEANBACK_LAUNCHER\"");
        ensure!(
            tv || manifest.contains("\"android.intent.category.LAUNCHER\""),
            "no launcher activity"
        );
        ensure!(
            !manifest
                .lines()
                .any(|l| l.contains("android:isSplitRequired(") && l.contains("0xffffffff")),
            "requires split packages"
        );
        // v3.1 may rotate certificates for Android 13+. Ask apksigner for the
        // signer the supported stations (up to Android 9) actually see.
        let certs = run(Command::new("java")
            .arg("-jar")
            .arg(tools.join("lib/apksigner.jar"))
            .args([
                "verify",
                "--print-certs",
                "--min-sdk-version",
                &sdk.to_string(),
                "--max-sdk-version",
                "28",
            ])
            .arg(path))?;
        Ok(Self {
            package,
            code,
            version,
            sdk,
            abis,
            tv,
            bytes,
            sha,
            signers: signers(&certs)?,
        })
    }

    pub fn upgrade_from(&self, prev: &Self) -> Result<()> {
        ensure!(self.package == prev.package, "package changed");
        ensure!(self.code > prev.code, "not a newer build");
        ensure!(self.signers == prev.signers, "signing certificates differ");
        ensure!(
            self.sdk.max(23) <= prev.sdk.max(23),
            "loss of supported Android versions"
        );
        ensure!(!prev.tv || self.tv, "loss of TV launcher");
        for abi in ["armeabi-v7a", "arm64-v8a"] {
            ensure!(
                self.abis.is_empty()
                    || self.abis.contains(abi)
                    || (!prev.abis.is_empty() && !prev.abis.contains(abi)),
                "loss of {abi} support"
            );
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn source_stamp_is_not_a_signer() {
        let a = "a".repeat(64);
        let b = "b".repeat(64);
        let stamp = format!("Source Stamp Signer certificate SHA-256 digest: {b}");
        assert!(signers(&stamp).is_err());
        assert_eq!(
            signers(&format!(
                "Signer #1 certificate SHA-256 digest: {a}\r\n{stamp}"
            ))
            .unwrap(),
            BTreeSet::from([a])
        );
    }
    fn sample(code: u64) -> Apk {
        Apk {
            package: "test.app".into(),
            code,
            version: "1".into(),
            sdk: 21,
            bytes: 5,
            sha: "".into(),
            abis: BTreeSet::new(),
            tv: true,
            signers: BTreeSet::from(["a".repeat(64)]),
        }
    }
    #[test]
    fn upgrades_preserve_installed_app_and_controls() {
        let old = sample(100);
        assert!(sample(101).upgrade_from(&old).is_ok());
        assert!(sample(100).upgrade_from(&old).is_err());
        assert!(sample(99).upgrade_from(&old).is_err());
        assert!(
            Apk {
                tv: false,
                ..sample(101)
            }
            .upgrade_from(&old)
            .is_err()
        );
        assert!(
            Apk {
                package: "other".into(),
                ..sample(101)
            }
            .upgrade_from(&old)
            .is_err()
        );
        assert!(
            Apk {
                abis: BTreeSet::from(["arm64-v8a".into()]),
                ..sample(101)
            }
            .upgrade_from(&old)
            .is_err()
        );
        assert!(
            Apk {
                signers: BTreeSet::from(["c".repeat(64)]),
                ..sample(101)
            }
            .upgrade_from(&old)
            .is_err()
        );
    }
}
