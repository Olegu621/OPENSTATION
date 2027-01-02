//! Station One digital VQE inputs. Only the two playback channels enter this
//! ring. No microphone or analogue feedback samples leave the capture thread.

#[cfg(target_os = "android")]
use super::reference_enabled as enabled;
use super::{ANALOG, MICS, N, PCM, REFS};
use std::sync::{Mutex, MutexGuard};

mod playback;
mod tap;
#[cfg(test)]
mod tests;

use playback::{PLAYBACK, Playback};

const CAP: usize = 8192;
const BYTES: usize = CAP * 4;
const SECOND: u64 = 1_000_000_000;
const STALE: u64 = SECOND / 4;
const DEFAULT_DELAY: i32 = 64;
const MAX_DELAY: i32 = 380;
const FRAMES_PER_MS: u64 = 16;
const MAX_QUEUED: u64 = (N + N / 2) as u64;
const _: () = assert!(MAX_QUEUED + MAX_DELAY as u64 * FRAMES_PER_MS <= CAP as u64);

#[derive(Clone, Copy, Debug)]
pub(super) struct Status {
    pub(super) active: bool,
    pub(super) rms: f32,
    pub(super) delay_ms: i32,
    pub(super) estimated_ms: i32,
    pub(super) correlation: f32,
}

impl Default for Status {
    fn default() -> Self {
        Self {
            active: false,
            rms: 0.,
            delay_ms: DEFAULT_DELAY,
            estimated_ms: -1,
            correlation: 0.,
        }
    }
}

#[cfg(any(target_os = "linux", target_os = "android"))]
fn now_ns() -> u64 {
    // The optional producer uses CLOCK_MONOTONIC, not uptime including sleep.
    let mut time = libc::timespec {
        tv_sec: 0,
        tv_nsec: 0,
    };
    // SAFETY: the OS writes one timespec to this stack slot.
    if unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut time) } != 0 {
        return 0;
    }
    time.tv_sec as u64 * SECOND + time.tv_nsec as u64
}

#[cfg(not(any(target_os = "linux", target_os = "android")))]
fn now_ns() -> u64 {
    use std::{sync::OnceLock, time::Instant};
    static START: OnceLock<Instant> = OnceLock::new();
    START.get_or_init(Instant::now).elapsed().as_nanos() as u64 + 1
}

fn lock(state: &Mutex<Playback>) -> MutexGuard<'_, Playback> {
    state
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
}

pub(super) fn requested() -> bool {
    lock(&PLAYBACK).requested
}

#[cfg(not(target_os = "android"))]
fn enabled() -> bool {
    true
}

pub(super) fn routed() -> bool {
    enabled() && requested()
}

pub(super) fn invalidate() {
    lock(&PLAYBACK).invalidate();
}

#[unsafe(no_mangle)]
pub extern "C" fn os_one_reference_route(enabled: bool) {
    lock(&PLAYBACK).route(enabled);
}

#[unsafe(no_mangle)]
pub extern "C" fn os_one_reference_end() {
    lock(&PLAYBACK).end();
}

/// # Safety
/// The caller lends frames * 2 aligned, readable i16 samples of successfully
/// queued stereo PCM at 48 kHz. A null pointer represents queued silence.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_one_reference_write(input: *const i16, frames: usize) {
    let mut playback = lock(&PLAYBACK);
    // Read the live mute/plug flags under the same lock as invalidation.
    // A write racing an unplug cannot reinstall pre-unplug samples.
    if frames == 0 || !playback.requested || !enabled() {
        return;
    }
    if frames > 48_000 || !input.is_aligned() {
        playback.end();
        return;
    }
    let pcm = if input.is_null() {
        None
    } else {
        // SAFETY: count is bounded and the host lends the buffer for this call.
        Some(unsafe { std::slice::from_raw_parts(input, frames * 2) })
    };
    playback.write(pcm, frames, now_ns());
}

fn fresh(ns: u64, now: u64) -> bool {
    ns != 0 && now >= ns && now - ns < STALE
}

#[derive(Clone, Copy, Default)]
struct Head {
    frames: u64,
    ns: u64,
}

#[derive(Default)]
struct Cursor {
    origin: u64,
    consumed: u64,
    last: Head,
    delay_ms: i32,
}

struct Window {
    start: u64,
    end: u64,
    written: u64,
    full_history: bool,
}

impl Cursor {
    fn skip(&mut self, frames: u64) {
        self.origin = frames;
        self.consumed = frames;
        self.last = Head::default();
    }

    fn next(&mut self, head: Head, now: u64, delay_ms: i32) -> Option<Window> {
        if !fresh(head.ns, now)
            || head.frames < self.last.frames
            || head.frames < self.consumed
            || (self.last.ns != 0 && !fresh(self.last.ns, head.ns))
        {
            self.skip(head.frames);
            return None;
        }
        let changed = self.last.ns != 0 && self.delay_ms != delay_ms;
        self.delay_ms = delay_ms;
        self.last = head;
        let target = head.frames.saturating_sub(delay_ms as u64 * FRAMES_PER_MS);
        if target <= self.consumed {
            return None;
        }
        // A 64 ms capture period spans either three or four 20 ms writes.
        // Keep the surplus for the next period. Resync on a larger backlog
        // or a delay edit, without ever winding the read position back.
        let start = if changed || target - self.consumed > MAX_QUEUED {
            self.consumed.max(target.saturating_sub(N as u64))
        } else {
            self.consumed
        };
        let end = target.min(start.saturating_add(N as u64));
        self.consumed = end;
        Some(Window {
            start,
            end,
            written: head.frames,
            full_history: head.frames - self.origin >= CAP as u64,
        })
    }
}

