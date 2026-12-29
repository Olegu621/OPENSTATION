//! Atomic, bounded, non-secret checkpoint. No network names, credentials,
//! pairing material or clock deadlines are carried across boots.
use super::{MAX_REV, Saved, Stage, Target, flag, json, number, text};
use serde_json::Value;
use std::fs::{File, OpenOptions, rename};
use std::io::{self, Read, Write};
use std::path::Path;

const LIMIT: u64 = 32 * 1024;

impl Saved {
    pub(super) fn read(file: &Path) -> Option<Self> {
        let mut raw = Vec::new();
        File::open(file)
            .ok()?
            .take(LIMIT + 1)
            .read_to_end(&mut raw)
            .ok()?;
        if raw.len() as u64 > LIMIT {
            return None;
        }
        let v: Value = serde_json::from_slice(&raw).ok()?;
        if number(&v, "schema") != 1 {
            return None;
        }
        let revision = v["revision"].as_u64().filter(|n| *n <= MAX_REV)?;
        let stage = Stage::ALL
            .into_iter()
            .find(|s| s.id() == text(&v, "stage"))?;
        let target = Target::from_value(&v["target"]);
        if (stage == Stage::Changes && target.is_none())
            || (target.is_some()
                && !matches!(stage, Stage::Changes | Stage::Update | Stage::Network))
        {
            return None;
        }
        Some(Self {
            stage,
            revision,
            phone: flag(&v, "phone"),
            rejoin: stage == Stage::Network && flag(&v, "rejoin"),
            quarantined: flag(&v, "quarantined"),
            target,
        })
    }

    pub(super) fn write(&self, path: &Path) -> io::Result<()> {
        let body = json!({
            "schema": 1, "revision": self.revision,
            "stage": self.stage.id(), "phone": self.phone, "rejoin": self.rejoin, "quarantined":self.quarantined,
            "target": self.target.as_ref().map(Target::as_json)
        })
        .to_string();
        if body.len() as u64 > LIMIT {
            return Err(io::ErrorKind::InvalidData.into());
        }
        let tmp = path.with_extension("tmp");
        let mut options = OpenOptions::new();
        options.write(true).create_new(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            options.mode(0o600);
        }
        // Exactly one writer per station. Discard a partial write from power loss.
        if let Err(e) = std::fs::remove_file(&tmp) {
            if e.kind() != io::ErrorKind::NotFound {
                return Err(e);
            }
        }
        let mut file = options.open(&tmp)?;
        file.write_all(body.as_bytes())?;
        file.sync_all()?;
        drop(file);
        rename(tmp, path)?;
        #[cfg(unix)]
        if let Some(dir) = path.parent() {
            File::open(dir)?.sync_all()?;
        }
        Ok(())
    }
}
