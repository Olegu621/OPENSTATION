//! Preserve explicitly archived variants without shipping duplicate packages to the launcher.
use crate::{field, load, validate};
use anyhow::{Context, Result, ensure};
use serde_json::Value as Json;
use std::collections::BTreeSet;
use std::fmt::Write;
use std::fs;
use std::path::Path;

fn merge(current: &Json, archive: &Json) -> Result<Json> {
    validate(current)?;
    let mut next = current.clone();
    let mut ids: BTreeSet<_> = current["apps"]
        .as_array()
        .unwrap()
        .iter()
        .map(|a| a["id"].as_str().unwrap())
        .collect();
    for a in archive["apps"].as_array().context("missing archive")? {
        let id = field(a, "id")?;
        if ids.insert(id) {
            let mut singleton = current.clone();
            singleton["apps"] = serde_json::json!([a]);
            validate(&singleton)?;
            next["apps"].as_array_mut().unwrap().push(a.clone());
        }
    }
    Ok(next)
}

pub fn export(current: &Json, previous: &Path, dest: &Path) -> Result<()> {
    let archive = merge(current, &load(previous)?)?;
    let apps = archive["apps"].as_array().unwrap();
    let count = current["apps"].as_array().unwrap().len();
    let mut table = format!(
        "## Список сборок ({count} в Маркете, {} в архиве)\n\n",
        apps.len() - count
    );
    table.push_str("| Приложение | Категория | Package ID | Версия | Размер | Ссылка на APK | Примечание |\n|---|---|---|---|---|---|---|\n");
    for (i, item) in apps.iter().enumerate() {
        let text = |key| field(item, key).map(|s| s.replace('|', "\\|"));
        writeln!(
            table,
            "| **{}** | {} | `{}` | `{}` (`{}`) | {:.1} МиБ | [Скачать]({}) | {} |",
            text("name")?,
            text("category")?,
            text("package")?,
            text("versionName")?,
            item["versionCode"],
            item["sizeBytes"].as_u64().unwrap() as f64 / 1048576.0,
            text("downloadUrl")?,
            if i < count {
                "Основной каталог"
            } else {
                "Архив"
            }
        )?;
    }
    ensure!(!dest.exists(), "select a new staging directory");
    fs::create_dir(dest)?;
    fs::write(
        dest.join("catalog-all.json"),
        serde_json::to_string_pretty(&archive)? + "\n",
    )?;
    fs::write(dest.join("table.md"), table)?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn keeps_legacy_variants_but_upgrades_primary_rows() {
        let catalog: Json = serde_json::from_str(include_str!(
            "../../../launcher/app/src/main/assets/market_catalog.json"
        ))
        .unwrap();
        let mut archive = catalog.clone();
        let mut a = archive["apps"][0].clone();
        a["id"] = serde_json::json!("old_variant");
        archive["apps"][0]["versionCode"] = serde_json::json!(1);
        archive["apps"].as_array_mut().unwrap().push(a.clone());
        let next = merge(&catalog, &archive).unwrap();
        assert_eq!(next["apps"][0], catalog["apps"][0]);
        assert_eq!(next["apps"].as_array().unwrap().last(), Some(&a));
        assert_eq!(merge(&catalog, &next).unwrap(), next);
    }
}
