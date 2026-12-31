use super::super::command;
use super::{Attempt, Failure, MAX_APK, Mode, candidate, install};
use sha2::{Digest, Sha256};
use std::ffi::OsStr;
use std::fs::{self, DirBuilder, File, OpenOptions, Permissions};
use std::io::{self, Read, Seek};
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::{DirBuilderExt, FileExt, MetadataExt, OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

#[cfg(test)]
mod tests;

const PACKAGE: &str = "com.openstation.launcher";
const MAX_TIME: Duration = Duration::from_secs(405);
const INSTALL_TIME: Duration = Duration::from_secs(180);
const QUERY_TIME: Duration = Duration::from_secs(8);

// Regular files only. A stale symlink, FIFO or device cannot stand in for
// a verified update, nor hold the OTA worker in open().
fn open(path: &Path) -> io::Result<File> {
    let file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NONBLOCK | libc::O_NOFOLLOW)
        .open(path)?;
    if !file.metadata()?.is_file() {
        return Err(io::Error::other("not a file"));
    }
    Ok(file)
}

pub(in crate::ota_process) struct Apk {
    path: PathBuf,
    file: File,
    size: u64,
}

impl Apk {
    fn new(path: &Path) -> io::Result<Self> {
        let file = open(path)?;
        let size = file.metadata()?.len();
        let mut signature = [0; 4];
        file.read_exact_at(&mut signature, 0)?;
        if !(256..=MAX_APK).contains(&size) || signature != *b"PK\x03\x04" {
            return Err(io::Error::other("bad APK"));
        }
        Ok(Self {
            path: path.into(),
            file,
            size,
        })
    }

    pub(in crate::ota_process) fn from_trial(
        dir: &Path,
        manifest: &[u8],
        version: &str,
    ) -> Option<Self> {
        let m = serde_json::from_slice(manifest).ok()?;
        let expected = candidate(&m, version)?;
        if !fs::symlink_metadata(dir).ok()?.is_dir() {
            return None;
        }
        let mut apk = Self::new(&dir.join(expected.file)).ok()?;
        let meta = apk.file.metadata().ok()?;
        if meta.mode() & 0o022 != 0 || apk.size != expected.bytes {
            return None;
        }
        #[cfg(target_os = "android")]
        if meta.uid() != 0 {
            return None;
        }
        // Validate the same open handle used by pm -S. There is no pathname
        // substitution window between this digest and the streamed install.
        let mut hash = Sha256::new();
        if io::copy(&mut (&apk.file).take(apk.size + 1), &mut hash).ok()? != apk.size
            || !expected
                .sha
                .eq_ignore_ascii_case(&format!("{:x}", hash.finalize()))
        {
            return None;
        }
        apk.file.rewind().ok()?;
        Some(apk)
    }

    fn same(&self, path: &Path) -> io::Result<bool> {
        let other = open(path)?;
        if other.metadata()?.len() != self.size || self.file.metadata()?.len() != self.size {
            return Ok(false);
        }
        let mut a = vec![0; 65536];
        let mut b = vec![0; 65536];
        let mut offset = 0;
        while offset < self.size {
            let n = (self.size - offset).min(a.len() as u64) as usize;
            self.file.read_exact_at(&mut a[..n], offset)?;
            other.read_exact_at(&mut b[..n], offset)?;
            if a[..n] != b[..n] {
                return Ok(false);
            }
            offset += n as u64;
        }
        Ok(true)
    }

    fn installed(&self, output: &[u8]) -> bool {
        output
            .split(|&v| v == b'\n')
            .filter_map(|line| line.strip_prefix(b"package:"))
            .map(|p| Path::new(OsStr::from_bytes(p.strip_suffix(b"\r").unwrap_or(p))))
            .any(|p| {
                p.is_absolute()
                    && p.extension() == Some(OsStr::new("apk"))
                    && self.same(p).unwrap_or(false)
            })
    }
}

// On API 21–23 the package manager reads a file itself. Expose one checked
// public APK in a traversal-only directory. The private OTA area stays private.
struct Stage(PathBuf);

impl Stage {
    fn copy(apk: &Apk, temp: &Path) -> io::Result<Self> {
        let mut random = [0u8; 16];
        File::open("/dev/urandom")?.read_exact(&mut random)?;
        let dir = temp.join(format!(
            "openstation-pm-{:032x}",
            u128::from_le_bytes(random)
        ));
        DirBuilder::new().mode(0o700).create(&dir)?;
        let stage = Self(dir);
        let path = stage.path();
        let mut dest = OpenOptions::new()
            .write(true)
            .create_new(true)
            .mode(0o600)
            .open(&path)?;
        let mut source = apk.file.try_clone()?;
        source.rewind()?;
        if io::copy(&mut source.take(apk.size + 1), &mut dest)? != apk.size || !apk.same(&path)? {
            return Err(io::Error::other("incomplete staging"));
        }
        dest.set_permissions(Permissions::from_mode(0o644))?;
        fs::set_permissions(&stage.0, Permissions::from_mode(0o711))?;
        Ok(stage)
    }
    fn path(&self) -> PathBuf {
        self.0.join("verified.apk")
    }
}

