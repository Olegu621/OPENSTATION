//! Single active hardware encoder. No file on disk, no audio source, no
//! capture while idle. The same worker reads the encoder pipe and writes
//! to the private socket. A slow viewer has a bounded write deadline.
use openstation_plugin_ipc::server::{Message, Stream};
use openstation_virtual_monitor::{
    Profile,
    avc::{AnnexB, HEADER, codec_name},
};
use serde_json::{Value, json};
use std::io::{self, Read};
use std::os::fd::AsRawFd;
use std::os::unix::process::CommandExt;
use std::process::{Child, ChildStdout, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

const LIMIT: u64 = 170;
const PROBE: Duration = Duration::from_secs(8);
const STALL: Duration = Duration::from_secs(12);

#[derive(Default)]
pub struct Capture {
    active: AtomicBool,
    shutting_down: AtomicBool,
}
struct Owner<'a>(&'a AtomicBool);
impl Drop for Owner<'_> {
    fn drop(&mut self) {
        self.0.store(false, Ordering::Release);
    }
}
struct Recorder {
    child: Child,
    out: ChildStdout,
}
impl Recorder {
    fn start(p: Profile) -> io::Result<Self> {
        let mut cmd = Command::new("/system/bin/screenrecord");
        let parent = std::process::id() as libc::pid_t;
        cmd.args([
            "--output-format=h264",
            "--size",
            &format!("{}x{}", p.width, p.height),
            "--bit-rate",
            &p.bitrate.to_string(),
            "--time-limit",
            &LIMIT.to_string(),
            "-",
        ])
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::null());
        // SAFETY: async-signal-safe syscalls only. If the service dies, the
        // encoder must not outlive its requester, including during startup.
        unsafe {
            cmd.pre_exec(move || {
                if libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL, 0, 0, 0) < 0 {
                    return Err(io::Error::last_os_error());
                }
                if libc::getppid() != parent {
                    return Err(io::Error::from_raw_os_error(libc::ESRCH));
                }
                Ok(())
            });
        }
        let mut child = cmd.spawn()?;
        let out = child.stdout.take().expect("piped screenrecord stdout");
        Ok(Self { child, out })
    }
}
impl Drop for Recorder {
    fn drop(&mut self) {
        // Sending SIGKILL only to our direct, still-owned child is sufficient
        // for raw AVC. There is no MP4 trailer and no user file to finalize.
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

struct Sender<'a> {
    ws: &'a mut Stream,
    profile: Profile,
    base: Instant,
    last: Instant,
    sample: Instant,
    timestamp: u64,
    frames: u64,
    measured: u64,
    bytes: u64,
    codec: Option<[u8; 3]>,
    first_ms: Option<u128>,
}
fn text(ws: &mut Stream, data: Value) -> io::Result<()> {
    ws.send(Message::Text(data.to_string()))
        .map_err(io::Error::other)
}
fn error(ws: &mut Stream, code: &str) -> io::Result<()> {
    text(ws, json!({"type":"error","code":code}))
}
impl Sender<'_> {
    fn packet(&mut self, codec: [u8; 3], mut p: Vec<u8>) -> io::Result<()> {
        let t = Instant::now();
        if self.codec != Some(codec) {
            self.codec = Some(codec);
            text(
                self.ws,
                json!({"type":"config","codec":codec_name(codec),
                "width":self.profile.width,"height":self.profile.height}),
            )?;
        }
        self.timestamp = (t.duration_since(self.base).as_micros() as u64).max(self.timestamp + 1);
        p[1..HEADER].copy_from_slice(&self.timestamp.to_be_bytes());
        self.bytes += p.len() as u64;
        self.ws.send(Message::Binary(p)).map_err(io::Error::other)?;
        self.frames += 1;
        self.measured += 1;
        self.last = t;
        self.first_ms
            .get_or_insert(t.duration_since(self.base).as_millis());
        let delta = t.duration_since(self.sample).as_secs_f64();
        if delta >= 1.0 {
            text(
                self.ws,
                json!({"type":"stats","frames":self.frames,
                "fps":(self.measured as f64*10.0/delta).round()/10.0,
                "bitrate_mbps":(self.bytes as f64*0.0008/delta).round()/100.0,
                "first_frame_ms":self.first_ms,"elapsed_ms":t.duration_since(self.base).as_millis()}),
            )?;
            self.measured = 0;
            self.bytes = 0;
            self.sample = t;
        }
        Ok(())
    }
}

