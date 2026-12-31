//! Optional, independently provisioned Max runtime. No shell, download, or
//! owner-provided command. Launch only the verified executable over loopback.
use sha2::{Digest, Sha256};
use std::{
    fs,
    os::fd::AsRawFd,
    os::unix::{
        fs::{MetadataExt, OpenOptionsExt},
        process::CommandExt,
    },
    path::Path,
    process::{Command, Stdio},
    sync::OnceLock,
};
const ROOT: &str = "/data/local/openstation";
const BASE: &str = "/data/local/openstation/kvant_local";
const MODEL: &str = "kvant_server_arm64";
const VOICE: &str = "silero/kvant_silero_arm64";
fn runtime(voice: bool) -> Option<fs::File> {
    let base = Path::new(BASE);
    let parent = fs::symlink_metadata(ROOT).ok()?;
    if !parent.is_dir() || parent.uid() != 0 || parent.mode() & 0o077 != 0 {
        return None;
    }
    for d in [base.to_owned(), base.join("silero")]
        .iter()
        .take(if voice { 2 } else { 1 })
    {
        let meta = d.symlink_metadata().ok()?;
        if !meta.is_dir() || meta.uid() != 0 {
            return None;
        }
    }
    let file = fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC)
        .open(base.join(if voice { VOICE } else { MODEL }))
        .ok()?;
    let meta = file.metadata().ok()?;
    if !meta.is_file() || meta.uid() != 0 || meta.mode() & 0o122 != 0o100 || meta.len() > 2_000_000
    {
        return None;
    }
    let mut hash = Sha256::new();
    std::io::copy(&mut &file, &mut hash).ok()?;
    let digest = format!("{:x}", hash.finalize());
    let trusted = if voice {
        digest == "127d533cd4034f27df65136655dfb39d9866dd9af8fcf0058bb1ac8c88bbcbaa"
    } else {
        matches!(
            digest.as_str(),
            "237a0ff4f2fa242b83364707e9a7a0f6e1b05a87804a8672d10e98699bc5326e"
                | "fafa7d61e4e77b184cc8493ea22cb4fd207d32c9c0e1aefea84f0db8b58da5ab"
        )
    };
    trusted.then_some(file)
}

pub(super) fn available(voice: bool) -> bool {
    static CHECK: [OnceLock<bool>; 2] = [OnceLock::new(), OnceLock::new()];
    *CHECK[voice as usize].get_or_init(|| runtime(voice).is_some())
}

pub(super) fn start(voice: bool) -> bool {
    use std::{
        sync::Mutex,
        time::{Duration, Instant},
    };
    static LAST: Mutex<[Option<Instant>; 2]> = Mutex::new([None, None]);
    let mut times = LAST.lock().unwrap_or_else(|e| e.into_inner());
    let last = &mut times[voice as usize];
    if last.is_some_and(|t| t.elapsed() < Duration::from_secs(30)) {
        return false;
    }
    *last = Some(Instant::now());
    let Some(file) = runtime(voice) else {
        return false;
    };
    let mut cmd = Command::new(format!("/proc/self/fd/{}", file.as_raw_fd()));
    cmd.current_dir(BASE)
        .env_clear()
        .env("LD_LIBRARY_PATH", "/data/local/openstation/lib")
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    if voice {
        cmd.args([
            "--dir",
            "silero",
            "--speaker",
            "xenia",
            "--serve",
            "8092",
            "--threads",
            "2",
        ]);
    } else {
        cmd.args([
            "--model",
            "kvant_openstation_96m.safetensors",
            "--tok",
            "kvant_tok.bin",
            "--sys",
            "openstation_sys_prompt.txt",
            "--host",
            "127.0.0.1",
            "--port",
            "8091",
            "--threads",
            "2",
        ]);
    }
    // SAFETY: only async-signal-safe descriptor operations between fork and exec.
    unsafe {
        cmd.pre_exec(|| crate::child::private_fds(65536));
    }
    let Ok(mut process) = cmd.spawn() else {
        return false;
    };
    let _ = std::thread::Builder::new()
        .name("kvant-wait".into())
        .spawn(move || {
            let _ = process.wait();
        });
    true
}