impl Drop for Stage {
    fn drop(&mut self) {
        let _ = fs::remove_file(self.path());
        let _ = fs::remove_dir(&self.0);
    }
}

fn install_with(
    apk: &Apk,
    legacy: bool,
    temp: &Path,
    pm: impl Fn(&[&str], Option<&File>, Duration) -> io::Result<command::Reply>,
    pause: impl Fn(Duration),
) -> Result<(), Failure> {
    let start = Instant::now();
    let remaining = |limit: Duration| limit.min(MAX_TIME.saturating_sub(start.elapsed()));
    let active = || {
        let args: &[&str] = if legacy {
            &["path", PACKAGE]
        } else {
            &["path", "--user", "0", PACKAGE]
        };
        pm(args, None, remaining(QUERY_TIME)).is_ok_and(|r| r.success() && apk.installed(&r.output))
    };
    // A daemon rollback intentionally leaves Android's application data and
    // the already committed APK alone. On retry, do not stop the launcher
    // again when the installed bytes match, even on a same-version rebuild.
    if active() {
        eprintln!("Launcher already matches the staged APK");
        return Ok(());
    }
    install(
        legacy,
        |mode| {
            let mut args = vec!["install", "--user", "0", "-r"];
            let bytes = apk.size.to_string();
            let stage;
            let path;
            let input = match mode {
                Mode::Stream => {
                    args.extend(["-S", &bytes]);
                    Some(&apk.file)
                }
                Mode::Legacy => {
                    stage = Stage::copy(apk, temp).map_err(|_| Failure::Stage)?;
                    path = stage.path();
                    args.push(path.to_str().ok_or(Failure::Stage)?);
                    None
                }
                Mode::Path => {
                    let before = apk.file.metadata().map_err(|_| Failure::File)?;
                    let current = fs::symlink_metadata(&apk.path).map_err(|_| Failure::File)?;
                    if !current.is_file()
                        || before.ino() != current.ino()
                        || before.dev() != current.dev()
                        || current.len() != apk.size
                    {
                        return Err(Failure::File);
                    }
                    args.push(apk.path.to_str().ok_or(Failure::File)?);
                    None
                }
            };
            let reply =
                pm(&args, input, remaining(INSTALL_TIME)).map_err(|_| Failure::Unavailable)?;
            // Never log arbitrary installer output or pass it to the web panel.
            let status = if reply.timeout {
                "timeout"
            } else if reply.success() {
                "returned"
            } else {
                "rejected"
            };
            eprintln!("Launcher install ({mode:?}, {status})");
            Ok(Attempt {
                code: reply.code,
                timeout: reply.timeout,
                output: reply.output,
            })
        },
        |_, retry| {
            if retry {
                pause(remaining(Duration::from_secs(1)));
            }
            active()
        },
    )
}

#[cfg(target_os = "android")]
fn apply(apk: &Apk) -> Result<(), Failure> {
    let mut sdk = [0u8; libc::PROP_VALUE_MAX as usize];
    // SAFETY: NUL-terminated property name and the full bionic value buffer.
    let len = unsafe {
        libc::__system_property_get(c"ro.build.version.sdk".as_ptr(), sdk.as_mut_ptr().cast())
    };
    let legacy = len == 2 && matches!(&sdk[..2], b"21" | b"22" | b"23");
    let result = install_with(
        apk,
        legacy,
        Path::new("/data/local/tmp"),
        |args, input, budget| command::run("/system/bin/pm", args, input, true, budget),
        std::thread::sleep,
    );
    if result.is_ok() {
        eprintln!("Launcher verified for user 0");
    }
    result
}

#[cfg(target_os = "android")]
impl Apk {
    pub(in crate::ota_process) fn install(&self) -> Result<(), &'static str> {
        apply(self).map_err(|why| {
            why.message()
                .to_str()
                .unwrap_or("Не удалось установить лаунчер.")
        })
    }
}

// Called only for an already checked launcher during APK-only OTA / repair.
// The detached installer uses a pinned Apk with readiness and digest gates.
#[cfg(target_os = "android")]
#[unsafe(no_mangle)]
pub extern "C" fn os_ota_launcher(path: crate::ota::View) -> *const std::ffi::c_char {
    match Apk::new(Path::new(OsStr::from_bytes(path.get())))
        .map_err(|_| Failure::File)
        .and_then(|apk| apply(&apk))
    {
        Ok(()) => std::ptr::null(),
        Err(reason) => reason.message().as_ptr(),
    }
}
