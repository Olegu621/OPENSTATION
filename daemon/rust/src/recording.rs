//! Single-owner 16 kHz microphone history, outgoing queue and chat recording.
//! The caller detaches each outgoing batch under the session mutex. Neither
//! recording nor network I/O holds that mutex. No allocation per sample.
use crate::timing::{
    ChatWindow, MAX_SPEECH, os_chat_done, os_chat_voice, os_continuation_offset,
    os_wake_preroll_samples,
};
use std::collections::VecDeque;

mod wake_window;

const RATE: usize = 16000;
const CONNECTING: usize = RATE * 20;
const STREAMING: usize = RATE * 5;
const HISTORY: usize = RATE * 8;
const FOLLOW_LEAD: usize = RATE / 2;
const RECORDING: usize = RATE * (MAX_SPEECH as usize / 1000 + 1);

#[derive(Default)]
pub struct Pcm {
    data: VecDeque<i16>,
    // Capture uses the same monotonically increasing sample clock after
    // mute, history invalidation and a change to the pre-roll setting.
    end: u64,
    limit: usize,
    chat: Option<ChatWindow>,
}

impl Pcm {
    fn clear(&mut self) {
        self.data.clear();
        self.chat = None;
    }

    fn keep(&mut self, n: usize) {
        self.data.drain(..self.data.len().saturating_sub(n));
    }

    fn push(&mut self, input: &[i16], limit: usize) -> usize {
        let n = input.len().min(limit);
        self.keep(limit - n);
        self.data.extend(&input[input.len() - n..]);
        n
    }

    fn history(&mut self, input: &[i16], limit: usize) -> u64 {
        if limit == 0 || limit > HISTORY {
            self.clear();
            self.limit = 0;
            return 0;
        }
        if self.limit != limit {
            self.clear();
            self.limit = limit;
            self.data.reserve(limit);
        }
        self.end = self.end.saturating_add(input.len() as u64);
        self.push(input, limit);
        self.end
    }

    fn stream(&mut self, input: &[i16], connecting: bool) -> usize {
        // Never shrink the connection backlog in the first "connected" frame.
        let limit = if connecting || self.data.len() > STREAMING {
            CONNECTING
        } else {
            STREAMING
        };
        self.push(input, limit)
    }

    fn recovery_len(&self, captured: u64) -> Option<usize> {
        let n = self.end.checked_sub(captured)?;
        // Compare before narrowing so a stale 64-bit cursor cannot wrap on ARMv7.
        (n <= self.data.len() as u64).then_some(n as usize)
    }

    fn snapshot(&self, dst: &mut Self, detected: u64, ms: i32, recover: bool) -> bool {
        let n = if recover {
            let Some(n) = self.recovery_len(detected) else {
                return false;
            };
            if self.data.is_empty() || n > CONNECTING.saturating_sub(dst.data.len()) {
                return false;
            }
            n
        } else {
            if detected != 0 && (detected > self.end || self.end - detected >= self.limit as u64) {
                return false;
            }
            dst.clear();
            os_wake_preroll_samples(ms, self.end, detected).min(self.data.len())
        };
        dst.data
            .extend(self.data.range(self.data.len() - n..).copied());
        true
    }

    fn collect(&mut self, batch: &Self, limit: usize) {
        let n = batch.data.len().min(limit.saturating_sub(self.data.len()));
        // Use the two contiguous slices directly even after the input wrapped.
        let (a, b) = batch.data.as_slices();
        let first = n.min(a.len());
        self.data.extend(&a[..first]);
        self.data.extend(&b[..n - first]);
    }

    fn record(&mut self, batch: &Self, t: &ChatTick) -> u32 {
        self.collect(batch, RECORDING);
        let now = t.now;
        let elapsed = now.saturating_sub(t.start);
        if t.remote {
            // End can arrive in the same packet as the final audio.
            return if t.end && !t.follow {
                FINISH
            } else if t.end || elapsed > 20000 {
                DISCARD
            } else {
                WAIT
            };
        }
        let mut words = self.chat.unwrap_or(ChatWindow {
            first: -1,
            last: -1,
        });
        if self.chat.is_none()
            && !t.follow
            && self.data.len() >= 7200
            && t.speech > 0
            && now.saturating_sub(t.speech) < 10000
        {
            words = os_chat_voice(words, t.speech.min(now));
        }
        if t.speech >= t.start {
            words = os_chat_voice(words, t.speech.min(now));
        }
        self.chat = Some(words);
        let age = if t.voice >= t.start {
            now.saturating_sub(t.voice).max(0)
        } else {
            -1
        };
        if os_chat_done(
            words,
            now,
            t.start,
            t.silence.clamp(650, 2000),
            t.follow,
            t.wait,
            age,
        ) {
            return if t.follow && words.first < 0 {
                DISCARD
            } else {
                FINISH
            };
        }
        if t.follow && words.first < 0 {
            self.keep(FOLLOW_LEAD);
        }
        WAIT
    }
}

const WAIT: u32 = 0;
const FINISH: u32 = 1;
const DISCARD: u32 = 2;

