//! Keep the old daemon in charge until it actually starts shutting down.
//! An installer exiting before that point must unblock the panel, even if
//! exec, backup creation, or the authenticated stop request failed.
use std::ffi::c_void;
use std::fs;
use std::io;
use std::os::unix::fs::MetadataExt;
use std::os::unix::process::CommandExt;
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::time::Duration;

#[cfg(all(test, target_os = "android"))]
const SHELL: &str = "/system/bin/sh";
#[cfg(target_os = "android")]
const INSTALLER: &str = "/proc/self/exe";
#[cfg(not(target_os = "android"))]
const SHELL: &str = "/bin/sh";
#[cfg(not(target_os = "android"))]
const INSTALLER: &str = SHELL;
#[cfg(target_os = "android")]
pub(super) const ROOT: &str = "/data/local/openstation";
#[cfg(not(target_os = "android"))]
pub(super) const ROOT: &str = "/data/openstation";

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
enum Outcome {
    Stopping = 0,
    LaunchFailed = 1,
    EarlyExit = 2,
    Unverified = 3,
}

fn launch(shell: &Path, script: &Path) -> io::Result<Child> {
    let mut command = Command::new(shell);
    command
        .current_dir("/")
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    if cfg!(target_os = "android") && shell == Path::new(INSTALLER) {
        // Keep the installed name in argv[0] for the One boot supervisor.
        // Execute the current inode. Never run the contents of the marker.
        command
            .arg0(std::env::current_exe()?)
            .args(["--ota-control", "apply"]);
        for (key, value) in [
            ("ANDROID_DATA", "/data"),
            ("ANDROID_ROOT", "/system"),
            ("ANDROID_ASSETS", "/system/app"),
            ("ANDROID_STORAGE", "/storage"),
            ("EXTERNAL_STORAGE", "/sdcard"),
            ("DOWNLOAD_CACHE", "/data/cache"),
        ] {
            if std::env::var_os(key).is_none_or(|v| v.is_empty()) {
                command.env(key, value);
            }
        }
    } else {
        command.arg(script);
    }
    // SAFETY: sysconf has no pointer arguments. Query outside the forked child.
    let maxfd = unsafe { libc::sysconf(libc::_SC_OPEN_MAX) };
    let limit = i32::try_from(maxfd)
        .ok()
        .filter(|n| *n >= 3)
        .ok_or_else(|| io::Error::other("invalid descriptor limit"))?;
    // SAFETY: only async-signal-safe syscalls between fork and exec. Child
    // starts in a separate session so stopping the old daemon cannot kill it.
    unsafe {
        command.pre_exec(move || {
            if libc::setsid() < 0 {
                return Err(io::Error::last_os_error());
            }
            crate::child::private_fds(limit)
        });
    }
    command.spawn()
}

fn retire(root: &Path, original: &fs::Metadata) -> bool {
    if !matches!(root.join("ota_trial").try_exists(), Ok(false)) {
        return false;
    }
    let script = root.join("ota_apply.sh");
    let current = match fs::symlink_metadata(&script) {
        Ok(meta) => meta,
        // The helper normally retires its own script on a controlled error.
        Err(err) => return err.kind() == io::ErrorKind::NotFound,
    };
    current.is_file()
        && current.dev() == original.dev()
        && current.ino() == original.ino()
        && fs::rename(&script, root.join("ota_apply.failed.sh")).is_ok()
}

fn run(root: &Path, shell: &Path, stopping: impl Fn() -> bool) -> Outcome {
    let script = root.join("ota_apply.sh");
    let original = match fs::symlink_metadata(&script) {
        Ok(meta) if meta.is_file() && meta.len() > 0 && meta.mode() & 0o022 == 0 => meta,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Outcome::LaunchFailed,
        _ => return Outcome::Unverified,
    };
    if stopping() {
        // A shutdown requested before launch must not leave the next boot
        // blocked by an installer that never ran.
        return if retire(root, &original) {
            Outcome::LaunchFailed
        } else {
            Outcome::Unverified
        };
    }
    let failure = if let Ok(mut child) = launch(shell, &script) {
        loop {
            if stopping() {
                // A successful installation stops this process. Do not join
                // the installer here: it is waiting for us to release the lock.
                return Outcome::Stopping;
            }
            match child.try_wait() {
                Ok(None) => std::thread::sleep(Duration::from_millis(100)),
                Ok(Some(_)) => break Outcome::EarlyExit,
                Err(err) if err.kind() == io::ErrorKind::Interrupted => continue,
                Err(_) => return Outcome::Unverified,
            }
        }
    } else {
        Outcome::LaunchFailed
    };
    if retire(root, &original) {
        failure
    } else {
        Outcome::Unverified
    }
}

