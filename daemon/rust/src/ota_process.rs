//! Android update ownership. The daemon already holds a POSIX write lock
//! for its lifetime. Ask the kernel who holds it instead of relying on
//! vendor pidof/killall implementations (broken or absent on Android 6).
//! Only the installed binary and its own unlinked predecessor are eligible.
//! No caller can supply a path or a PID.
use std::io;
use std::path::Path;
#[cfg(target_os = "android")]
use std::path::PathBuf;

#[cfg(any(target_os = "android", target_os = "linux"))]
mod command;
mod finalize;
mod package;
mod plan;
mod recovery;

#[cfg(target_os = "android")]
pub(crate) use android::apply::handoff_state;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Which {
    Live,
    Retired,
}
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
struct Owner {
    pid: i32,
    which: Which,
}

fn owner(pid: i32, me: i32, name: &str, exe: &Path, target: &Path) -> io::Result<Owner> {
    if pid <= 1 || pid == me || name.trim_end_matches('\n') != "openstationd" {
        return Err(io::Error::other("unexpected OTA lock owner"));
    }
    let which = if exe == target {
        Which::Live
    } else {
        // Some Android kernels retain the *source directory* and the old
        // basename on a cross-directory rename. Accept just our two fixed
        // swap locations. The caller also checks nlink and the lock twice.
        let parent = target
            .parent()
            .ok_or_else(|| io::Error::other("missing parent"))?;
        let root = if parent.ends_with("bin") {
            parent
                .parent()
                .ok_or_else(|| io::Error::other("missing root"))?
        } else {
            parent
        };
        let suffix = "openstationd (deleted)";
        if exe != parent.join(suffix)
            && exe != root.join(suffix)
            && exe != root.join("ota_tmp").join(suffix)
        {
            return Err(io::Error::other("wrong OTA executable"));
        }
        Which::Retired
    };
    Ok(Owner { pid, which })
}

trait Control {
    fn inspect(&mut self) -> io::Result<Option<Owner>>;
    fn signal(&mut self, pid: i32, force: bool) -> io::Result<()>;
    fn wait(&mut self);
}

// Do not escalate if the service changed in the meantime. In particular,
// never kill a replacement that started during rollback or a watchdog race.
fn stop(c: &mut impl Control, old: Owner, grace: u32) -> io::Result<bool> {
    for (force, count) in [(false, grace), (true, 20)] {
        if c.inspect()? != Some(old) {
            return Ok(true);
        }
        c.signal(old.pid, force)?;
        for _ in 0..count {
            c.wait();
            if c.inspect()? != Some(old) {
                return Ok(true);
            }
        }
    }
    Ok(false)
}

fn valid_trial(record: &str, boot: &str, version: &str, rebooted: bool) -> bool {
    let mut parts = record.split_ascii_whitespace();
    let Some(previous) = parts.next() else {
        return false;
    };
    !boot.is_empty()
        && !version.is_empty()
        && (previous != boot) == rebooted
        && parts.next() == Some(version)
        && parts.next().is_none()
}

fn is_one_manifest(blob: &[u8], version: &str) -> bool {
    let Ok(data) = serde_json::from_slice::<serde_json::Value>(blob) else {
        return false;
    };
    data["channel"] == "one" && data["device"] == "tulip-d1" && data["version"] == version
}

#[cfg(target_os = "android")]
mod android {
    pub(super) mod apply;
    mod files;
    use super::*;
    use std::{
        ffi::{CStr, c_char},
        fs::{self, File, OpenOptions},
        io::Read,
        os::{
            fd::AsRawFd,
            unix::fs::{MetadataExt, OpenOptionsExt},
        },
        thread,
        time::Duration,
    };