#[repr(C)]
pub struct ChatTick {
    start: i64,
    now: i64,
    speech: i64,
    voice: i64,
    wait: i32,
    silence: i32,
    follow: bool,
    remote: bool,
    end: bool,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_pcm_new() -> *mut Pcm {
    Box::into_raw(Box::new(Pcm::default()))
}

/// # Safety
/// The caller returns an owned queue exactly once with no outstanding views.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_free(p: *mut Pcm) {
    if !p.is_null() {
        // SAFETY: the owner consumes the original pointer.
        drop(unsafe { Box::from_raw(p) });
    }
}

/// # Safety
/// A non-null handle is an exclusively borrowed live queue.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_clear(p: *mut Pcm) {
    // SAFETY: the owner provides exclusive access.
    if let Some(p) = unsafe { p.as_mut() } {
        p.clear();
    }
}

/// # Safety
/// Non-null handles must stay readable and unchanged during this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_len(p: *const Pcm) -> usize {
    // SAFETY: the caller holds a read borrow.
    unsafe { p.as_ref() }.map_or(0, |p| p.data.len())
}

/// # Safety
/// Exclusive queue. The returned samples are valid up to the next mutation
/// or destruction. Never send this view to another concurrent consumer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_data(p: *mut Pcm) -> *const i16 {
    // SAFETY: caller provides exclusive access for the entire view lifetime.
    unsafe { p.as_mut() }.map_or(std::ptr::null(), |p| p.data.make_contiguous().as_ptr())
}

/// # Safety
/// Source must be readable for n samples, disjoint from the exclusive queue.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_stream(
    p: *mut Pcm,
    input: *const i16,
    n: usize,
    connecting: bool,
) -> usize {
    if input.is_null() || n == 0 || n > isize::MAX as usize / 2 {
        return 0;
    }
    // SAFETY: caller lends non-overlapping data and the checked handle.
    let Some(p) = (unsafe { p.as_mut() }) else {
        return 0;
    };
    p.stream(unsafe { std::slice::from_raw_parts(input, n) }, connecting)
}

/// # Safety
/// Source must be readable for n samples, disjoint from the exclusive queue.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_history(
    p: *mut Pcm,
    input: *const i16,
    n: usize,
    limit: usize,
) -> u64 {
    if input.is_null() || n == 0 || n > isize::MAX as usize / 2 {
        return 0;
    }
    // SAFETY: caller lends the checked slices exclusively for this call.
    let Some(p) = (unsafe { p.as_mut() }) else {
        return 0;
    };
    p.history(unsafe { std::slice::from_raw_parts(input, n) }, limit)
}

/// # Safety
/// Non-null handle must remain readable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_contains(p: *const Pcm, end: u64) -> bool {
    // SAFETY: the caller holds a read borrow.
    unsafe { p.as_ref() }.is_some_and(|p| p.recovery_len(end).is_some())
}

/// # Safety
/// The owner lends a readable history and a distinct exclusive output.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_snapshot(
    p: *const Pcm,
    out: *mut Pcm,
    detected: u64,
    ms: i32,
    recover: bool,
) -> bool {
    if std::ptr::eq(p, out) {
        return false;
    }
    // SAFETY: distinct handles, exclusive destination; no pointer escapes.
    match unsafe { (p.as_ref(), out.as_mut()) } {
        (Some(p), Some(out)) => p.snapshot(out, detected, ms, recover),
        _ => false,
    }
}

/// # Safety
/// Caller holds exclusive access to a valid queue or passes null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_drop_prefix(p: *mut Pcm, n: usize) {
    // SAFETY: the owner provides exclusive access.
    if let Some(p) = unsafe { p.as_mut() } {
        p.keep(p.data.len().saturating_sub(n));
    }
}

/// # Safety
/// Caller holds exclusive access to a valid queue or passes null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_waiting(p: *mut Pcm, allow: bool) {
    // SAFETY: the owner provides exclusive access.
    if let Some(p) = unsafe { p.as_mut() } {
        let n = os_continuation_offset(p.data.len(), allow);
        p.keep(p.data.len().saturating_sub(n));
    }
}

