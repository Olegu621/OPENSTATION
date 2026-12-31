//! Sequential prefetch and MediaPlayer can finish in either order. Both post
//! to the Android main looper. No blocking get, timer per part or waiter thread.
use super::{Event, Packet, Playback};

#[derive(Default)]
pub(super) struct Queue {
    loaded: i32,
    playing: bool,
    fetch_failed: bool,
}

#[derive(Clone, Copy)]
pub(super) enum Notice {
    Loaded(bool),
    Played(bool),
}

#[derive(Debug, PartialEq, Eq)]
pub(super) enum Next {
    Play(i32),
    Wait,
    Finish,
    Fallback,
    Abort,
}

impl Next {
    // All non-negative numbers are file indices, starting at zero.
    pub(super) fn android(self) -> i32 {
        match self {
            Self::Play(index) => index,
            Self::Wait => -1,
            Self::Finish => -2,
            Self::Fallback => -3,
            Self::Abort => -4,
        }
    }
}

impl Playback {
    pub(super) fn media(&mut self, id: i64, index: i32, event: Notice) -> (Next, Option<Packet>) {
        use Next::*;
        if id <= 0
            || self.id != id
            || !self.online
            || self.incomplete
            || index < 0
            || index >= self.count
            || self.completed == self.count
        {
            return (Wait, None);
        }
        let mut progress = None;
        match event {
            Notice::Loaded(ok) => {
                if self.queue.fetch_failed || index < self.queue.loaded {
                    return (Wait, None);
                }
                // A failed download never skips a word. Finish any contiguous
                // audio already queued, then stop at the missing part.
                if ok && index == self.queue.loaded {
                    self.queue.loaded += 1;
                } else {
                    self.queue.fetch_failed = true;
                }
            }
            Notice::Played(ok) => {
                if !self.queue.playing || index != self.completed {
                    return (Wait, None);
                }
                self.queue.playing = false;
                if !ok {
                    return self.interrupted();
                }
                progress = self.event(id, Event::Piece(index, self.count));
            }
        }
        let action = if self.queue.playing {
            Wait
        } else if self.completed == self.count {
            Finish
        } else if self.completed < self.queue.loaded {
            self.queue.playing = true;
            Play(self.completed)
        } else if self.queue.fetch_failed {
            return self.interrupted();
        } else {
            Wait
        };
        (action, progress)
    }

    fn interrupted(&mut self) -> (Next, Option<Packet>) {
        self.incomplete = true;
        let action = if self.completed == 0 {
            Next::Fallback
        } else {
            Next::Abort
        };
        (action, None)
    }
}

#[cfg(test)]
mod tests {
    use super::{Next::*, Notice::*, *};
    use crate::speech::Packet::{End, Part};

    fn session(n: i32) -> Playback {
        let mut s = Playback::default();
        s.event(5, Event::Start);
        s.event(5, Event::Online(n, true));
        s
    }

    #[test]
    fn both_prefetch_orders_play_every_file_once_without_a_waiting_worker() {
        for mask in 0..(1 << 11) {
            let mut s = session(12);
            assert_eq!(s.media(5, 0, Loaded(true)), (Play(0), None));
            for i in 0..11 {
                let ack = Some(Part(5, i + 1));
                if mask & (1 << i) != 0 {
                    assert_eq!(s.media(5, i + 1, Loaded(true)), (Wait, None));
                    assert_eq!(s.media(5, i, Played(true)), (Play(i + 1), ack));
                } else {
                    assert_eq!(s.media(5, i, Played(true)), (Wait, ack));
                    assert_eq!(s.media(5, i + 1, Loaded(true)), (Play(i + 1), None));
                }
            }
            assert_eq!(s.media(5, 11, Played(true)), (Finish, None));
            assert_eq!(s.event(5, Event::Finish(2)), Some(End(5, true)));
        }
    }

    #[test]
    fn no_jump_after_a_hole_or_a_failed_player_and_no_false_heard_receipt() {
        for bad in 0..5 {
            for event in [Loaded(false), Played(false)] {
                let mut s = session(5);
                let mut next = Wait;
                for i in 0..5 {
                    next = s
                        .media(
                            5,
                            i,
                            if i == bad && matches!(event, Loaded(_)) {
                                event
                            } else {
                                Loaded(true)
                            },
                        )
                        .0;
                    if matches!(next, Fallback) {
                        break;
                    }
                }
                for i in 0..=bad {
                    if matches!(next, Abort | Fallback) {
                        break;
                    }
                    next = s.media(5, i, if i == bad { event } else { Played(true) }).0;
                }
                assert_eq!(next, if bad == 0 { Fallback } else { Abort });
                assert_eq!(s.media(5, bad, Loaded(true)), (Wait, None));
                assert_eq!(s.media(5, bad, Played(true)), (Wait, None));
                assert_eq!(s.event(5, Event::Finish(2)), Some(End(5, false)));
            }
        }
    }

    #[test]
    fn duplicate_stale_and_unprepared_callbacks_do_not_restart_the_player() {
        let mut s = session(2);
        assert_eq!(s.media(5, 0, Played(true)), (Wait, None));
        assert_eq!(s.media(5, 0, Loaded(true)), (Play(0), None));
        assert_eq!(s.media(5, 0, Loaded(true)), (Wait, None));
        assert_eq!(s.media(5, 1, Loaded(true)), (Wait, None));
        assert_eq!(s.media(5, 0, Played(true)), (Play(1), Some(Part(5, 1))));
        assert_eq!(s.media(5, 0, Played(false)), (Wait, None));
        s.event(9, Event::Start);
        s.event(9, Event::Online(1, true));
        assert_eq!(s.media(5, 1, Played(true)), (Wait, None));
        assert_eq!(s.media(5, 0, Loaded(true)), (Wait, None));
        assert_eq!(s.media(9, 0, Loaded(true)), (Play(0), None));
        assert_eq!(s.media(9, 0, Played(true)), (Finish, None));
        assert_eq!(s.media(9, 0, Played(true)), (Wait, None));
        assert_eq!(s.event(9, Event::Finish(2)), Some(End(9, true)));
    }

    #[test]
    fn action_codes_do_not_overlap_file_numbers() {
        assert_eq!(
            [Wait, Finish, Fallback, Abort, Play(0), Play(11)].map(Next::android),
            [-1, -2, -3, -4, 0, 11]
        );
    }
}