/// # Safety
/// The caller owns the stop flag until the function returns. The callback
/// only reads that flag, does not throw, and is never retained.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ota_handoff(
    state: *const c_void,
    stopping: extern "C" fn(*const c_void) -> bool,
) -> u32 {
    run(Path::new(ROOT), Path::new(INSTALLER), || stopping(state)) as u32
}

#[cfg(test)]
pub(super) mod tests {
    use super::*;
    use std::os::unix::fs::{PermissionsExt, symlink};
    use std::path::PathBuf;
    use std::sync::atomic::{AtomicU32, Ordering};

    pub(crate) struct Sandbox(pub(crate) PathBuf);
    impl Sandbox {
        pub(crate) fn new() -> Self {
            static NEXT: AtomicU32 = AtomicU32::new(0);
            let dir = std::env::temp_dir().join(format!(
                "os-apply-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir(&dir).unwrap();
            Self(dir)
        }
        pub(crate) fn script(&self, source: &str) {
            let path = self.0.join("ota_apply.sh");
            fs::write(&path, source).unwrap();
            fs::set_permissions(&path, fs::Permissions::from_mode(0o700)).unwrap();
        }
        fn attempt(&self) -> Outcome {
            run(&self.0, Path::new(SHELL), || false)
        }
    }
    impl Drop for Sandbox {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    fn exec_failure_and_abrupt_exit_allow_retry() {
        let t = Sandbox::new();
        assert_eq!(t.attempt(), Outcome::LaunchFailed);
        t.script("exit 0");
        assert_eq!(run(&t.0, Path::new(SHELL), || true), Outcome::LaunchFailed);
        assert!(!t.0.join("ota_apply.sh").exists());
        t.script("exit 0");
        assert_eq!(
            run(&t.0, &t.0.join("missing-shell"), || false),
            Outcome::LaunchFailed
        );
        assert!(t.0.join("ota_apply.failed.sh").exists());
        for body in ["exit 1", "exit 0", "kill -KILL $$"] {
            t.script(body);
            assert_eq!(t.attempt(), Outcome::EarlyExit);
            assert!(!t.0.join("ota_apply.sh").exists());
        }
    }

    #[test]
    fn backup_and_stop_failures_keep_the_reason() {
        let t = Sandbox::new();
        for reason in [
            "Не удалось сохранить предыдущую версию перед OTA",
            "Не удалось остановить службу",
        ] {
            t.script(&format!(
                r#"
D=$(dirname "$0")
printf '%s\n' '{reason}' > "$D/ota_last_error.txt"
mv "$0" "$D/ota_apply.failed.sh"
exit 1
"#
            ));
            assert_eq!(t.attempt(), Outcome::EarlyExit);
            assert_eq!(
                fs::read_to_string(t.0.join("ota_last_error.txt"))
                    .unwrap()
                    .trim(),
                reason
            );
            assert!(!t.0.join("ota_apply.sh").exists());
        }
    }

    #[test]
    fn never_retire_a_trial_replacement_or_symlink() {
        let t = Sandbox::new();
        symlink("ignored", t.0.join("ota_apply.sh")).unwrap();
        assert_eq!(t.attempt(), Outcome::Unverified);
        fs::remove_file(t.0.join("ota_apply.sh")).unwrap();
        t.script("exit 1");
        let old = fs::metadata(t.0.join("ota_apply.sh")).unwrap();
        fs::rename(t.0.join("ota_apply.sh"), t.0.join("superseded")).unwrap();
        t.script("exit 2");
        assert!(!retire(&t.0, &old));
        fs::write(t.0.join("ota_trial"), "active").unwrap();
        assert_eq!(t.attempt(), Outcome::Unverified);
        assert!(t.0.join("ota_apply.sh").is_file());
    }

    #[test]
    fn successful_handoff_does_not_wait_for_daemon_exit() {
        let t = Sandbox::new();
        t.script(
            r#"
D=$(dirname "$0")
echo $$ > "$D/pid"
i=0
while [ ! -e "$D/release" ] && [ "$i" -lt 6 ]; do sleep 1; i=$((i+1)); done
echo ok > "$D/done"
"#,
        );
        assert_eq!(
            run(&t.0, Path::new(SHELL), || t.0.join("pid").exists()),
            Outcome::Stopping
        );
        assert!(!t.0.join("done").exists());
        let pid = fs::read_to_string(t.0.join("pid"))
            .unwrap()
            .trim()
            .parse::<i32>()
            .unwrap();
        fs::write(t.0.join("release"), "ok").unwrap();
        // SAFETY: this test reaps only its own known child.
        assert_eq!(unsafe { libc::waitpid(pid, std::ptr::null_mut(), 0) }, pid);
        assert!(t.0.join("done").exists());
    }
}