fn stereo(samples: &[u8], frame: u64) -> [i16; 2] {
    let i = (frame as usize % CAP) * 4;
    [
        i16::from_le_bytes([samples[i], samples[i + 1]]),
        i16::from_le_bytes([samples[i + 2], samples[i + 3]]),
    ]
}

// Diagnostic only. Scan 0..384 ms in 2 ms steps at 4 kHz. Energy and RMS
// use raw PCM units to match the analogue diagnostics reported by the host.
fn estimate(mic: &[f32], samples: &[u8], written: u64) -> (i32, f32) {
    let mut mono = [0.; N / 4];
    let mut energy = 0.;
    for (dst, row) in mono
        .iter_mut()
        .zip(mic.as_chunks::<MICS>().0.iter().step_by(4))
    {
        *dst = f64::from(row[0] * PCM);
        energy += *dst * *dst;
    }
    if energy < 1e4 || !energy.is_finite() {
        return (-1, 0.);
    }
    let mut best = (-1, 0.);
    for ms in (0..=384).step_by(2) {
        let start = written - N as u64 - ms as u64 * FRAMES_PER_MS;
        let mut dot = 0.;
        let mut power = 0.;
        for (i, &m) in mono.iter().enumerate() {
            let [l, r] = stereo(samples, start + (i * 4) as u64);
            let x = (f64::from(l) + f64::from(r)) * 0.5;
            dot += m * x;
            power += x * x;
        }
        if power >= 1e4 {
            let corr = (dot.abs() / (energy * power).sqrt()).min(1.) as f32;
            if corr > best.1 {
                best = (ms, corr);
            }
        }
    }
    best
}

pub(super) struct Reference {
    mix: tap::Tap,
    local: Cursor,
    route_epoch: u64,
    stream: u64,
    samples: Box<[u8]>,
    external: bool,
    checked: u64,
    estimate: (i32, f32),
}

impl Reference {
    pub(super) fn new() -> Self {
        Self {
            mix: tap::Tap::new(),
            local: Cursor::default(),
            route_epoch: 0,
            stream: 0,
            samples: vec![0; BYTES].into_boxed_slice(),
            external: false,
            checked: 0,
            estimate: (-1, 0.),
        }
    }

    pub(super) fn gap(&mut self) {
        self.reset(&PLAYBACK);
    }

    fn reset(&mut self, state: &Mutex<Playback>) {
        lock(state).end();
        self.mix.reset();
        self.estimate = (-1, 0.);
    }

    pub(super) fn fill(&mut self, mic: &[f32], reference: &mut [f32]) -> Status {
        self.fill_at(mic, reference, &PLAYBACK, routed(), now_ns)
    }

    fn fill_at(
        &mut self,
        mic: &[f32],
        reference: &mut [f32],
        state: &Mutex<Playback>,
        enabled: bool,
        clock: impl Fn() -> u64,
    ) -> Status {
        for row in reference.as_chunks_mut::<REFS>().0 {
            row[ANALOG..].fill(0.);
        }
        let epoch = lock(state).route_epoch;
        if epoch != self.route_epoch {
            self.mix.reset();
            self.route_epoch = epoch;
            self.estimate = (-1, 0.);
        }
        if !enabled || reference.len() != N * REFS || mic.len() != N * MICS {
            self.estimate = (-1, 0.);
            return Status::default();
        }

        // Probe and read outside the playback lock. A valid whole-route mix
        // wins. Advance both cursors so fallback never repeats a prior period.
        let remote = self.mix.read(&mut self.samples, &clock);
        let delay_ms = self.mix.delay_ms;
        let mut status = Status {
            delay_ms,
            ..Status::default()
        };
        let external = remote.is_some();
        let (window, now) = {
            let playback = lock(state);
            if epoch != playback.route_epoch {
                return status;
            }
            if self.stream != playback.stream {
                self.local = Cursor::default();
                self.stream = playback.stream;
                if !external {
                    self.estimate = (-1, 0.);
                }
            }
            let now = clock();
            let local = self.local.next(playback.head, now, delay_ms);
            if !external && local.is_some() {
                self.samples.copy_from_slice(&playback.samples);
            }
            (remote.or(local), now)
        };
        let Some(window) = window else {
            self.estimate = (-1, 0.);
            return status;
        };

        let mut energy = 0u64;
        for (row, frame) in reference
            .as_chunks_mut::<REFS>()
            .0
            .iter_mut()
            .zip(window.start..window.end)
        {
            let [left, right] = stereo(&self.samples, frame);
            row[ANALOG] = f32::from(left) / PCM;
            row[ANALOG + 1] = f32::from(right) / PCM;
            for x in [left, right] {
                energy += (i32::from(x) * i32::from(x)) as u64;
            }
        }
        status.active = true;
        status.rms = (energy as f64 / (2 * (window.end - window.start)) as f64).sqrt() as f32;
        if self.external != external || !window.full_history {
            self.estimate = (-1, 0.);
        }
        self.external = external;
        if window.full_history && (self.checked == 0 || now.saturating_sub(self.checked) >= SECOND)
        {
            self.checked = now;
            self.estimate = estimate(mic, &self.samples, window.written);
        }
        (status.estimated_ms, status.correlation) = self.estimate;
        status
    }
}