    const D: &str = "/data/local/openstation";
    fn read(path: &Path, max: u64) -> io::Result<Vec<u8>> {
        let mut data = Vec::new();
        OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
            .open(path)?
            .take(max + 1)
            .read_to_end(&mut data)?;
        if data.len() as u64 > max {
            return Err(io::Error::other("oversized OTA marker"));
        }
        Ok(data)
    }
    fn text(path: &Path) -> io::Result<String> {
        String::from_utf8(read(path, 256)?).map_err(|_| io::Error::other("invalid OTA marker"))
    }
    fn regular(f: &Path) -> bool {
        fs::symlink_metadata(f)
            .is_ok_and(|m| m.is_file() && m.len() != 0 && m.uid() == 0 && m.mode() & 0o022 == 0)
    }
    // Never open or close this file in the process that owns the lock.
    // The only in-process caller is a failed acquisition before startup.
    fn holder(fd: &File) -> io::Result<Option<i32>> {
        // SAFETY: all-zero is a valid whole-file flock starting at SEEK_SET.
        let mut lock: libc::flock = unsafe { std::mem::zeroed() };
        lock.l_type = libc::F_WRLCK as _;
        // SAFETY: lock is valid for this query and fd remains open throughout.
        if unsafe { libc::fcntl(fd.as_raw_fd(), libc::F_GETLK, &mut lock) } < 0 {
            return Err(io::Error::last_os_error());
        }
        if i32::from(lock.l_type) == libc::F_UNLCK {
            return Ok(None);
        }
        if i32::from(lock.l_type) != libc::F_WRLCK || lock.l_pid <= 1 {
            return Err(io::Error::other("invalid lock type or owner"));
        }
        Ok(Some(lock.l_pid))
    }
    pub(super) struct System {
        lock: File,
        target: PathBuf,
    }
    impl System {
        pub(super) fn open(d: &Path, one: bool) -> io::Result<Self> {
            let target = d.join(if one {
                "bin/openstationd"
            } else {
                "openstationd"
            });
            let lock = OpenOptions::new()
                .read(true)
                .write(true)
                .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
                .open(d.join("openstationd.lock"))?;
            if !lock.metadata()?.is_file() {
                return Err(io::Error::other("invalid instance lock"));
            }
            Ok(Self { lock, target })
        }
    }
    impl Control for System {
        fn inspect(&mut self) -> io::Result<Option<Owner>> {
            for _ in 0..3 {
                let Some(pid) = holder(&self.lock)? else {
                    return Ok(None);
                };
                let dir = PathBuf::from(format!("/proc/{pid}"));
                let name = text(&dir.join("comm"));
                let exe = fs::read_link(dir.join("exe"));
                let meta = fs::metadata(dir.join("exe"));
                if holder(&self.lock)? == Some(pid) {
                    let p = owner(pid, std::process::id() as i32, &name?, &exe?, &self.target)?;
                    let meta = meta?;
                    if !meta.is_file() || (p.which == Which::Retired) != (meta.nlink() == 0) {
                        return Err(io::Error::other("stale executable link"));
                    }
                    if p.which == Which::Live {
                        let dest = fs::metadata(&self.target)?;
                        if (dest.dev(), dest.ino()) != (meta.dev(), meta.ino()) {
                            return Err(io::Error::other("replaced target"));
                        }
                    }
                    return Ok(Some(p));
                }
            }
            Err(io::Error::other("unstable instance lock"))
        }
        fn signal(&mut self, pid: i32, force: bool) -> io::Result<()> {
            if pid <= 1 || holder(&self.lock)? != Some(pid) {
                return Ok(());
            }
            let sig = if force { libc::SIGKILL } else { libc::SIGTERM };
            // SAFETY: single positive process id obtained from the write lock,
            // not a caller argument, rechecked immediately before signalling.
            if unsafe { libc::kill(pid, sig) } == 0 {
                return Ok(());
            }
            let e = io::Error::last_os_error();
            if e.raw_os_error() == Some(libc::ESRCH) {
                Ok(())
            } else {
                Err(e)
            }
        }
        fn wait(&mut self) {
            thread::sleep(Duration::from_millis(100));
        }
    }

