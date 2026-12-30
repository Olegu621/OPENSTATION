//! Metrics for one logical Gemini Live session, including setup retries.
//! No request text, keys, audio or resumption handles are retained.

const START: u32 = 1;
const ATTEMPT: u32 = 2;
const READY: u32 = 3;
const EXPIRED: u32 = 4;
const TOOLS: u32 = 5;
const USAGE: u32 = 6;
const TEXT: u32 = 7;
const AUDIO: u32 = 8;
const COMPLETE: u32 = 9;
const INTERRUPT: u32 = 10;

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
pub struct Diagnostics {
    attempts: i64,
    ready_ms: i64,
    first_text_ms: i64,
    first_audio_ms: i64,
    responses: i64,
    calls: i64,
    interruptions: i64,
    expired: i64,
    total_tokens: i64,
    cached_tokens: i64,
    warm: i64,
    pending: i64,
}

const _: () = assert!(size_of::<Diagnostics>() == 12 * size_of::<i64>());

impl Diagnostics {
    fn apply(&mut self, kind: u32, elapsed: i64, a: i64, b: i64) {
        if elapsed < 0 {
            return;
        }
        if kind == START {
            *self = Self {
                ready_ms: -1,
                first_text_ms: -1,
                first_audio_ms: -1,
                ..Self::default()
            };
            return;
        }
        if kind == ATTEMPT {
            self.attempts = self.attempts.saturating_add(1);
            // Do not attribute a rejected warm socket to the new attempt.
            if self.first_audio_ms < 0 && self.first_text_ms < 0 {
                self.ready_ms = -1;
                self.warm = 0;
            }
            self.pending = 0;
            return;
        }
        if self.attempts <= 0 {
            return;
        }
        match kind {
            READY if self.ready_ms < 0 => {
                self.ready_ms = elapsed;
                self.warm = i64::from(a != 0);
            }
            EXPIRED => self.expired = self.expired.saturating_add(1),
            TOOLS => self.calls = self.calls.saturating_add(a.max(0)),
            USAGE => {
                self.total_tokens = a.max(0);
                self.cached_tokens = b.max(0);
            }
            TEXT | AUDIO => {
                let time = if kind == TEXT {
                    &mut self.first_text_ms
                } else {
                    &mut self.first_audio_ms
                };
                if *time < 0 {
                    *time = elapsed;
                }
                self.pending = 1;
            }
            COMPLETE | INTERRUPT if self.pending != 0 => {
                // A tool call, an empty turn or a duplicate turnComplete is not
                // a spoken/text answer. An interrupted reply is counted apart.
                let count = if kind == COMPLETE {
                    &mut self.responses
                } else {
                    &mut self.interruptions
                };
                *count = count.saturating_add(1);
                self.pending = 0;
            }
            _ => {}
        }
    }
}

/// # Safety
/// Caller provides a single exclusively borrowed, initialized diagnostics record.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gemini_progress(
    metrics: *mut Diagnostics,
    kind: u32,
    elapsed_ms: i64,
    first: i64,
    second: i64,
) -> u8 {
    if metrics.is_null() || !metrics.is_aligned() {
        return 0;
    }
    // SAFETY: the C++ session thread owns the record for this call.
    let metrics = unsafe { &mut *metrics };
    let before = *metrics;
    metrics.apply(kind, elapsed_ms, first, second);
    u8::from(before != *metrics)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn session() -> Diagnostics {
        let mut d = Diagnostics::default();
        d.apply(START, 0, 0, 0);
        d.apply(ATTEMPT, 0, 0, 0);
        d
    }
    #[test]
    fn warm_retry_is_not_a_warm_hit() {
        let mut d = session();
        d.apply(READY, 5, 1, 0);
        d.apply(EXPIRED, 17, 0, 0);
        d.apply(ATTEMPT, 20, 0, 0);
        assert_eq!((d.ready_ms, d.warm), (-1, 0));
        d.apply(READY, 440, 0, 0);
        d.apply(READY, 450, 1, 0);
        assert_eq!((d.attempts, d.expired, d.ready_ms, d.warm), (2, 1, 440, 0));
    }
    #[test]
    fn metadata_chunks_and_completions_are_distinct() {
        let mut d = session();
        d.apply(TOOLS, 1, 2, 0);
        d.apply(COMPLETE, 2, 0, 0);
        assert_eq!((d.calls, d.responses), (2, 0));
        for kind in [
            TEXT, TEXT, AUDIO, AUDIO, COMPLETE, COMPLETE, AUDIO, INTERRUPT, INTERRUPT, COMPLETE,
            TEXT, COMPLETE,
        ] {
            d.apply(kind, 25, 0, 0);
        }
        assert_eq!((d.responses, d.interruptions), (2, 1));
        assert_eq!((d.first_text_ms, d.first_audio_ms), (25, 25));
    }
    #[test]
    fn new_session_and_zero_usage_do_not_reuse_old_counters() {
        let mut d = session();
        d.apply(USAGE, 1, 91, 23);
        d.apply(USAGE, 1, 15, 0);
        assert_eq!((d.total_tokens, d.cached_tokens), (15, 0));
        d.apply(START, 1, 0, 0);
        assert_eq!((d.total_tokens, d.attempts, d.first_audio_ms), (0, 0, -1));
        let before = d;
        d.apply(AUDIO, 10, 0, 0);
        d.apply(ATTEMPT, -1, 0, 0);
        assert_eq!(before, d);
    }
}
