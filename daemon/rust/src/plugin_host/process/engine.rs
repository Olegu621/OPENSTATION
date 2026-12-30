//! Optional proxy engine. Only the owner can pin a binary on the station.
//! The configuration is delivered on a one-way stream, never in argv, the
//! environment, a file in a shared directory or a shell command.
use super::{checked_executable, denied, isolate, private_dir, regular};
use std::fs::File;
use std::io::{self, Read, Write};
use std::os::fd::{AsRawFd, OwnedFd};
use std::os::unix::net::UnixStream;
use std::os::unix::process::CommandExt;
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::time::Duration;

pub(crate) struct Engine(File);
pub(crate) struct Running(Child);

impl Engine {
    // A hint for the panel, never authority to start a child. Validation
    // of the exact open executable always precedes a real launch.
    pub(crate) fn staged() -> bool {
        use std::{sync::Mutex, time::Instant};
        static LAST: Mutex<Option<(Instant, bool)>> = Mutex::new(None);
        let mut last = LAST.lock().unwrap_or_else(|e| e.into_inner());
        if let Some((at, value)) = *last {
            if at.elapsed() < Duration::from_secs(5) {
                return value;
            }
        }
        let root = super::super::ffi::host().runtime.root.clone();
        let found = root.is_some_and(|root| {
            let dir = root.join("trusted");
            private_dir(&root).is_ok()
                && private_dir(&dir).is_ok()
                && regular(&dir.join("xray.sha256"), 80).is_ok()
                && regular(&dir.join("xray"), 64 * 1024 * 1024).is_ok()
        });
        *last = Some((Instant::now(), found));
        found
    }

    pub(crate) fn trusted() -> io::Result<Self> {
        let root = super::super::ffi::host()
            .runtime
            .root
            .clone()
            .ok_or_else(denied)?;
        Self::open(&root)
    }

    fn open(root: &Path) -> io::Result<Self> {
        private_dir(root)?;
        let folder = root.join("trusted");
        private_dir(&folder)?;
        let mut digest = String::new();
        regular(&folder.join("xray.sha256"), 80)?
            .take(81)
            .read_to_string(&mut digest)?;
        let digest = digest.trim();
        if digest.len() != 64 || !digest.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err(denied());
        }
        let file = regular(&folder.join("xray"), 64 * 1024 * 1024)?;
        checked_executable(file, &digest.to_ascii_lowercase()).map(Self)
    }

    pub(crate) fn start(&self, document: &[u8]) -> io::Result<Running> {
        if document.is_empty() || document.len() > 256 * 1024 {
            return Err(io::ErrorKind::InvalidInput.into());
        }
        // Android grants INET to the unprivileged process. No TUN, root,
        // supplementary groups, network administration or shell are needed.
        #[cfg(target_os = "android")]
        let (uid, gid) = (2000, 3003);
        #[cfg(target_os = "linux")]
        let (uid, gid) = (65534, 65534);
        let (input, mut writer) = UnixStream::pair()?;
        writer.set_write_timeout(Some(Duration::from_secs(2)))?;
        writer.shutdown(std::net::Shutdown::Read)?;
        let mut cmd = Command::new(format!("/proc/self/fd/{}", self.0.as_raw_fd()));
        cmd.arg0("xray")
            .args(["run", "-format", "json", "-config", "stdin:"])
            .env_clear()
            .env("GOMAXPROCS", "2")
            .current_dir("/")
            .process_group(0)
            .gid(gid)
            .uid(uid)
            .stdin(Stdio::from(OwnedFd::from(input)))
            .stdout(Stdio::null())
            .stderr(Stdio::null());
        isolate(&mut cmd)?;
        let process = Running(cmd.spawn()?);
        writer.write_all(document)?;
        drop(writer);
        Ok(process)
    }
}

impl Running {
    pub(crate) fn alive(&mut self) -> bool {
        matches!(self.0.try_wait(), Ok(None))
    }
}
impl Drop for Running {
    fn drop(&mut self) {
        // Only this specific child's PID. Never look up or kill by name.
        if self.alive() {
            let _ = self.0.kill();
        }
        let _ = self.0.wait();
    }
}
