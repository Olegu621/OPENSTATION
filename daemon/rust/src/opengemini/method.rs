//! A station preference, separate from credentials and shared network settings.
use std::{
    fs::{self, File, OpenOptions},
    io::{self, ErrorKind, Read, Write},
    os::unix::fs::{MetadataExt, OpenOptionsExt},
    path::Path,
};

const FILE: &str = "gemini_method.json";
pub(super) const LIMIT: usize = 512;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) enum Method {
    #[default]
    OpenGemini,
    Legacy,
    Direct,
}

impl Method {
    pub(super) fn name(self) -> &'static str {
        match self {
            Self::OpenGemini => "opengemini",
            Self::Legacy => "legacy",
            Self::Direct => "direct",
        }
    }

    pub(super) fn parse(body: &[u8]) -> Option<Self> {
        // serde_json::Value normally collapses duplicate keys. Exactly one
        // separator is legal here as neither the key nor any value contains ':'.
        if body.len() > LIMIT || body.iter().filter(|&&b| b == b':').count() != 1 {
            return None;
        }
        let value: serde_json::Value = serde_json::from_slice(body).ok()?;
        let method = value.get("method")?.as_str()?;
        [Self::OpenGemini, Self::Legacy, Self::Direct]
            .into_iter()
            .find(|m| m.name() == method)
    }

    pub(super) fn load(dir: &Path) -> io::Result<Self> {
        let file = match OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
            .open(dir.join(FILE))
        {
            Err(e) if e.kind() == ErrorKind::NotFound => return Ok(Self::default()),
            other => other?,
        };
        check(&file.metadata()?)?;
        let mut bytes = Vec::new();
        file.take(LIMIT as u64 + 1).read_to_end(&mut bytes)?;
        Self::parse(&bytes).ok_or_else(|| ErrorKind::InvalidData.into())
    }

    // The policy serializes updates. Create a fresh inode even after a crash.
    pub(super) fn save(self, dir: &Path) -> io::Result<()> {
        let target = dir.join(FILE);
        match target.symlink_metadata() {
            Ok(meta) => check(&meta)?,
            Err(e) if e.kind() == ErrorKind::NotFound => {}
            Err(e) => return Err(e),
        }
        let directory = File::open(dir)?;
        let tmp = dir.join(".gemini_method.tmp");
        if let Err(e) = fs::remove_file(&tmp) {
            if e.kind() != ErrorKind::NotFound {
                return Err(e);
            }
        }
        let mut file = OpenOptions::new()
            .create_new(true)
            .write(true)
            .mode(0o600)
            .open(&tmp)?;
        let result = (|| {
            writeln!(file, r#"{{"method":"{}"}}"#, self.name())?;
            file.sync_all()?;
            drop(file);
            fs::rename(&tmp, target)
        })();
        if result.is_err() {
            let _ = fs::remove_file(tmp);
        } else {
            // Rename is the commit point. A directory sync error afterwards
            // cannot be rolled back, so keep the live and on-disk values equal.
            let _ = directory.sync_all();
        }
        result
    }
}

fn check(meta: &fs::Metadata) -> io::Result<()> {
    // SAFETY: geteuid has no preconditions.
    if !meta.is_file() || meta.nlink() != 1 || meta.uid() != unsafe { libc::geteuid() } {
        return Err(ErrorKind::PermissionDenied.into());
    }
    Ok(())
}