    fn equal_binaries(a: &Path, b: &Path) -> io::Result<bool> {
        let (mut a, mut b) = (File::open(a)?, File::open(b)?);
        let mut left = a.metadata()?.len();
        if left == 0 || left > 64 * 1024 * 1024 || left != b.metadata()?.len() {
            return Ok(false);
        }
        let mut x = vec![0u8; 65536];
        let mut y = vec![0u8; 65536];
        while left != 0 {
            let n = left.min(x.len() as u64) as usize;
            a.read_exact(&mut x[..n])?;
            b.read_exact(&mut y[..n])?;
            if x[..n] != y[..n] {
                return Ok(false);
            }
            left -= n as u64;
        }
        Ok(true)
    }

    // The updater that launched us can itself be older than this fix.
    // Only resume a verified, current-boot One swap, and only if the
    // unlinked instance is byte-identical to our own rollback copy.
    pub(super) fn handoff(s: &mut System, d: &Path, boot: &str, ver: &str) -> io::Result<bool> {
        if !regular(&d.join("ota_apply.sh"))
            || !regular(&d.join("openstationd.prev"))
            || !valid_trial(&text(&d.join("ota_trial"))?, boot, ver, false)
            || !is_one_manifest(&read(&d.join("ota_tmp/manifest.json"), 256 * 1024)?, ver)
        {
            return Ok(false);
        }
        if let Some(old) = s.inspect()? {
            if old.which != Which::Retired
                || !equal_binaries(
                    &PathBuf::from(format!("/proc/{}/exe", old.pid)),
                    &d.join("openstationd.prev"),
                )?
                || !stop(s, old, 100)?
            {
                return Ok(false);
            }
        }
        Ok(s.inspect()?.is_none())
    }

    fn run(cmd: &[u8], ver: &str, one: bool) -> io::Result<i32> {
        // SAFETY: getter without arguments.
        if unsafe { libc::geteuid() } != 0 {
            return Ok(2);
        }
        let d = Path::new(D);
        let mut s = System::open(d, one)?;
        let me = fs::read_link("/proc/self/exe")?;
        if cmd == b"apply" {
            return if me == s.target {
                apply::run(&mut s, d, one)
            } else {
                Ok(2)
            };
        }
        let prev = d.join("openstationd.prev");
        if !regular(&prev) {
            return Ok(2);
        }
        let boot = text(Path::new("/proc/sys/kernel/random/boot_id"))?;
        let boot = boot.trim_end();
        if cmd == b"guard" {
            return if me == s.target {
                apply::guard::watch(&mut s, d, one, boot, ver)
            } else {
                Ok(2)
            };
        }
        if cmd == b"handoff" {
            return Ok(if one && me == s.target && handoff(&mut s, d, boot, ver)? {
                0
            } else {
                2
            });
        }
        if cmd == b"restore" {
            if me != s.target
                || d.join("ota_apply.sh").try_exists()?
                || !d.join(format!("ota_guard.{boot}")).is_dir()
                || !valid_trial(&text(&d.join("ota_trial"))?, boot, ver, true)
            {
                return Ok(2);
            }
            // The guardian has already checked the previous binary's version.
            // Rename to the real destination, never over One's symlink.
            fs::rename(&prev, &s.target)?;
            // 3 means the swap succeeded, but another service already owns
            // the lock (or its identity cannot be proved). Never launch two.
            return Ok(if retired_gone(&mut s).unwrap_or(false) {
                0
            } else {
                3
            });
        }
        if me != prev
            || !regular(&d.join("ota_apply.sh"))
            || !(regular(&d.join("ota_trial.tmp")) || regular(&d.join("ota_trial")))
        {
            return Ok(2);
        }
        match cmd {
            b"stop" | b"rollback" => {
                let grace = if cmd == b"stop" { 100 } else { 80 };
                if let Some(old) = s.inspect()? {
                    if !stop(&mut s, old, grace)? {
                        return Ok(2);
                    }
                }
                Ok(if s.inspect()?.is_none() { 0 } else { 2 })
            }
            b"residue" => {
                if let Some(old) = s.inspect()? {
                    if old.which == Which::Retired && !stop(&mut s, old, 10)? {
                        return Ok(2);
                    }
                }
                Ok(0)
            }
            b"vacant" => Ok(i32::from(s.inspect()?.is_some())),
            b"report" => {
                match s.inspect()? {
                    Some(p) => println!("openstationd pid {} ({:?})", p.pid, p.which),
                    None => println!("no openstationd lock holder"),
                }
                Ok(0)
            }
            _ => Ok(2),
        }
    }