/// # Safety
/// The caller provides disjoint handles, with exclusive access to the
/// recording and immutable access to the detached batch and timing snapshot.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_pcm_record(
    out: *mut Pcm,
    batch: *const Pcm,
    tick: *const ChatTick,
) -> u32 {
    if std::ptr::eq(out, batch) {
        return DISCARD;
    }
    // SAFETY: borrowed for the call, distinct recording and input.
    match unsafe { (out.as_mut(), batch.as_ref(), tick.as_ref()) } {
        (Some(out), Some(batch), Some(tick)) => out.record(batch, tick),
        _ => DISCARD,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn samples(q: &Pcm) -> Vec<i16> {
        q.data.iter().copied().collect()
    }

    #[test]
    fn three_seconds_of_decoder_lag_retain_the_whole_address() {
        let mut history = Pcm::default();
        let mut out = Pcm::default();
        // Half a second of unrelated sound, 1.5 s of address, 3 s of command.
        let limit = 4500 * 16;
        history.history(&vec![1; RATE / 2], limit);
        let detected = history.history(&vec![2; RATE * 3 / 2], limit);
        history.history(&vec![3; RATE * 3], limit);
        assert!(history.snapshot(&mut out, detected, 750, false));
        assert_eq!(out.data.len(), limit);
        assert_eq!(out.data[0], 2);
        assert_eq!(out.data[RATE * 3 / 2], 3);
        assert!(history.snapshot(&mut out, history.end, 750, false));
        assert_eq!(out.data.len(), RATE * 3 / 2);
        assert!(out.data.iter().all(|&x| x == 3));
    }

    #[test]
    fn history_never_rotates_retained_samples_or_reserves_another_block() {
        let mut history = Pcm::default();
        history.history(&[0; 320], HISTORY);
        let capacity = history.data.capacity();
        for j in 1..2201 {
            history.history(&[j; 320], HISTORY);
            assert_eq!(history.data.capacity(), capacity);
            assert!(history.data.len() <= HISTORY);
        }
        let mut voice = Pcm::default();
        assert!(history.snapshot(&mut voice, history.end - 321, 0, true));
        assert_eq!(voice.data.len(), 321);
        assert_eq!(voice.data.front(), Some(&2199));
        assert_eq!(voice.data.back(), Some(&2200));
        history.clear();
        assert!(!history.snapshot(&mut voice, history.end - 1, 0, true));
        assert_eq!(voice.data.len(), 321);
        let prior = history.end;
        assert_eq!(history.history(&[4, 5], 3), prior + 2);
        assert!(history.recovery_len(prior - 1).is_none());
        assert_eq!(history.recovery_len(prior), Some(2));
    }

    #[test]
    fn expired_and_future_cursors_leave_the_destination_intact() {
        let mut q = Pcm {
            end: 1u64 << 36,
            ..Pcm::default()
        };
        q.history(&[1, 2, 3, 4], 3);
        let mut out = Pcm::default();
        out.stream(&[6, 7], true);
        for stamp in [q.end + 1, q.end - (1u64 << 32), q.end - 4] {
            assert!(!q.snapshot(&mut out, stamp, 2000, true));
            assert!(!q.snapshot(&mut out, stamp, 2000, false));
            assert_eq!(samples(&out), [6, 7]);
        }
        assert!(!q.snapshot(&mut out, q.end - 3, 1500, false));
        assert!(q.snapshot(&mut out, q.end - 3, 1500, true));
        assert_eq!(samples(&out), [6, 7, 2, 3, 4]);
    }

    #[test]
    fn backlog_survives_connect_then_stream_is_bounded_again() {
        let mut queue = Pcm::default();
        queue.stream(&vec![1; STREAMING + 1], true);
        queue.stream(&[2; 320], false);
        assert_eq!(queue.data.len(), STREAMING + 321);
        queue.keep(STREAMING);
        queue.stream(&[3; 640], false);
        assert_eq!(queue.data.len(), STREAMING);
        let mut huge = vec![4; CONNECTING + 1];
        huge[0] = 9;
        assert_eq!(queue.stream(&huge, true), CONNECTING);
        assert!(queue.data.iter().all(|&x| x == 4));
    }

    #[test]
    fn first_syllable_is_retained_and_silent_followup_is_discarded() {
        let mut out = Pcm::default();
        let mut batch = Pcm::default();
        let mut tick = ChatTick {
            start: 1000,
            now: 1000,
            speech: 950,
            voice: 950,
            wait: 2000,
            silence: 500,
            follow: true,
            remote: false,
            end: false,
        };
        for j in 1..=90 {
            batch.clear();
            batch.stream(&[j; 320], true);
            tick.now += 20;
            assert_eq!(out.record(&batch, &tick), WAIT);
        }
        assert_eq!(out.data.len(), 8000);
        assert_eq!(out.data.front(), Some(&66));
        tick.speech = tick.now;
        batch.clear();
        batch.stream(&[91; 320], true);
        assert_eq!(out.record(&batch, &tick), WAIT);
        assert_eq!(out.data.len(), 8320);
        assert_eq!(out.data.back(), Some(&91));
        batch.clear();
        tick.now += 649;
        assert_eq!(out.record(&batch, &tick), WAIT);
        tick.now += 1;
        assert_eq!(out.record(&batch, &tick), FINISH);
        out.clear();
        tick.speech = 950;
        assert_eq!(out.record(&batch, &tick), DISCARD);
    }

    #[test]
    fn stale_remote_and_final_data_do_not_share_an_outcome() {
        let mut out = Pcm::default();
        let mut batch = Pcm::default();
        let mut tick = ChatTick {
            start: 1,
            now: 20001,
            speech: 0,
            voice: 0,
            wait: 500,
            silence: 650,
            follow: false,
            remote: true,
            end: false,
        };
        assert_eq!(out.record(&batch, &tick), WAIT);
        tick.now += 1;
        assert_eq!(out.record(&batch, &tick), DISCARD);
        out.clear();
        batch.stream(&[11, 22, 33], true);
        tick.end = true;
        assert_eq!(out.record(&batch, &tick), FINISH);
        assert_eq!(samples(&out), [11, 22, 33]);
    }
}
