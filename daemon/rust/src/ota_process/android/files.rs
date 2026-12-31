//! OTA storage. All names are internal, and publication is a single rename
//! in the destination directory. Do not sync unrelated filesystems or
//! truncate the last good copy on ENOSPC.
use super::*;
use std::io::Write;
use std::os::unix::fs::PermissionsExt;
use std::time::{SystemTime, UNIX_EPOCH};

pub(super) fn check(ok: bool, why: &'static str) -> io::Result<()> {
    if ok {
        Ok(())
    } else {
        Err(io::Error::other(why))
    }
}

pub(super) fn directory(path: &Path) -> io::Result<()> {
    let m = fs::symlink_metadata(path)?;
    check(
        m.is_dir() && m.uid() == 0 && m.mode() & 0o022 == 0,
        "untrusted OTA directory",
    )
}

pub(super) fn exists(path: &Path) -> io::Result<bool> {
    match fs::symlink_metadata(path) {
        Ok(_) => Ok(true),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(false),
        Err(e) => Err(e),
    }
}

pub(super) fn discard(path: &Path) -> io::Result<()> {
    match fs::remove_file(path) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        result => result,
    }
}

pub(super) fn durable(dir: &Path) -> io::Result<()> {
    File::open(dir)?.sync_all()
}

pub(super) fn source(path: &Path, max: u64) -> io::Result<File> {
    let f = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NONBLOCK | libc::O_NOFOLLOW)
        .open(path)?;
    let m = f.metadata()?;
    check(
        m.is_file() && m.uid() == 0 && m.mode() & 0o022 == 0 && (1..=max).contains(&m.len()),
        "invalid OTA source",
    )?;
    Ok(f)
}

pub(super) fn same(pin: &File, path: &Path) -> io::Result<()> {
    let m = fs::symlink_metadata(path)?;
    let expected = pin.metadata()?;
    check(
        m.is_file() && (m.dev(), m.ino()) == (expected.dev(), expected.ino()),
        "OTA file changed",
    )
}

fn publish(
    path: &Path,
    mode: u32,
    replace: bool,
    fill: impl FnOnce(&mut File) -> io::Result<()>,
) -> io::Result<File> {
    let tick = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_nanos();
    let tmp = path.with_file_name(format!(".ota-{}-{tick}.tmp", std::process::id()));
    let mut f = OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .custom_flags(libc::O_NOFOLLOW)
        .open(&tmp)?;
    let result = (|| {
        fill(&mut f)?;
        f.set_permissions(fs::Permissions::from_mode(mode))?;
        f.sync_all()?;
        if replace {
            fs::rename(&tmp, path)?;
        } else {
            // Atomic create-if-absent, including on Android 6. A second
            // installer must never be able to replace a live plan.
            fs::hard_link(&tmp, path)?;
        }
        Ok(f)
    })();
    if result.is_err() || !replace {
        let _ = discard(&tmp);
    }
    result
}

pub(super) fn store(path: &Path, mode: u32, value: &str) -> io::Result<()> {
    publish(path, mode, true, |out| out.write_all(value.as_bytes())).map(drop)
}

pub(super) fn create(path: &Path, value: &str) -> io::Result<()> {
    publish(path, 0o600, false, |out| out.write_all(value.as_bytes())).map(drop)
}

pub(super) fn backup(src: &Path, dst: &Path, mode: u32, max: u64) -> io::Result<File> {
    let input = source(src, max)?;
    let n = input.metadata()?.len();
    publish(dst, mode, true, |out| {
        check(
            io::copy(&mut input.take(n + 1), out)? == n,
            "incomplete OTA backup",
        )
    })?;
    // Close the writing descriptor before a possible exec (ETXTBSY).
    source(dst, max)
}

// Keep .prev in place until the trial is retired. Even a power cut between
// restoring the old executable and its manifest must leave a recovery path.
pub(super) fn restore_copy(pin: &File, previous: &Path, dest: &Path) -> io::Result<()> {
    same(pin, previous)?;
    let temp = dest.with_file_name(format!(".restore-{}.tmp", std::process::id()));
    discard(&temp)?;
    fs::hard_link(previous, &temp)?;
    let result = same(pin, &temp).and_then(|_| fs::rename(&temp, dest));
    // POSIX rename is a no-op if both names already refer to the same inode.
    let _ = discard(&temp);
    result
}

pub(super) fn lock_marker(d: &Path) -> io::Result<File> {
    let path = d.join("ota_apply.sh");
    let file = source(&path, 256)?;
    // SAFETY: this is an independent lock on the inert marker, not the
    // service's POSIX lock. It is released automatically on process death.
    if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return Err(io::Error::last_os_error());
    }
    same(&file, &path)?;
    Ok(file)
}

pub(super) fn redirect(d: &Path) -> io::Result<()> {
    let log = publish(&d.join("ota.log"), 0o600, true, |_| Ok(()))?;
    for fd in [libc::STDOUT_FILENO, libc::STDERR_FILENO] {
        // SAFETY: the isolated helper owns its standard streams. No other
        // threads or Android clients have been started at this point.
        if unsafe { libc::dup2(log.as_raw_fd(), fd) } < 0 {
            return Err(io::Error::last_os_error());
        }
    }
    Ok(())
}
