//! All deadlines use monotonic milliseconds. The continuation preference
//! controls admission after playback drains, never the first command.
const FIRST_WAIT: i32 = 8;
const ANSWER_LIMIT: i64 = 8000;
pub(crate) const MAX_SPEECH: i64 = 30000;

#[unsafe(no_mangle)]
pub extern "C" fn os_continuation_offset(len: usize, allow: bool) -> usize {
    if allow {
        len.saturating_sub(220 * 16)
    } else {
        len
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_listen_wait(follow: i32, after: bool) -> i32 {
    if after {
        follow.clamp(0, 30)
    } else {
        FIRST_WAIT
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_refresh_window(after: bool, manual: bool, accepting: bool) -> bool {
    !after || (!manual && accepting)
}

/// 0 = microphone, 1 = queued text, 2 = finish.
#[unsafe(no_mangle)]
pub extern "C" fn os_after_playback(text_only: bool, queue: bool, finish: bool, follow: i32) -> u8 {
    if text_only && queue && !finish {
        1
    } else if finish || text_only || follow <= 0 {
        2
    } else {
        0
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_stream_pause(ms: i32, gemini: bool, server: bool) -> i32 {
    if gemini {
        // Leave the client enough time to send its end marker before the
        // server starts to speak. A late marker interrupts the new reply.
        ms.clamp(600, 2650) + if server { 350 } else { 0 }
    } else {
        ms.clamp(1100, 2000) - 500
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_stream_end(
    sent: bool,
    listening: bool,
    playback: bool,
    activity: i64,
    closed: i64,
    model: i64,
    now: i64,
    vad: i32,
    gemini: bool,
) -> bool {
    sent && listening
        && !playback
        && activity > closed.max(model)
        && now.saturating_sub(activity) >= i64::from(os_stream_pause(vad, gemini, false))
}

#[unsafe(no_mangle)]
pub extern "C" fn os_awaiting_answer(closed: i64, model: i64, now: i64) -> bool {
    closed > 0 && model < closed && now >= closed && now - closed <= ANSWER_LIMIT
}

#[unsafe(no_mangle)]
pub extern "C" fn os_finishing_input(
    manual: bool,
    speaking: bool,
    pending: bool,
    run: i32,
    activity: i64,
    closed: i64,
    model: i64,
    now: i64,
    vad: i32,
    elapsed: i64,
    wait: i32,
) -> bool {
    if speaking || activity <= 0 || activity <= closed.max(model) || now < activity {
        return false;
    }
    let age = now - activity;
    if manual && !pending {
        // Permit one short onset near the cutoff, never a sequence of
        // noise bursts that keep extending the original deadline.
        run > 0 && age < 100 && elapsed < i64::from(wait) * 1000 + 240
    } else {
        age <= i64::from(os_stream_pause(vad, !manual, false)) + 110
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_manual_expired(
    idle: i64,
    elapsed: i64,
    follow: i32,
    after: bool,
    pending: bool,
    finishing: bool,
) -> bool {
    let wait = i64::from(os_listen_wait(follow, after)) * 1000;
    wait == 0
        || elapsed >= 30000.max(wait + 10000)
        || (!finishing && (idle >= wait || (!pending && elapsed >= wait)))
}

#[unsafe(no_mangle)]
pub extern "C" fn os_listen_expired(
    idle: i64,
    unconfirmed: i64,
    follow: i32,
    after: bool,
    speaking: bool,
    since_voice: i64,
    grace: i64,
    finishing: bool,
) -> bool {
    let wait = i64::from(os_listen_wait(follow, after));
    if wait == 0 {
        return true;
    }
    // Noise can reset the energy clock, but cannot move the absolute
    // deadline. Only a recognized word starts a new interval.
    let cap = match (after, wait, speaking) {
        (false, _, false) => (wait * 2).max(12),
        (false, _, true) => (wait * 2).max(20),
        (true, 1, false) => 2,
        (true, 1, true) => 4,
        (true, _, true) => wait + 4,
        (true, _, false) => (wait + 2).max(5),
    };
    let grant = if (0..=1500).contains(&since_voice) {
        match (after, wait) {
            (true, 1) => 0,
            (true, 2) => grace.clamp(0, 500),
            _ => grace.clamp(0, 2000),
        }
    } else {
        0
    };
    unconfirmed >= cap * 1000 || (!finishing && idle >= wait * 1000 + grant)
}

/// Snapshot of the worker's clocks and atomics. One call per tick. No
/// locks, allocations or pointers into the capture/playback threads.
#[repr(C)]
#[derive(Default, Copy, Clone)]
pub struct ListenTick {
    now: i64,
    idle: i64,
    elapsed: i64,
    speech: i64,
    voice: i64,
    turn_closed: i64,
    audio_end: i64,
    model: i64,
    run: i32,
    vad: i32,
    follow: i32,
    manual: bool,
    playing: bool,
    pending: bool,
    after: bool,
    waiting: bool,
}

impl ListenTick {
    fn expired(self) -> bool {
        let awaiting = os_awaiting_answer(self.turn_closed, self.model, self.now);
        if !self.manual && self.waiting && awaiting {
            return false;
        }
        let finishing = os_finishing_input(
            self.manual,
            self.playing,
            self.pending,
            self.run,
            self.voice,
            self.audio_end,
            self.model,
            self.now,
            self.vad,
            self.elapsed,
            os_listen_wait(self.follow, self.after),
        );
        if self.manual {
            return os_manual_expired(
                self.idle,
                self.elapsed,
                self.follow,
                self.after,
                self.pending,
                finishing,
            );
        }
        let recent = self.speech.max(self.voice);
        let age = if !self.playing && recent > 0 && self.now >= recent {
            self.now - recent
        } else {
            -1
        };
        let speaking = !self.playing && (awaiting || (0..=4500).contains(&age));
        os_listen_expired(
            self.idle,
            self.elapsed,
            self.follow,
            self.after,
            speaking,
            age,
            1500,
            finishing,
        )
    }
}

/// # Safety
/// tick must point to an initialized snapshot for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_tick_expired(tick: *const ListenTick) -> bool {
    // SAFETY: immutable borrowed snapshot as specified above.
    unsafe { tick.as_ref() }.is_none_or(|t| t.expired())
}

#[unsafe(no_mangle)]
pub extern "C" fn os_speech_window(
    elapsed: i64,
    since_voice: i64,
    pending: bool,
    base: i64,
    max: i64,
    grace: i64,
) -> bool {
    elapsed >= max || (elapsed >= base && !pending && (since_voice < 0 || since_voice >= grace))
}

#[repr(C)]
#[derive(Copy, Clone)]
pub struct ChatWindow {
    pub(crate) first: i64,
    pub(crate) last: i64,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_chat_voice(mut w: ChatWindow, at: i64) -> ChatWindow {
    if at >= 0 {
        if w.first < 0 {
            w.first = at;
        }
        w.last = w.last.max(at);
    }
    w
}

#[unsafe(no_mangle)]
pub extern "C" fn os_chat_done(
    w: ChatWindow,
    now: i64,
    start: i64,
    silence: i32,
    after: bool,
    wait: i32,
    since_voice: i64,
) -> bool {
    let elapsed = now.saturating_sub(start);
    if w.first >= 0 {
        (now.saturating_sub(w.last) >= i64::from(silence) && elapsed >= 650)
            || now.saturating_sub(w.first) >= MAX_SPEECH
    } else if after {
        elapsed >= i64::from(wait.clamp(0, 30000))
    } else {
        os_speech_window(elapsed, since_voice, false, 3500, 5500, 1200)
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_preroll_ms(ms: i32) -> i32 {
    // Same upper bound as the config loader. The stored buffer includes
    // a separate lag reserve. Never increase a fast or untimestamped request.
    ms.clamp(1500, 2000)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_preroll_samples(ms: i32, captured: u64, detected: u64) -> usize {
    let lag = if detected == 0 {
        0
    } else {
        captured.saturating_sub(detected).min(3000 * 16)
    };
    os_wake_preroll_ms(ms) as usize * 16 + lag as usize
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn answer_and_command_have_separate_clocks() {
        for follow in -1..=31 {
            for manual in [true, false] {
                let mut t = ListenTick {
                    now: 41001,
                    idle: 7999,
                    elapsed: 7999,
                    manual,
                    follow,
                    ..ListenTick::default()
                };
                assert!(!t.expired());
                t.idle = 8000;
                assert!(t.expired());
                t.after = true;
                t.idle = i64::from(follow.clamp(0, 30)) * 1000;
                t.elapsed = t.idle;
                assert!(t.expired());
                if follow > 0 {
                    t.idle -= 1;
                    t.elapsed -= 1;
                    assert!(!t.expired());
                }
            }
        }
        let t = ListenTick {
            now: 9000,
            turn_closed: 1000,
            waiting: true,
            after: true,
            follow: 1,
            elapsed: 8000,
            idle: 8000,
            ..ListenTick::default()
        };
        assert!(!t.expired());
        assert!(ListenTick { now: 9001, ..t }.expired());
        assert!(ListenTick { model: 1000, ..t }.expired());
    }

    #[test]
    fn noise_cannot_extend_follow_up_forever() {
        for follow in 1..=30 {
            for manual in [true, false] {
                let mut t = ListenTick {
                    manual,
                    now: 65000,
                    voice: 64990,
                    vad: 1800,
                    run: 2,
                    pending: true,
                    follow,
                    after: true,
                    elapsed: i64::from(follow) * 1000,
                    ..ListenTick::default()
                };
                assert!(!t.expired());
                t.elapsed = 40000;
                assert!(t.expired());
            }
        }
    }

    #[test]
    fn voice_at_the_deadline_and_overflow() {
        let mut w = ChatWindow {
            first: -1,
            last: -1,
        };
        assert!(!os_chat_done(w, 29999, 0, 800, true, 30000, -1));
        w = os_chat_voice(w, 29999);
        w = os_chat_voice(w, 59998);
        assert!(!os_chat_done(w, 59998, 0, 800, true, 30000, 0));
        assert!(os_chat_done(w, 59999, 0, 800, true, 30000, 1));
        assert!(os_chat_done(w, i64::MAX, i64::MIN, 800, true, 30000, 1));
        assert!(!os_stream_end(
            true,
            true,
            false,
            i64::MAX,
            0,
            0,
            i64::MIN,
            1000,
            true
        ));
        assert_eq!(os_wake_preroll_samples(i32::MAX, u64::MAX, 1), 80000);
        assert_eq!(os_wake_preroll_samples(750, 64000, 64000), 24000);
        assert_eq!(os_wake_preroll_samples(750, 64000, 16000), 72000);
        assert_eq!(os_wake_preroll_samples(i32::MIN, 64, 100), 24000);
        assert_eq!(os_wake_preroll_samples(1800, 64000, 0), 28800);
        assert!(!os_awaiting_answer(2000, 0, 1999));
    }
}
