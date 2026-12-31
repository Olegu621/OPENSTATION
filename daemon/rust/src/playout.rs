//! Device presentation clock for the assistant's earcon and synthesized speech.
//! The audio engine serializes output ports. Only one assistant utterance may be
//! current. Opening a new one invalidates old callbacks without retaining a map.
//! Ordinary audio advances the device cursor without acquiring a lock.
use std::sync::{Mutex, MutexGuard};

mod launcher;

#[repr(C)]
#[derive(Default)]
pub struct Port {
    /// Device frames, including priming, silence, expansion and padding.
    written: u64,
    /// Zero if no hardware query is needed.
    pending: u64,
}

#[derive(Default)]
pub struct Output(Mutex<Clip>);

#[derive(Default)]
struct Clip {
    id: u64,
    expected: u64,
    submitted: u64,
    target: u64,
    heard: u64,
    time: i64,
    sealed: bool,
    failed: bool,
}

impl Output {
    fn lock(&self) -> MutexGuard<'_, Clip> {
        self.0.lock().unwrap_or_else(|e| e.into_inner())
    }
}

impl Clip {
    fn active(&self, id: u64) -> bool {
        id != 0 && id == self.id && !self.failed
    }

    fn result(&self, id: u64) -> i64 {
        if !self.active(id) {
            -1
        } else if self.sealed && self.expected > 0 && self.heard == self.expected {
            self.time
        } else {
            0
        }
    }

    fn fail(&mut self, id: u64) {
        if self.result(id) == 0 {
            self.failed = true;
        }
    }

    fn submitted(&mut self, id: u64, real: u64, target: u64) -> bool {
        if !self.active(id) || self.result(id) != 0 {
            return false;
        }
        let Some(n) = self.submitted.checked_add(real) else {
            self.failed = true;
            return false;
        };
        if n > self.expected || target == 0 {
            self.failed = true;
            return false;
        }
        self.submitted = n;
        self.target = target;
        true
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_output_new() -> *mut Output {
    Box::into_raw(Box::default())
}

/// # Safety
/// Called once after joining the worker and stopping all producers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_output_free(output: *mut Output) {
    if !output.is_null() {
        // SAFETY: consumes the unique os_output_new allocation.
        drop(unsafe { Box::from_raw(output) });
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_output_begin(output: &Output) -> u64 {
    let mut c = output.lock();
    let id = c.id.wrapping_add(1).max(1);
    *c = Clip {
        id,
        ..Default::default()
    };
    id
}

/// Call under the engine's queue lock before publishing this packet.
#[unsafe(no_mangle)]
pub extern "C" fn os_output_queue(output: &Output, id: u64, frames: usize) -> bool {
    if id == 0 {
        return true;
    }
    let mut c = output.lock();
    if !c.active(id) || c.sealed || frames == 0 {
        return false;
    }
    if let Some(total) = c.expected.checked_add(frames as u64) {
        c.expected = total;
        true
    } else {
        c.failed = true;
        false
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_output_seal(output: &Output, id: u64) {
    let mut c = output.lock();
    if c.active(id) {
        c.sealed = true;
        c.failed = c.expected == 0;
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_output_cancel(output: &Output, id: u64) {
    let mut c = output.lock();
    let ticket = if id == 0 { c.id } else { id };
    c.fail(ticket);
}

/// A positive monotonic timestamp means that the last real sample played.
/// Zero means waiting. Negative means cancelled, superseded or unconfirmed.
#[unsafe(no_mangle)]
pub extern "C" fn os_output_time(output: &Output, id: u64) -> i64 {
    output.lock().result(id)
}

/// For streaming backpressure and bounded end-of-output waits. Frames at 48 kHz.
#[unsafe(no_mangle)]
pub extern "C" fn os_output_backlog(output: &Output, id: u64) -> i64 {
    let c = output.lock();
    if !c.active(id) {
        -1
    } else {
        c.expected.saturating_sub(c.heard).min(i64::MAX as u64) as i64
    }
}

/// Track frames actually accepted by a device. Native includes any trailing
/// zero pad. A 96 kHz ALSA port consumes two native frames per real 48 kHz frame.
#[unsafe(no_mangle)]
pub extern "C" fn os_port_write(
    output: &Output,
    p: &mut Port,
    id: u64,
    real: usize,
    native: usize,
    twice: bool,
) -> bool {
    let before = p.written;
    p.written = before.saturating_add(native as u64);
    if id != 0 {
        let span = (real as u64).saturating_mul(if twice { 2 } else { 1 });
        let mut c = output.lock();
        if span == 0 || span > native as u64 || before.checked_add(native as u64).is_none() {
            c.fail(id);
        } else if c.submitted(id, real as u64, before + span) {
            p.pending = id;
        }
    }
    p.pending != 0
}

/// Absolute position (AAudio / OpenSL) or remaining device delay (ALSA).
/// Never infer success from an empty application queue or elapsed wall time.
#[unsafe(no_mangle)]
pub extern "C" fn os_port_sample(
    output: &Output,
    p: &mut Port,
    position: i64,
    delay: bool,
    now: i64,
) {
    if p.pending == 0 || position < 0 || now <= 0 {
        return;
    }
    let pos = position as u64;
    if pos > p.written {
        return;
    }
    let seen = if delay { p.written - pos } else { pos };
    let mut c = output.lock();
    if !c.active(p.pending) {
        p.pending = 0;
    } else if seen >= c.target {
        c.heard = c.submitted;
        c.time = now;
        p.pending = 0;
    } else {
        // A position in an older write still bounds the outstanding queue.
        // Padding, unrelated writes and 96 kHz expansion only make this a
        // conservative lower bound. Partial progress never completes a clip.
        c.heard = c.heard.max(c.submitted.saturating_sub(c.target - seen));
    }
}

/// A reset/disconnect invalidates only sound still awaiting presentation
/// from this port. Other, not-yet-submitted clips may use its replacement.
#[unsafe(no_mangle)]
pub extern "C" fn os_port_close(output: &Output, p: &mut Port) {
    if p.pending != 0 {
        output.lock().fail(p.pending);
    }
    *p = Port::default();
}

#[cfg(test)]
mod tests;