    /// # Safety
    /// The caller passes two non-null C strings for the duration of this call.
    #[unsafe(no_mangle)]
    pub unsafe extern "C" fn os_ota_control(
        cmd: *const c_char,
        version: *const c_char,
        one: u8,
    ) -> i32 {
        if cmd.is_null() || version.is_null() {
            return 2;
        }
        // SAFETY: both point to the caller's NUL-terminated strings.
        let (cmd, version) = unsafe { (CStr::from_ptr(cmd).to_bytes(), CStr::from_ptr(version)) };
        let Ok(ver) = version.to_str() else { return 2 };
        match run(cmd, ver, one != 0) {
            Ok(status) => status,
            Err(e) => {
                eprintln!("OTA process check: {e}");
                2
            }
        }
    }
}

fn retired_gone(c: &mut impl Control) -> io::Result<bool> {
    if let Some(old) = c.inspect()? {
        if old.which == Which::Live || !stop(c, old, 20)? {
            return Ok(false);
        }
    }
    Ok(c.inspect()?.is_none())
}

#[cfg(test)]
mod tests {
    use super::*;
    const OLD: Owner = Owner {
        pid: 42,
        which: Which::Retired,
    };
    const NEW: Owner = Owner {
        pid: 123,
        which: Which::Live,
    };
    #[derive(Default)]
    struct Mock {
        held: Option<Owner>,
        ticks: u32,
        changed: Option<(u32, Option<Owner>)>,
        fail: bool,
        signals: Vec<(i32, bool)>,
    }
    impl Control for Mock {
        fn inspect(&mut self) -> io::Result<Option<Owner>> {
            if self.fail {
                return Err(io::Error::other("no proc"));
            }
            Ok(self.held)
        }
        fn signal(&mut self, pid: i32, force: bool) -> io::Result<()> {
            self.signals.push((pid, force));
            Ok(())
        }
        fn wait(&mut self) {
            self.ticks += 1;
            if let Some((at, next)) = self.changed {
                if at == self.ticks {
                    self.held = next
                }
            }
        }
    }
    #[test]
    fn unrelated_pid_or_name_cannot_be_signalled() {
        let t = Path::new("/data/local/openstation/bin/openstationd");
        for pid in [-1, 0, 1, 7] {
            assert!(owner(pid, 7, "openstationd", t, t).is_err())
        }
        assert!(owner(8, 7, "sh", t, t).is_err());
        assert!(owner(8, 7, "openstationd", Path::new("/tmp/openstationd"), t).is_err());
        assert!(
            owner(
                8,
                7,
                "openstationd",
                Path::new("/data/local/openstation/openstationd"),
                t
            )
            .is_err()
        );
        assert!(
            owner(
                8,
                7,
                "openstationd",
                Path::new("/data/local/openstation/bin/openstationd (deleted)2"),
                t
            )
            .is_err()
        );
        assert_eq!(owner(123, 7, "openstationd\n", t, t).unwrap(), NEW);
        assert_eq!(
            owner(
                42,
                7,
                "openstationd",
                Path::new("/data/local/openstation/bin/openstationd (deleted)"),
                t
            )
            .unwrap(),
            OLD
        );
    }
    #[test]
    fn kernel_rename_variants_keep_strict_directory_boundaries() {
        for dest in [
            "/data/local/openstation/bin/openstationd",
            "/data/local/openstation/openstationd",
        ] {
            let target = Path::new(dest);
            for src in [
                "/data/local/openstation/ota_tmp/openstationd (deleted)",
                "/data/local/openstation/openstationd (deleted)",
            ] {
                assert_eq!(
                    owner(42, 7, "openstationd", Path::new(src), target).unwrap(),
                    OLD
                )
            }
            for other in [
                "/tmp/ota_tmp/openstationd (deleted)",
                "/data/local/openstation/ota_tmp/openstationd",
                "/data/local/openstation/tmp/openstationd (deleted)",
            ] {
                assert!(owner(42, 7, "openstationd", Path::new(other), target).is_err())
            }
        }
    }
    #[test]
    fn never_escalate_to_live_replacement() {
        for next in [
            NEW,
            Owner {
                pid: 42,
                which: Which::Live,
            },
        ] {
            let mut c = Mock {
                held: Some(OLD),
                changed: Some((3, Some(next))),
                ..Default::default()
            };
            assert!(!retired_gone(&mut c).unwrap());
            assert_eq!(c.signals, [(42, false)]);
            assert_eq!(c.held, Some(next));
            assert!(!retired_gone(&mut c).unwrap());
            assert_eq!(c.signals.len(), 1);
        }
    }
    #[test]
    fn stop_is_bounded_and_fails_closed() {
        let mut c = Mock {
            held: Some(OLD),
            fail: true,
            ..Default::default()
        };
        assert!(stop(&mut c, OLD, 10).is_err());
        assert!(c.signals.is_empty());
        c.fail = false;
        assert!(!stop(&mut c, OLD, 10).unwrap());
        assert_eq!(c.ticks, 30);
        assert_eq!(c.signals, [(42, false), (42, true)]);
    }
    #[test]
    fn graceful_and_forced_shutdown() {
        for at in [1, 20, 21, 39] {
            let mut c = Mock {
                held: Some(OLD),
                changed: Some((at, None)),
                ..Default::default()
            };
            assert!(retired_gone(&mut c).unwrap());
            assert_eq!(c.signals.len(), if at <= 20 { 1 } else { 2 });
            assert_eq!(c.ticks, at);
        }
    }
    #[test]
    fn rejects_wrong_boot_version_and_product() {
        assert!(valid_trial("boot 2.0.49\n", "boot", "2.0.49", false));
        assert!(valid_trial("boot 2.0.49\n", "next", "2.0.49", true));
        for record in [
            "",
            "boot",
            "other 2.0.49",
            "boot 2.0.48",
            "boot 2.0.49 invalid",
        ] {
            assert!(!valid_trial(record, "boot", "2.0.49", false))
        }
        let m = br#"{"version":"2.0.49","channel":"one","device":"tulip-d1"}"#;
        assert!(is_one_manifest(m, "2.0.49"));
        assert!(!is_one_manifest(m, "2.0.47"));
        assert!(!is_one_manifest(
            br#"{"version":"2.0.49","channel":"max","device":"yandexstation_2"}"#,
            "2.0.49"
        ));
        assert!(!is_one_manifest(&m[..30], "2.0.49"));
    }
}

