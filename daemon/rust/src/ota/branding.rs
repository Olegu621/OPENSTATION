//! The boot animation is cosmetic. It cannot require a remount for an OTA.
//! Explicit installation from the settings page is a separate operation.
#[cfg(any(target_os = "android", target_os = "linux"))]
use super::View;

const LIMIT: i64 = 24 * 1024 * 1024;
#[cfg(any(target_os = "android", target_os = "linux"))]
const RESERVE: u64 = 2 * 1024 * 1024;

// Firmware, local rollback and Android's installer have priority. Leave
// room for a stock image backup even if one has never been created.
#[unsafe(no_mangle)]
pub extern "C" fn os_ota_room_for_animation(free: u64, core: u64, size: i64) -> bool {
    (128..=LIMIT).contains(&size) && free.saturating_sub(core) >= size as u64 + LIMIT as u64
}

fn requested(sync: bool, installed: &[u8], remote: &[u8], size: i64) -> bool {
    sync && (128..=LIMIT).contains(&size)
        && remote.len() == 64
        && remote.iter().all(u8::is_ascii_hexdigit)
        && !remote.eq_ignore_ascii_case(installed)
}

#[cfg(any(target_os = "android", target_os = "linux"))]
mod device {
    use super::*;
    use sha2::{Digest, Sha256};
    use std::ffi::CString;
    use std::fs::{self, File, OpenOptions, Permissions};
    use std::io::{self, Read, Seek, Write};
    use std::os::unix::ffi::OsStrExt;
    use std::os::unix::fs::{MetadataExt, OpenOptionsExt, PermissionsExt};
    use std::path::Path;

    const MEDIA: &str = "/system/media";
    const NAME: &str = "bootanimation.zip";
    const SOURCE: &str = "/data/local/openstation/ota_tmp/bootanimation.zip";

    fn can_stage(dir: &Path, size: i64) -> bool {
        if !(128..=LIMIT).contains(&size) || !fs::symlink_metadata(dir).is_ok_and(|m| m.is_dir()) {
            return false;
        }
        let Ok(path) = CString::new(dir.as_os_str().as_bytes()) else {
            return false;
        };
        let mut info = std::mem::MaybeUninit::<libc::statvfs>::uninit();
        // SAFETY: path is a NUL-terminated string. Only read info on success.
        let info = unsafe {
            if libc::statvfs(path.as_ptr(), info.as_mut_ptr()) != 0
                || libc::access(path.as_ptr(), libc::W_OK) != 0
            {
                return false;
            }
            info.assume_init()
        };
        // The previous image stays in place until the rename. Its space
        // is not available for the new temporary file.
        info.f_flag & libc::ST_RDONLY == 0
            && info.f_bavail.saturating_mul(info.f_frsize) >= size as u64 + RESERVE
    }

    #[unsafe(no_mangle)]
    pub extern "C" fn os_ota_animation(
        sync: bool,
        installed: View,
        remote: View,
        size: i64,
    ) -> bool {
        requested(sync, installed.get(), remote.get(), size) && can_stage(Path::new(MEDIA), size)
    }

