use super::{CHANNELS, Capture, LIMIT, reference, status, supported_build, vendor};
use std::ffi::c_void;
use std::ptr;
use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};
use std::sync::{Mutex, MutexGuard};
use std::time::{Duration, Instant};

type Stream = Capture<vendor::Engine<vendor::Libraries>>;

// The daemon owns one Station One capture stream. The control and playback
// threads never borrow a vendor handle, and no UI call borrows PCM.
static ACTIVE: AtomicBool = AtomicBool::new(false);
static PERCENT: AtomicI32 = AtomicI32::new(-1);
static PLUGGED: AtomicBool = AtomicBool::new(true);
static STATE: Mutex<status::State> = Mutex::new(status::State::EMPTY);

fn state() -> MutexGuard<'static, status::State> {
    STATE
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
}

pub(super) fn reference_enabled() -> bool {
    ACTIVE.load(Ordering::Acquire)
        && PERCENT.load(Ordering::Relaxed) > 0
        && PLUGGED.load(Ordering::Relaxed)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_one_vqe_volume(percent: i32) {
    let percent = percent.clamp(0, 100);
    if PERCENT.swap(percent, Ordering::Relaxed) > 0 && percent == 0 {
        reference::invalidate();
    }
}

// Called from the control loop. The route setter checks the cable when
// applying a route. Also catch disconnects while that route is unchanged.
#[unsafe(no_mangle)]
pub extern "C" fn os_one_vqe_poll_hdmi() {
    static LAST: Mutex<Option<Instant>> = Mutex::new(None);
    if !ACTIVE.load(Ordering::Acquire) || !reference::requested() {
        return;
    }
    let mut last = LAST
        .lock()
        .unwrap_or_else(std::sync::PoisonError::into_inner);
    let now = Instant::now();
    if last.is_some_and(|at| now.duration_since(at) < Duration::from_secs(1)) {
        return;
    }
    *last = Some(now);
    let plugged =
        std::fs::read("/sys/class/switch/hdmi/state").is_ok_and(|s| s.first() == Some(&b'1'));
    if PLUGGED.swap(plugged, Ordering::Relaxed) && !plugged {
        reference::invalidate();
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_one_vqe_suspend() {
    if ACTIVE.swap(false, Ordering::AcqRel) {
        reference::invalidate();
        *state() = status::State::EMPTY;
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_one_vqe_heading(listening: bool) -> f64 {
    if !ACTIVE.load(Ordering::Acquire) {
        return -1.;
    }
    state().heading(Instant::now(), listening)
}

/// # Safety
/// Called only on One. The output slot is writable for one snapshot.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_one_vqe_status(live: bool, out: *mut status::Snapshot) -> bool {
    if out.is_null() || !supported_build() {
        return false;
    }
    let routed = reference::routed();
    let current = if live && ACTIVE.load(Ordering::Acquire) {
        state().snapshot(Instant::now(), routed)
    } else {
        status::Snapshot::EMPTY
    };
    unsafe { ptr::write(out, current) };
    true
}

#[repr(C)]
pub struct Frame {
    samples: *const i16,
    count: usize,
    levels: [f32; CHANNELS],
}

#[repr(C)]
pub struct Message([u8; 256]);

unsafe fn fail(out: *mut Message, text: &str) {
    if let Some(message) = unsafe { out.as_mut() } {
        let mut n = text.len().min(message.0.len() - 1);
        while !text.is_char_boundary(n) {
            n -= 1;
        }
        message.0[..n].copy_from_slice(&text.as_bytes()[..n]);
        message.0[n] = 0;
    }
}

/// # Safety
/// Called only on Station One. The optional error slot is writable for this
/// call. An opaque stream is owned by a single capture thread until closed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_one_vqe_open(error: *mut Message) -> *mut c_void {
    match vendor::open() {
        Ok(v) => {
            let stream = Box::new(Capture::new(v));
            ACTIVE.store(stream.hdmi.is_some(), Ordering::Release);
            Box::into_raw(stream).cast()
        }
        Err(e) => {
            unsafe { fail(error, &e) };
            ptr::null_mut()
        }
    }
}

/// # Safety
/// The handle is null or live and exclusively owned on the capture thread.
/// Input contains frames * 10 interleaved samples. Frame and optional message
/// point to disjoint writable storage. Read the returned mono samples before
/// the next call on this stream. On failure the host closes the stream.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_one_vqe_feed(
    handle: *mut c_void,
    raw: *const i16,
    frames: usize,
    output: *mut Frame,
    error: *mut Message,
) -> bool {
    if output.is_null() {
        return false;
    }
    unsafe {
        ptr::write(
            output,
            Frame {
                samples: ptr::null(),
                count: 0,
                levels: [0.; CHANNELS],
            },
        )
    };
    if handle.is_null() || raw.is_null() || !raw.is_aligned() || !(1..=LIMIT).contains(&frames) {
        unsafe { fail(error, "Invalid Station One capture buffer") };
        return false;
    }
    let stream = unsafe { &mut *handle.cast::<Stream>() };
    let input = unsafe { std::slice::from_raw_parts(raw, frames * CHANNELS) };
    let percent = PERCENT.load(Ordering::Relaxed);
    if percent >= 0 {
        stream.processor.requested = status::volume(percent);
    }
    match stream.feed(input) {
        Ok(block) => {
            let frame = Frame {
                samples: block.pcm.as_ptr(),
                count: block.pcm.len(),
                levels: block.rms,
            };
            if frame.count > 0 && stream.hdmi.is_some() {
                let mut state = state();
                if ACTIVE.load(Ordering::Acquire) {
                    state.publish(
                        Instant::now(),
                        stream.processor.doa,
                        stream.processor.speaker,
                        stream.hdmi_status,
                    );
                }
            }
            unsafe { ptr::write(output, frame) };
            true
        }
        Err(e) => {
            os_one_vqe_suspend();
            unsafe { fail(error, &e) };
            false
        }
    }
}

/// # Safety
/// Use only on a live, exclusively owned stream or null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_one_vqe_gap(handle: *mut c_void) {
    if let Some(stream) = unsafe { handle.cast::<Stream>().as_mut() } {
        stream.discontinuity();
        *state() = status::State::EMPTY;
    }
}

/// # Safety
/// Consume a stream returned by open exactly once, or pass null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_one_vqe_close(handle: *mut c_void) {
    if !handle.is_null() {
        os_one_vqe_suspend();
        drop(unsafe { Box::from_raw(handle.cast::<Stream>()) });
    }
}
