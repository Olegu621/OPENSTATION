//! First cloud command (#94/#95). The recorded samples and the silence
//! detector have separate start times. Never trim speech that overlaps the cue.
use super::{ChatTick, ChatWindow, DISCARD, FINISH, Pcm, RATE, WAIT, os_chat_done, os_chat_voice};

const TAIL_MS: i64 = 140;
const LEGACY_CUE_MS: i64 = 220;
const PENDING_LIMIT_MS: i64 = 3000;
const CAP: usize = RATE * 42;

/// Shared by one session worker only. Zero-initialized once per initial command.
/// A second call to capture reuses the cutoff but never plays another cue.
#[repr(C)]
#[derive(Default)]
pub struct WakeWindow {
    ticket: u64,
    cue_start: i64,
    anchor: i64,
    ignore_through: i64,
    cutoff: i64,
    retry: bool,
}

impl WakeWindow {
    fn ready(&mut self, t: &ChatTick, heard: i64) -> bool {
        if self.anchor > 0 {
            return true;
        }
        let start = t.start.max(1);
        if self.retry {
            self.anchor = start;
            self.ignore_through = self.cutoff;
        } else if self.cue_start == 0 {
            self.anchor = start;
            self.ignore_through = start;
        } else {
            // An untagged/failed cue has no positive presentation timestamp.
            // A stuck driver cannot keep a microphone session open forever.
            let elapsed = t.now.saturating_sub(self.cue_start);
            if heard >= self.cue_start && heard <= t.now {
                self.anchor = heard;
            } else if elapsed >= PENDING_LIMIT_MS || (heard < 0 && elapsed >= LEGACY_CUE_MS) {
                self.anchor = t.now;
            } else {
                return false;
            }
            self.ignore_through = self.anchor.saturating_add(TAIL_MS);
        }
        true
    }