impl Capture {
    pub fn active(&self) -> bool {
        self.active.load(Ordering::Acquire)
    }
    pub fn stop(&self) {
        self.shutting_down.store(true, Ordering::Release);
    }
    pub fn video(&self, params: Value, ws: &mut Stream) -> io::Result<()> {
        let Some(p) = params["profile"].as_str().and_then(Profile::from_id) else {
            return error(ws, "unknown_profile");
        };
        if self.active.swap(true, Ordering::AcqRel) {
            return error(ws, "busy");
        }
        let _slot = Owner(&self.active);
        ws.get_mut()
            .set_read_timeout(Some(Duration::from_millis(250)))?;
        let now = Instant::now();
        let mut sender = Sender {
            ws,
            profile: p,
            base: now,
            last: now,
            sample: now,
            timestamp: 0,
            frames: 0,
            measured: 0,
            bytes: 0,
            codec: None,
            first_ms: None,
        };
        let mut buf = vec![0; 64 * 1024];
        let mut generation = 0u32;
        while !self.shutting_down.load(Ordering::Acquire) {
            generation += 1;
            let start = Instant::now();
            let previous = sender.frames;
            sender.codec = None;
            text(
                sender.ws,
                json!({"type":"session","profile":p.id,"session":generation}),
            )?;
            let Ok(mut recorder) = Recorder::start(p) else {
                return error(sender.ws, "encoder_unavailable");
            };
            let mut parser = AnnexB::default();
            loop {
                if self.shutting_down.load(Ordering::Acquire) {
                    return Ok(());
                }
                let mut fds = [
                    libc::pollfd {
                        fd: sender.ws.get_ref().as_raw_fd(),
                        events: libc::POLLIN,
                        revents: 0,
                    },
                    libc::pollfd {
                        fd: recorder.out.as_raw_fd(),
                        events: libc::POLLIN,
                        revents: 0,
                    },
                ];
                // SAFETY: exactly two open descriptors with a valid writable array.
                let rc = unsafe { libc::poll(fds.as_mut_ptr(), 2, 125) };
                if rc < 0 {
                    let e = io::Error::last_os_error();
                    if e.kind() == io::ErrorKind::Interrupted {
                        continue;
                    }
                    return Err(e);
                }
                if fds[0].revents != 0 {
                    match sender.ws.read() {
                        Ok(Message::Ping(_)) => {
                            let _ = sender.ws.flush();
                        }
                        Ok(Message::Pong(_)) => {}
                        _ => return Ok(()),
                    }
                }
                if fds[1].revents != 0 {
                    let size = match recorder.out.read(&mut buf) {
                        Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                        v => v?,
                    };
                    if size == 0 {
                        parser.finish(|codec, bytes| sender.packet(codec, bytes))?;
                        if start.elapsed().as_secs() < LIMIT - 3 || sender.frames == previous {
                            return error(sender.ws, "encoder_ended");
                        }
                        break;
                    }
                    if let Err(e) =
                        parser.push(&buf[..size], |codec, bytes| sender.packet(codec, bytes))
                    {
                        if e.kind() == io::ErrorKind::InvalidData {
                            return error(sender.ws, "invalid_video");
                        }
                        return Err(e);
                    }
                }
                if sender.frames == previous && start.elapsed() > PROBE {
                    return error(sender.ws, "no_frames");
                }
                if sender.frames != previous && sender.last.elapsed() > STALL {
                    return error(sender.ws, "encoder_stalled");
                }
                if start.elapsed() > Duration::from_secs(LIMIT + 1) {
                    break;
                }
            }
        }
        Ok(())
    }
}