#[cfg(all(test, target_os = "android"))]
mod device_tests {
    use super::*;
    use std::{
        fs,
        fs::OpenOptions,
        os::{fd::AsRawFd, unix::fs::PermissionsExt},
        process::{Command, Stdio},
        thread,
        time::{Duration, Instant},
    };

    #[test]
    fn child_lock_fixture() {
        let Some(folder) = std::env::var_os("OS_PRIVATE_TEST_PARENT") else {
            return;
        };
        let d = PathBuf::from(folder);
        assert!(
            d.file_name()
                .unwrap()
                .to_str()
                .unwrap()
                .starts_with("ota-lock-fixture-")
        );
        assert_eq!(
            fs::read_link("/proc/self/exe").unwrap(),
            d.join("bin/openstationd")
        );
        let fd = OpenOptions::new()
            .read(true)
            .write(true)
            .open(d.join("openstationd.lock"))
            .unwrap();
        // SAFETY: this test child takes its own isolated whole-file write lock.
        let mut fl: libc::flock = unsafe { std::mem::zeroed() };
        fl.l_type = libc::F_WRLCK as _;
        assert_eq!(
            unsafe { libc::fcntl(fd.as_raw_fd(), libc::F_SETLK, &fl) },
            0
        );
        fs::write(d.join("held"), "yes").unwrap();
        thread::sleep(Duration::from_secs(14));
    }