    fn step(&mut self, recording: &mut Pcm, batch: &Pcm, t: &ChatTick, heard: i64) -> u32 {
        // A cloud retry is not a follow-up. In particular it must not discard
        // a short sentence captured while STT was processing the address.
        if t.remote || t.follow || t.now < t.start {
            return DISCARD;
        }
        if recording.data.len().saturating_add(batch.data.len()) > CAP {
            return DISCARD; // never act on a truncated command
        }
        recording.collect(batch, CAP);
        if !self.ready(t, heard) {
            return WAIT;
        }
        let mut words = recording.chat.unwrap_or(ChatWindow {
            first: -1,
            last: -1,
        });
        if t.speech > self.ignore_through && t.speech <= t.now {
            words = os_chat_voice(words, t.speech);
        }
        recording.chat = Some(words);
        if !os_chat_done(
            words,
            t.now,
            self.anchor,
            t.silence.clamp(650, 2000),
            false,
            0,
            -1,
        ) {
            return WAIT;
        }
        if self.retry && words.first < 0 {
            return DISCARD;
        }
        // This is the time of the last detached batch, before the request.
        // On retry, speech that arrived during STT is already in the new batch.
        self.cutoff = t.now;
        FINISH
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_retry(window: &mut WakeWindow) {
    window.anchor = 0;
    window.retry = true;
    window.ticket = 0;
    window.cue_start = 0;
}

#[unsafe(no_mangle)]
pub extern "C" fn os_pcm_wake_record(
    window: &mut WakeWindow,
    recording: &mut Pcm,
    batch: &Pcm,
    t: &ChatTick,
    heard: i64,
) -> u32 {
    window.step(recording, batch, t, heard)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn tick(now: i64, speech: i64) -> ChatTick {
        ChatTick {
            start: 1000,
            now,
            speech,
            voice: speech,
            wait: 50,
            silence: 700,
            follow: false,
            remote: false,
            end: false,
        }
    }
    fn cue() -> WakeWindow {
        WakeWindow {
            ticket: 3,
            cue_start: 984,
            ..Default::default()
        }
    }
    fn block(n: usize, sample: i16) -> Pcm {
        let mut p = Pcm::default();
        p.data.resize(n, sample);
        p
    }
    #[test]
    fn pre_roll_does_not_finish_the_command_during_the_cue() {
        let mut w = cue();
        let mut p = Pcm::default();
        let mut old = Pcm::default();
        let pre = block(12000, 17);
        let empty = Pcm::default();
        // Reproduces 2.0.50 on the ordinary path. Only the addressed cloud
        // path changes its clock. An ordinary manual utterance still completes.
        assert_eq!(old.record(&pre, &tick(1001, 975)), WAIT);
        assert_eq!(old.record(&empty, &tick(1701, 975)), FINISH);
        assert_eq!(w.step(&mut p, &pre, &tick(1001, 975), 0), WAIT);
        assert_eq!(w.step(&mut p, &block(1600, 37), &tick(1701, 1600), 0), WAIT);
        assert_eq!(w.step(&mut p, &empty, &tick(1900, 1850), 1800), WAIT);
        assert_eq!(w.step(&mut p, &empty, &tick(5299, 1940), 1800), WAIT);
        assert_eq!(w.step(&mut p, &empty, &tick(5300, 1940), 1800), FINISH);
        assert_eq!(p.data.len(), 13600);
        assert_eq!(p.data[12000], 37);
        assert_eq!(p.data[0], 17);
    }
    #[test]
    fn short_command_can_start_on_the_last_millisecond() {
        let (mut w, mut p) = (cue(), Pcm::default());
        let empty = Pcm::default();
        assert_eq!(w.step(&mut p, &empty, &tick(1600, 995), 1500), WAIT);
        assert_eq!(w.step(&mut p, &block(10, 9), &tick(4999, 4999), 1500), WAIT);
        assert_eq!(w.step(&mut p, &empty, &tick(5698, 4999), 1500), WAIT);
        assert_eq!(w.step(&mut p, &empty, &tick(5699, 4999), 1500), FINISH);
    }
    #[test]
    fn speech_during_stt_keeps_its_prefix_but_does_not_replay_the_name() {
        let mut w = WakeWindow::default();
        let mut first = Pcm::default();
        assert_eq!(
            w.step(&mut first, &block(16000, 1), &tick(4500, 999), 0),
            FINISH
        );
        os_wake_retry(&mut w);
        let mut next = Pcm::default();
        let retry = |now| ChatTick {
            start: 10200,
            ..tick(now, 5500)
        };
        let mut queued = block(8, 42);
        queued.stream(&vec![5; 16_000 * 6], true);
        assert_eq!(w.step(&mut next, &queued, &retry(10200), 0), WAIT);
        assert_eq!(w.step(&mut next, &Pcm::default(), &retry(10850), 0), FINISH);
        assert_eq!(next.data[0], 42);
        assert_eq!(next.data.len(), 96008);
        assert!(!next.data.contains(&1));
    }
    #[test]
    fn retry_silence_never_reaches_stt() {
        let mut w = WakeWindow {
            cutoff: 4500,
            ..Default::default()
        };
        os_wake_retry(&mut w);
        let mut next = Pcm::default();
        let retry = |now| ChatTick {
            start: 5400,
            ..tick(now, 4500)
        };
        assert_eq!(w.step(&mut next, &block(100, 0), &retry(8899), 0), WAIT);
        assert_eq!(w.step(&mut next, &Pcm::default(), &retry(8900), 0), DISCARD);
    }
    #[test]
    fn wait_is_bounded_even_if_output_does_not_answer() {
        for (report, limit) in [(0, 3984), (-1, 1204)] {
            let (mut w, mut p) = (cue(), Pcm::default());
            assert_eq!(
                w.step(&mut p, &Pcm::default(), &tick(limit - 1, 900), report),
                WAIT
            );
            assert_eq!(w.anchor, 0);
            assert_eq!(
                w.step(&mut p, &Pcm::default(), &tick(limit, 900), report),
                WAIT
            );
            assert_eq!(w.anchor, limit);
            assert_eq!(
                w.step(&mut p, &Pcm::default(), &tick(limit + 3500, 900), report),
                FINISH
            );
        }
    }
}
