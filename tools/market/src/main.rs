//! Offline checks for the catalogue served by OpenStation Market.
mod apk;
mod archive;
use anyhow::{Context, Result, bail, ensure};
use apk::Apk;
use serde_json::{Value as Json, json};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::path::Path;

fn load(path: &Path) -> Result<Json> {
    let text = fs::read_to_string(path).with_context(|| path.display().to_string())?;
    serde_json::from_str(text.trim_start_matches('\u{feff}'))
        .with_context(|| path.display().to_string())
}

fn field<'a>(item: &'a Json, key: &str) -> Result<&'a str> {
    item[key]
        .as_str()
        .filter(|s| !s.trim().is_empty() && !s.contains(['\r', '\n']))
        .with_context(|| format!("invalid {key}"))
}

fn identifier(s: &str) -> bool {
    !s.is_empty()
        && s.bytes()
            .all(|c| c.is_ascii_alphanumeric() || c == b'_' || c == b'-')
}

fn validate(catalog: &Json) -> Result<()> {
    ensure!(catalog["schema"] == 1, "unsupported schema");
    field(catalog, "catalogVersion")?;
    let apps = catalog["apps"].as_array().context("missing apps")?;
    ensure!(!apps.is_empty(), "empty catalogue");
    let mut ids = BTreeSet::new();
    let mut packages = BTreeSet::new();
    for a in apps {
        let id = field(a, "id")?;
        ensure!(
            identifier(id) && ids.insert(id),
            "invalid or duplicate ID {id}"
        );
        let package = field(a, "package")?;
        ensure!(
            package.split('.').all(identifier) && packages.insert(package),
            "invalid or duplicate package {package}"
        );
        for k in ["name", "versionName", "category"] {
            field(a, k)?;
        }
        for k in ["iconUrl", "downloadUrl"] {
            let url = field(a, k)?;
            ensure!(
                url.starts_with("https://")
                    && !url.contains([' ', '#', '@'])
                    && url[8..].contains('/'),
                "{id} invalid {k}"
            );
        }
        ensure!(apk::digest(field(a, "sha256")?), "{id} invalid SHA-256");
        for (k, max) in [
            ("minSdk", 28),
            ("versionCode", u32::MAX as u64),
            ("sizeBytes", 512 * 1024 * 1024),
        ] {
            ensure!(
                (1..=max).contains(&a[k].as_u64().unwrap_or_default()),
                "{id} invalid {k}"
            );
        }
    }
    Ok(())
}

// Some publishers use an extra space or a leading v in versionName.
// Neither changes the numeric versionCode, signature, or file hash.
fn label(version: &str) -> &str {
    let s = version.trim();
    s.strip_prefix('v')
        .filter(|v| v.starts_with(|c: char| c.is_ascii_digit()))
        .unwrap_or(s)
}

fn matches_item(a: &Json, apk: &Apk) -> Result<()> {
    ensure!(
        label(field(a, "versionName")?) == label(&apk.version),
        "version name mismatch"
    );
    for (key, value) in [
        ("package", json!(apk.package)),
        ("versionCode", json!(apk.code)),
        ("minSdk", json!(apk.sdk)),
        ("sizeBytes", json!(apk.bytes)),
        ("sha256", json!(apk.sha)),
    ] {
        ensure!(
            a[key] == value,
            "{key} in catalogue {}, APK {value}",
            a[key]
        );
    }
    Ok(())
}

fn verify(catalog: &Json, dir: &Path, tools: &Path, suffix: &str) -> Result<()> {
    let mut bad = 0;
    for a in catalog["apps"].as_array().unwrap() {
        let id = field(a, "id")?;
        let path = dir.join(format!("{id}{suffix}.apk"));
        match Apk::inspect(tools, &path).and_then(|app| {
            matches_item(a, &app)?;
            Ok(app)
        }) {
            Ok(app) => println!(
                "{id} {} TV={} {}",
                app.version,
                app.tv,
                app.signers.iter().cloned().collect::<Vec<_>>().join(",")
            ),
            Err(e) => {
                eprintln!("{id} ERROR {e:#}");
                bad += 1;
            }
        }
    }
    ensure!(bad == 0, "{bad} APKs need attention");
    Ok(())
}

fn substitute(catalog: &mut Json, dir: &Path, tools: &Path, change: &Json) -> Result<()> {
    let id = field(change, "id")?;
    ensure!(identifier(id), "invalid ID");
    let next = Apk::inspect(tools, &dir.join(format!("{id}.apk")))?;
    let source = field(change, "downloadUrl")?;
    ensure!(change["sha256"] == next.sha, "candidate hash mismatch");
    if let Some(fp) = change.get("signer") {
        ensure!(
            next.signers.len() == 1 && next.signers.contains(fp.as_str().unwrap_or("")),
            "publisher certificate mismatch"
        );
    }
    let apps = catalog["apps"].as_array_mut().context("missing apps")?;
    let index = match apps.iter().position(|a| a["id"] == id) {
        Some(i) => {
            let previous = Apk::inspect(tools, &dir.join(format!("{id}-old.apk")))?;
            matches_item(&apps[i], &previous)?;
            next.upgrade_from(&previous)?;
            i
        }
        None => {
            let mut item = change.get("new").context("missing metadata")?.clone();
            ensure!(
                item["package"] == next.package && change.get("signer").is_some(),
                "pin new application's package and signer"
            );
            item["id"] = json!(id);
            let i = apps
                .iter()
                .position(|a| a["category"] == item["category"])
                .unwrap_or(apps.len());
            apps.insert(i, item);
            i
        }
    };
    let a = &mut apps[index];
    a["downloadUrl"] = json!(source);
    a["sizeBytes"] = json!(next.bytes);
    a["sha256"] = json!(next.sha);
    a["minSdk"] = json!(next.sdk);
    a["versionCode"] = json!(next.code);
    a["versionName"] = json!(label(&next.version));
    a["changelog"] = json!(field(change, "changelog")?);
    Ok(())
}

