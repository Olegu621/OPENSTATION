//! Bound a single Android client by the process we started, never by pipe
//! EOF. A Binder service or a shell grandchild can keep a copy of stdout.
use std::fs::File;
use std::io::{self, Read};
use std::os::fd::{AsRawFd, FromRawFd};
use std::os::unix::process::CommandExt;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

const CAPTURE: usize = 8192;
const TICK: Duration = Duration::from_millis(20);

pub(super) struct Reply {
    pub code: Option<i32>,
    pub timeout: bool,
    pub output: Vec<u8>,
}

impl Reply {
    pub fn success(&self) -> bool {
        !self.timeout && self.code == Some(0)
    }
}

fn collect(pipe: &mut File, out: &mut Vec<u8>) -> io::Result<()> {
    // Limit both memory and work per turn. Even an endlessly writing client
    // must yield to the deadline and the waitpid check.
    let mut buf = [0; 4096];
    for _ in 0..16 {
        match pipe.read(&mut buf) {
            Ok(0) => break,
            Ok(n) => out.extend_from_slice(&buf[..n.min(CAPTURE - out.len())]),
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => break,
            Err(e) => return Err(e),
        }
    }
    Ok(())
}

fn terminate(child: &mut Child) {
    // We have not reaped the child, so this group ID cannot have been reused.
    // No caller-supplied PID or process name is involved.
    if let Ok(pid @ 2..) = i32::try_from(child.id()) {
        // SAFETY: this is our own private process group, see process_group below.
        unsafe { libc::kill(-pid, libc::SIGKILL) };
    }
    let _ = child.kill();
    // A client stuck in an uninterruptible kernel operation must not hold
    // the installer indefinitely, even after SIGKILL.
    for _ in 0..20 {
        match child.try_wait() {
            Ok(Some(_)) | Err(_) => break,
            Ok(None) => std::thread::sleep(Duration::from_millis(10)),
        }
    }
}

pub(super) fn run(
    tool: &str,
    args: &[&str],
    input: Option<&File>,
    capture: bool,
    budget: Duration,
) -> io::Result<Reply> {
    client(Command::new(tool), args, input, capture, budget)
}

// Keep station-only libraries out of the system clients (pm, am and reboot).
#[cfg(target_os = "android")]
pub(super) fn daemon(tool: &std::path::Path, arg: &str, one: bool) -> io::Result<Reply> {
    let mut child = Command::new(tool);
    child.env(
        "LD_LIBRARY_PATH",
        "/data/local/openstation/lib:/vendor/lib64:/system/lib64",
    );
    let shim = "/data/local/openstation/lib/libfortify_compat.so";
    if one && std::path::Path::new(shim).is_file() {
        child.env("LD_PRELOAD", shim);
    }
    client(
        child,
        &[arg],
        None,
        arg == "--version",
        Duration::from_secs(8),
    )
}

fn client(
    mut command: Command,
    args: &[&str],
    input: Option<&File>,
    capture: bool,
    budget: Duration,
) -> io::Result<Reply> {
    let start = Instant::now();
    if budget.is_zero() {
        return Err(io::ErrorKind::TimedOut.into());
    }
    let (mut reader, stdout, stderr) = if capture {
        let mut fds = [-1; 2];
        // SAFETY: the two output slots are writable. Each successful descriptor
        // is moved into exactly one File before any fallible operation.
        if unsafe { libc::pipe2(fds.as_mut_ptr(), libc::O_CLOEXEC) } != 0 {
            return Err(io::Error::last_os_error());
        }
        let [reader, writer] = fds.map(|fd| unsafe { File::from_raw_fd(fd) });
        let fd = reader.as_raw_fd();
        // SAFETY: the reader owns this fd. Never mark the write side
        // nonblocking, since that would change the client's behavior.
        let flags = unsafe { libc::fcntl(fd, libc::F_GETFL) };
        if flags < 0 || unsafe { libc::fcntl(fd, libc::F_SETFL, flags | libc::O_NONBLOCK) } < 0 {
            return Err(io::Error::last_os_error());
        }
        (
            Some(reader),
            Stdio::from(writer.try_clone()?),
            Stdio::from(writer),
        )
    } else {
        (None, Stdio::null(), Stdio::null())
    };
    let stdin = match input {
        Some(file) => Stdio::from(file.try_clone()?),
        None => Stdio::null(),
    };
    command
        .args(args)
        .process_group(0)
        .stdin(stdin)
        .stdout(stdout)
        .stderr(stderr);
    // SAFETY: sysconf is queried in the parent and has no pointer arguments.
    let limit = i32::try_from(unsafe { libc::sysconf(libc::_SC_OPEN_MAX) })
        .ok()
        .filter(|n| *n >= 3)
        .ok_or_else(|| io::Error::other("invalid descriptor limit"))?;
    // SAFETY: only fcntl runs between fork and exec.
    unsafe { command.pre_exec(move || crate::child::private_fds(limit)) };
    let mut child = command.spawn()?;
    drop(command);
    let mut output = Vec::new();
    loop {
        if let Err(e) = reader.as_mut().map(|p| collect(p, &mut output)).transpose() {
            terminate(&mut child);
            return Err(e);
        }
        match child.try_wait() {
            Ok(Some(status)) => {
                if let Some(pipe) = &mut reader {
                    collect(pipe, &mut output)?;
                }
                return Ok(Reply {
                    code: status.code(),
                    timeout: false,
                    output,
                });
            }
            Ok(None) => {}
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
        let remaining = budget.saturating_sub(start.elapsed());
        if remaining.is_zero() {
            terminate(&mut child);
            return Ok(Reply {
                code: None,
                timeout: true,
                output,
            });
        }
        std::thread::sleep(remaining.min(TICK));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[cfg(target_os = "android")]
    const SHELL: &str = "/system/bin/sh";
    #[cfg(not(target_os = "android"))]
    const SHELL: &str = "/bin/sh";

    #[test]
    fn copied_pipe_does_not_extend_the_lifetime_of_a_successful_call() {
        let start = Instant::now();
        let reply = run(
            SHELL,
            &["-c", "sleep 3 & echo reported >&2"],
            None,
            true,
            Duration::from_secs(2),
        )
        .unwrap();
        assert!(reply.success());
        assert_eq!(reply.output, b"reported\n");
        assert!(start.elapsed() < Duration::from_secs(2));
    }

    #[test]
    fn output_is_bounded_even_while_a_stalled_client_writes() {
        let at = Instant::now();
        let reply = run(
            SHELL,
            &[
                "-c",
                "while :; do echo aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa; done",
            ],
            None,
            true,
            Duration::from_millis(450),
        )
        .unwrap();
        assert!(reply.timeout && !reply.success());
        assert_eq!(reply.output.len(), CAPTURE);
        assert!(at.elapsed() < Duration::from_secs(3));
        assert!(
            run(
                SHELL,
                &["-c", "exit 0"],
                None,
                false,
                Duration::from_secs(2)
            )
            .unwrap()
            .success()
        );
    }
}
