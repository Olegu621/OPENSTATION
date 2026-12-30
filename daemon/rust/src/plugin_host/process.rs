//! Native packages run only after a station owner has pinned the executable
//! outside the plugin install tree. No manifest or HTTP request can write it.
use super::manifest::Service;
use openstation_plugin_ipc::Endpoint;
use sha2::{Digest, Sha256};
use std::fs::{File, OpenOptions, Permissions};
use std::io::{self, Read, Seek};
use std::os::fd::{AsRawFd, OwnedFd};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt, PermissionsExt};
use std::os::unix::process::CommandExt;
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

fn denied() -> io::Error {
    io::ErrorKind::PermissionDenied.into()
}

fn private_dir(path: &Path) -> io::Result<()> {
    let meta = path.symlink_metadata()?;
    if !meta.is_dir() || meta.uid() != 0 || meta.mode() & 0o022 != 0 {
        return Err(denied());
    }
    Ok(())
}
fn regular(path: &Path, max: u64) -> io::Result<File> {
    let file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK)
        .open(path)?;
    let st = file.metadata()?;
    if !st.is_file()
        || st.uid() != 0
        || st.nlink() != 1
        || st.mode() & 0o022 != 0
        || st.len() == 0
        || st.len() > max
    {
        return Err(denied());
    }
    Ok(file)
}

fn verified(root: &Path, id: &str, service: &Service) -> io::Result<File> {
    let trusted = root.join("trusted");
    let base = root.join("installed");
    let pkg = base.join(id);
    for dir in [root, &trusted, &base, &pkg] {
        private_dir(dir)?;
    }
    let mut hash = String::new();
    regular(&trusted.join(format!("{id}.sha256")), 80)?
        .take(81)
        .read_to_string(&mut hash)?;
    if !hash.trim().eq_ignore_ascii_case(&service.digest) {
        return Err(denied());
    }
    let file = regular(&pkg.join(&service.executable), 16 * 1024 * 1024)?;
    checked_executable(file, &service.digest)
}

fn checked_executable(mut file: File, expected: &str) -> io::Result<File> {
    let mut digest = Sha256::new();
    let mut buf = [0; 32 * 1024];
    file.read_exact(&mut buf[..4])?;
    if &buf[..4] != b"\x7fELF" {
        return Err(denied());
    }
    digest.update(&buf[..4]);
    loop {
        let n = file.read(&mut buf)?;
        if n == 0 {
            break;
        }
        digest.update(&buf[..n]);
    }
    if format!("{:x}", digest.finalize()) != expected {
        return Err(denied());
    }
    file.rewind()?;
    // Use this same inode for execution, including during an atomic update.
    if file.metadata()?.mode() & 0o7777 != 0o555 {
        file.set_permissions(Permissions::from_mode(0o555))?;
    }
    Ok(file)
}

// The rest of the daemon also contains native libraries. In particular,
// inherited sockets cannot be assumed to have FD_CLOEXEC set. Only affect
// the forked child and leave the stdio mapping and exec error pipe intact.
fn private_fds(limit: i32) -> io::Result<()> {
    // Pre-5.11 Android kernels do not support CLOSE_RANGE_CLOEXEC.
    #[cfg(target_os = "linux")]
    if unsafe {
        libc::syscall(
            libc::SYS_close_range,
            3u32,
            u32::MAX,
            libc::CLOSE_RANGE_CLOEXEC,
        )
    } == 0
    {
        return Ok(());
    }
    for fd in 3..limit {
        // SAFETY: F_SETFD takes a single integer flags argument and is
        // async-signal-safe. Unused descriptor numbers return EBADF.
        if unsafe { libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC) } < 0 {
            let error = io::Error::last_os_error();
            if error.raw_os_error() != Some(libc::EBADF) {
                return Err(error);
            }
        }
    }
    Ok(())
}

pub(super) mod engine;

fn isolate(cmd: &mut Command) -> io::Result<()> {
    let limit = unsafe { libc::sysconf(libc::_SC_OPEN_MAX) };
    let limit = u32::try_from(limit)
        .ok()
        .filter(|n| (3..=i32::MAX as u32).contains(n))
        .ok_or_else(denied)?;
    // SAFETY: only async-signal-safe syscalls between fork and exec. The
    // standard library applies gid/uid and clears supplementary groups.
    let parent = std::process::id() as libc::pid_t;
    unsafe {
        cmd.pre_exec(move || {
            private_fds(limit as i32)?;
            if libc::prctl(libc::PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0
                || libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL, 0, 0, 0) < 0
            {
                return Err(io::Error::last_os_error());
            }
            if libc::getppid() != parent {
                return Err(io::Error::from_raw_os_error(libc::ESRCH));
            }
            Ok(())
        });
    }
    Ok(())
}

pub(super) struct Process {
    pub endpoint: Arc<Endpoint>,
    child: Child,
    reaped: bool,
}

impl Process {
    pub fn spawn(root: &Path, id: &str, spec: &Service) -> io::Result<Self> {
        let file = verified(root, id, spec)?;
        let (endpoint, listener) = openstation_plugin_ipc::channel()?;
        let mut cmd = Command::new(format!("/proc/self/fd/{}", file.as_raw_fd()));
        cmd.arg0(&spec.executable)
            .env_clear()
            .env("PATH", "/system/bin:/usr/bin:/bin")
            .env("OPENSTATION_PLUGIN_ID", id)
            .env("OPENSTATION_HOST_API", "4")
            .current_dir("/")
            .process_group(0)
            .gid(spec.gid)
            .uid(spec.uid)
            .stdin(Stdio::from(OwnedFd::from(listener)))
            .stdout(Stdio::null())
            .stderr(Stdio::null());
        isolate(&mut cmd)?;
        let child = cmd.spawn()?;
        Ok(Self {
            child,
            endpoint: Arc::new(endpoint),
            reaped: false,
        })
    }
    pub fn exited(&mut self) -> io::Result<Option<bool>> {
        let Some(status) = self.child.try_wait()? else {
            return Ok(None);
        };
        self.reaped = true;
        Ok(Some(status.success()))
    }
    pub fn stop(&mut self, timeout: u64) {
        self.endpoint.shutdown();
        let start = Instant::now();
        while start.elapsed() < Duration::from_millis(timeout) {
            if self.reaped || self.exited().ok().flatten().is_some() {
                return;
            }
            thread::sleep(Duration::from_millis(20));
        }
        self.reap();
    }
    fn reap(&mut self) {
        if self.reaped {
            return;
        }
        // This is the process group we just created. Its leader has not
        // yet been reaped, so its PID cannot identify another process.
        let pg = self.child.id() as libc::pid_t;
        if pg > 1 {
            unsafe {
                libc::kill(-pg, libc::SIGKILL);
            }
        }
        let _ = self.child.kill();
        let _ = self.child.wait();
        self.reaped = true;
    }
}
impl Drop for Process {
    fn drop(&mut self) {
        self.reap();
    }
}
