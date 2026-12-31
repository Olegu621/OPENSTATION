//! Reset only this edition's private download directory. Never follow a
//! staging symlink or remove downloads that an installer still owns.
use super::handoff::ROOT;
use std::fs;
use std::io;
use std::os::unix::fs::{DirBuilderExt, MetadataExt};
use std::path::Path;

fn reset(root: &Path, fresh: bool) -> io::Result<()> {
    let base = fs::symlink_metadata(root)?;
    if !base.is_dir() {
        return Err(io::Error::other("not the OTA data directory"));
    }
    for f in ["ota_apply.sh", "ota_trial"] {
        match fs::symlink_metadata(root.join(f)) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => (),
            _ => return Err(io::Error::other("OTA directory is busy")),
        }
    }
    let dir = root.join("ota_tmp");
    match fs::symlink_metadata(&dir) {
        Ok(m) if m.is_dir() && m.dev() == base.dev() => fs::remove_dir_all(&dir)?,
        Err(e) if e.kind() == io::ErrorKind::NotFound => (),
        _ => return Err(io::Error::other("invalid OTA directory")),
    }
    if fresh {
        fs::DirBuilder::new().mode(0o700).create(dir)?;
    }
    fs::File::open(root)?.sync_all()
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_stage(fresh: bool) -> bool {
    reset(Path::new(ROOT), fresh).is_ok()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ota::handoff::tests::Sandbox;
    use std::os::unix::fs::symlink;

    #[test]
    fn private_and_busy_staging_survives_retry() {
        let t = Sandbox::new();
        let d = &t.0;
        let stage = d.join("ota_tmp");
        reset(d, true).unwrap();
        assert_eq!(fs::metadata(&stage).unwrap().mode() & 0o777, 0o700);
        let download = stage.join("openstationd");
        fs::write(&download, "partial").unwrap();
        for f in ["ota_apply.sh", "ota_trial"] {
            fs::write(d.join(f), "live").unwrap();
            assert!(reset(d, true).is_err());
            assert!(reset(d, false).is_err());
            assert!(download.exists());
            fs::remove_file(d.join(f)).unwrap();
        }
        reset(d, true).unwrap();
        assert!(!download.exists());
        reset(d, false).unwrap();
        assert!(!stage.exists());
    }
    #[test]
    fn links_cannot_erase_the_installed_version() {
        let t = Sandbox::new();
        let d = &t.0;
        let bin = d.join("openstationd");
        let stage = d.join("ota_tmp");
        fs::write(&bin, "live").unwrap();
        symlink(d, &stage).unwrap();
        assert!(reset(d, true).is_err());
        assert_eq!(fs::read_to_string(&bin).unwrap(), "live");
        fs::remove_file(&stage).unwrap();
        reset(d, true).unwrap();
        symlink(d, stage.join("nested")).unwrap();
        reset(d, false).unwrap();
        assert_eq!(fs::read_to_string(&bin).unwrap(), "live");
    }
}
