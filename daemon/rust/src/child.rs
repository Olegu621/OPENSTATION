use std::io;

// The rest of the daemon also contains native libraries. In particular,
// inherited sockets cannot be assumed to have FD_CLOEXEC set. Only affect
// the forked child and leave the stdio mapping and exec error pipe intact.
pub(crate) fn private_fds(limit: i32) -> io::Result<()> {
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