    fn install(source: &Path, dir: &Path, hash: &[u8], size: i64) -> io::Result<()> {
        if !requested(true, &[], hash, size) || !can_stage(dir, size) {
            return Err(io::Error::other("animation unavailable"));
        }
        let mut input = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
            .open(source)?;
        let info = input.metadata()?;
        if !info.is_file() || info.len() != size as u64 {
            return Err(io::Error::other("animation size mismatch"));
        }
        let target = dir.join(NAME);
        match fs::symlink_metadata(&target) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => (),
            Ok(m) if m.is_file() => (),
            _ => return Err(io::Error::other("invalid animation target")),
        }
        // Never reuse another operation's staging file or follow a stale symlink.
        let temp = dir.join(format!(".openstation-boot-{}.tmp", std::process::id()));
        let mut output = OpenOptions::new()
            .read(true)
            .write(true)
            .mode(0o600)
            .create_new(true)
            .open(&temp)?;
        let result = (|| {
            if io::copy(&mut (&mut input).take(size as u64 + 1), &mut output)? != size as u64 {
                return Err(io::Error::other("animation changed"));
            }
            output.flush()?;
            output.set_permissions(Permissions::from_mode(0o644))?;
            output.sync_all()?;
            output.rewind()?;
            let mut sha = Sha256::new();
            let mut buf = [0; 16 * 1024];
            loop {
                let read = output.read(&mut buf)?;
                if read == 0 {
                    break;
                }
                sha.update(&buf[..read]);
            }
            let staged = fs::symlink_metadata(&temp)?;
            let fd = output.metadata()?;
            if !hash.eq_ignore_ascii_case(format!("{:x}", sha.finalize()).as_bytes())
                || !staged.is_file()
                || (staged.dev(), staged.ino()) != (fd.dev(), fd.ino())
            {
                return Err(io::Error::other("animation verification failed"));
            }
            fs::rename(&temp, &target)?;
            if let Ok(folder) = File::open(dir) {
                let _ = folder.sync_all();
            }
            Ok(())
        })();
        if result.is_err() {
            let _ = fs::remove_file(temp);
        }
        result
    }

    #[unsafe(no_mangle)]
    pub extern "C" fn os_ota_put_animation(hash: View, size: i64, backup_ok: bool) -> bool {
        backup_ok && install(Path::new(SOURCE), Path::new(MEDIA), hash.get(), size).is_ok()
    }

    #[cfg(test)]
    mod tests {
        use super::*;
        use crate::ota::handoff::tests::Sandbox;
        use std::os::unix::fs::symlink;

        #[test]
        fn atomic_install_preserves_previous_image_on_errors() {
            let dir = Sandbox::new();
            let target = dir.0.join(NAME);
            let input = dir.0.join("verified");
            let hash = format!("{:x}", Sha256::digest([77u8; 512]));
            fs::write(&target, b"old").unwrap();
            fs::write(&input, [44u8; 512]).unwrap();
            assert!(install(&input, &dir.0, hash.as_bytes(), 512).is_err());
            assert!(install(&input, &dir.0, hash.as_bytes(), 513).is_err());
            assert_eq!(fs::read(&target).unwrap(), b"old");
            assert_eq!(fs::read_dir(&dir.0).unwrap().count(), 2);
            fs::write(&input, [77u8; 512]).unwrap();
            install(&input, &dir.0, hash.as_bytes(), 512).unwrap();
            assert_eq!(fs::read(&target).unwrap(), [77u8; 512]);
            assert_eq!(fs::metadata(target).unwrap().mode() & 0o777, 0o644);
        }

        #[test]
        fn no_remount_no_symlink_no_overwrite_of_unrelated_file() {
            let dir = Sandbox::new();
            let file = dir.0.join("keep");
            let hash = format!("{:x}", Sha256::digest([8u8; 512]));
            fs::write(&file, [8u8; 512]).unwrap();
            symlink(&file, dir.0.join(NAME)).unwrap();
            assert!(install(&file, &dir.0, hash.as_bytes(), 512).is_err());
            assert!(dir.0.join(NAME).is_symlink());
            assert!(!can_stage(&dir.0.join("missing"), 512));
            assert!(!can_stage(&dir.0, LIMIT + 1));
            assert!(!can_stage(&file, 512));
            assert!(!os_ota_put_animation(
                View {
                    data: hash.as_ptr(),
                    size: hash.len()
                },
                512,
                false
            ));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn unchanged_disabled_and_invalid_assets_are_never_scheduled() {
        let hash = [b'a'; 64];
        assert!(!requested(true, &[b'A'; 64], &hash, 128));
        assert!(!requested(false, &[], &hash, 128));
        assert!(!requested(true, &[], &[b'g'; 64], 128));
        assert!(!requested(true, &[], &hash[..63], 128));
        assert!(!requested(true, &[], &hash, 127));
        assert!(!requested(true, &[], &hash, LIMIT + 1));
        assert!(requested(true, &[], &hash, 128));
        assert!(requested(true, &[b'b'; 64], &hash, LIMIT));
    }

    #[test]
    fn optional_files_never_consume_firmware_or_rollback_space() {
        let boundary = 100_000_000 + 512 + LIMIT as u64;
        assert!(os_ota_room_for_animation(boundary, 100_000_000, 512));
        assert!(!os_ota_room_for_animation(boundary - 1, 100_000_000, 512));
        assert!(!os_ota_room_for_animation(u64::MAX, u64::MAX, 512));
        assert!(!os_ota_room_for_animation(0, 0, -1));
    }
}