fn preserve(current: &Json, previous: &Json) -> Result<()> {
    validate(previous)?;
    let now: BTreeMap<_, _> = current["apps"]
        .as_array()
        .context("missing apps")?
        .iter()
        .map(|a| (a["package"].as_str().unwrap(), a))
        .collect();
    for old in previous["apps"].as_array().unwrap() {
        let pkg = field(old, "package")?;
        let a = now
            .get(pkg)
            .with_context(|| format!("missing package {pkg}"))?;
        ensure!(a["id"] == old["id"], "ID changed for {pkg}");
        let x = a["versionCode"].as_u64().context("missing version")?;
        let y = old["versionCode"].as_u64().unwrap();
        ensure!(
            x > y || (x == y && a["sha256"] == old["sha256"]),
            "downgrade or replacement of same version for {pkg}"
        );
    }
    Ok(())
}

fn main() -> Result<()> {
    let args: Vec<_> = std::env::args().skip(1).collect();
    let [cmd, path, rest @ ..] = &args[..] else {
        bail!("expected command and catalogue path")
    };
    let mut catalog = load(Path::new(path))?;
    validate(&catalog)?;
    match (cmd.as_str(), rest) {
        ("check", []) => (),
        ("archive", [old, out]) => archive::export(&catalog, Path::new(old), Path::new(out))?,
        ("compare", [old]) => preserve(&catalog, &load(Path::new(old))?)?,
        ("verify", [dir, tools]) => verify(&catalog, Path::new(dir), Path::new(tools), "")?,
        ("baseline", [dir, tools]) => verify(&catalog, Path::new(dir), Path::new(tools), "-old")?,
        ("prepare", [dir, tools, plan, output]) => {
            let plan = load(Path::new(plan))?;
            let mut changed = BTreeSet::new();
            for c in plan["changes"].as_array().context("missing changes")? {
                let id = field(c, "id")?;
                ensure!(changed.insert(id), "duplicate change {id}");
                substitute(&mut catalog, Path::new(dir), Path::new(tools), c)
                    .with_context(|| id.to_string())?;
                eprintln!("{id} OK");
            }
            ensure!(!changed.is_empty(), "no changes");
            catalog["catalogVersion"] = json!(field(&plan, "catalogVersion")?);
            catalog["generatedAt"] = json!(field(&plan, "generatedAt")?);
            validate(&catalog)?;
            preserve(&catalog, &load(Path::new(path))?)?;
            let output = Path::new(output);
            ensure!(!output.exists(), "select a new staging file");
            fs::write(output, serde_json::to_string_pretty(&catalog)? + "\n")?;
        }
        _ => bail!(
            "check CATALOG | compare CATALOG OLD | verify|baseline CATALOG DIR BUILD_TOOLS | prepare CATALOG DIR BUILD_TOOLS PLAN NEW_FILE"
        ),
    };
    eprintln!("{} apps", catalog["apps"].as_array().unwrap().len());
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    fn sample() -> Json {
        json!({"schema":1,"catalogVersion":"2026.1","apps":[{
          "id":"a","name":"App","package":"test.app","versionName":"1","versionCode":1,"sizeBytes":5,
          "minSdk":21,"category":"Test","sha256":"a".repeat(64),"downloadUrl":"https://test/app.apk","iconUrl":"https://test/icon.png"
        }]})
    }
    #[test]
    fn clean_display_versions_keep_channel_suffixes() {
        assert_eq!(label(" v2.0.2 "), "2.0.2");
        assert_eq!(label(" 1.55.0"), "1.55.0");
        assert_ne!(label("26.12.3tv"), label("26.12.3mob"));
        assert_eq!(label("version"), "version");
    }

    #[test]
    fn catalog_guards() {
        let base = sample();
        validate(&base).unwrap();
        for (k, v) in [
            ("downloadUrl", json!("http://test/app.apk")),
            ("sizeBytes", json!(536870913)),
            ("id", json!("../x")),
            ("sha256", json!("00")),
            ("minSdk", json!(29)),
        ] {
            let mut c = base.clone();
            c["apps"][0][k] = v;
            assert!(validate(&c).is_err());
        }
        let mut dup = base.clone();
        dup["apps"]
            .as_array_mut()
            .unwrap()
            .push(base["apps"][0].clone());
        dup["apps"][1]["id"] = json!("second");
        assert!(validate(&dup).is_err());
    }
    #[test]
    fn same_version_cannot_change_payload() {
        let old = sample();
        let mut new = old.clone();
        new["apps"][0]["sha256"] = json!("b".repeat(64));
        assert!(preserve(&new, &old).is_err());
        new["apps"][0]["versionCode"] = json!(2);
        preserve(&new, &old).unwrap();
        assert!(preserve(&old, &new).is_err());
    }
}