    #[test]
    fn old_installer_handoff_uses_a_real_posix_lock() {
        let d = std::env::temp_dir().join(format!("ota-lock-fixture-{}", std::process::id()));
        fs::create_dir(&d).unwrap();
        fs::create_dir(d.join("bin")).unwrap();
        fs::create_dir(d.join("ota_tmp")).unwrap();
        let lock = d.join("openstationd.lock");
        let target = d.join("bin/openstationd");
        let backup = d.join("openstationd.prev");
        fs::write(&lock, []).unwrap();
        let script = d.join("ota_apply.sh");
        fs::write(&script, "fixture").unwrap();
        // Android adbd may use umask 0000. The real updater writes 0755.
        fs::set_permissions(&script, fs::Permissions::from_mode(0o755)).unwrap();
        fs::write(d.join("ota_trial"), "boot 2.0.49\n").unwrap();
        fs::write(
            d.join("ota_tmp/manifest.json"),
            br#"{"version":"2.0.49","device":"tulip-d1","channel":"one"}"#,
        )
        .unwrap();
        fs::copy(std::env::current_exe().unwrap(), &target).unwrap();
        fs::copy(&target, &backup).unwrap();
        let mut child = Command::new(&target)
            .env("OS_PRIVATE_TEST_PARENT", &d)
            .args([
                "--exact",
                "ota_process::device_tests::child_lock_fixture",
                "--test-threads",
                "1",
            ])
            .stdin(Stdio::null())
            .spawn()
            .unwrap();
        let result = std::panic::catch_unwind(|| {
            let end = Instant::now() + Duration::from_secs(4);
            while !d.join("held").exists() {
                assert!(Instant::now() < end);
                thread::sleep(Duration::from_millis(12));
            }
            let mut s = android::System::open(&d, true).unwrap();
            let live = Owner {
                pid: child.id() as i32,
                which: Which::Live,
            };
            assert_eq!(s.inspect().unwrap(), Some(live));
            assert!(!android::handoff(&mut s, &d, "boot", "2.0.49").unwrap());
            fs::write(d.join("ota_tmp/openstationd"), "next").unwrap();
            fs::rename(d.join("ota_tmp/openstationd"), &target).unwrap();
            assert_eq!(
                s.inspect().unwrap(),
                Some(Owner {
                    which: Which::Retired,
                    ..live
                })
            );
            assert!(!android::handoff(&mut s, &d, "other", "2.0.49").unwrap());
            fs::write(&backup, "unrelated").unwrap();
            assert!(!android::handoff(&mut s, &d, "boot", "2.0.49").unwrap());
            fs::copy(std::env::current_exe().unwrap(), &backup).unwrap();
            fs::set_permissions(&script, fs::Permissions::from_mode(0o777)).unwrap();
            assert!(!android::handoff(&mut s, &d, "boot", "2.0.49").unwrap());
            fs::set_permissions(&script, fs::Permissions::from_mode(0o755)).unwrap();
            assert!(android::handoff(&mut s, &d, "boot", "2.0.49").unwrap());
            assert!(s.inspect().unwrap().is_none());
        });
        let _ = child.kill();
        child.wait().unwrap();
        fs::remove_dir_all(&d).unwrap();
        if let Err(e) = result {
            std::panic::resume_unwind(e)
        }
    }
}
