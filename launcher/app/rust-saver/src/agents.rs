//! Ordered action windows. No pointers to JVM data, transcripts or command arguments.
//! Android keeps the presentation objects in fixed slots. Mutations name the slots
//! to promote before the adapter recycles a removed action.
pub const ART: u32 = 1;
pub const WRAPPER: u32 = 2;
pub const FAILED: u32 = 4;
const SLOTS: usize = 16;
const RECENT: usize = 48;
const SAME: i32 = -2;
const EMPTY: i32 = -1;
const LAST: i32 = SLOTS as i32;
const FINISHED: i32 = LAST + 1;
const BAD: i32 = -3;

pub fn expiry(start: i64, end: i64, pending: i64, flags: u32) -> i64 {
    if end == 0 {
        return start.saturating_add(pending.clamp(1, 120_000));
    }
    let (run, hold) = if flags & FAILED != 0 {
        (2600, 2700)
    } else if flags & ART != 0 {
        (8000, 4200)
    } else {
        (2250, 1450)
    };
    start.saturating_add(run).max(end.saturating_add(hold))
}

#[derive(Copy, Clone, Default)]
#[repr(C)]
struct Event {
    id: i64,
    start: i64,
    until: i64,
    flags: u32,
    slot: i32,
}
impl Event {
    fn active(&self, now: i64) -> bool {
        self.slot >= 0 && now < self.until
    }
}

#[repr(C)]
pub struct Ledger {
    // The first 16 bytes are the adapter's public snapshot.
    began: i64,
    previous: i32,
    current: i32,
    pending: [Event; SLOTS],
    last: Event,
    recent: [i64; RECENT],
    count: u32,
    used: u32,
    cursor: u32,
    reserved: u32,
}

const _: () = assert!(core::mem::size_of::<Ledger>() == 960);

impl Ledger {
    pub fn new() -> Self {
        Self {
            began: 0,
            previous: EMPTY,
            current: EMPTY,
            pending: [Event::default(); SLOTS],
            last: Event {
                slot: EMPTY,
                ..Event::default()
            },
            recent: [0; RECENT],
            count: 0,
            used: 0,
            cursor: 0,
            reserved: 0,
        }
    }

    fn items(&self) -> &[Event] {
        &self.pending[..self.count as usize]
    }

    fn visible(&self, now: i64) -> Option<Event> {
        if self.last.active(now) {
            return Some(Event {
                slot: LAST,
                ..self.last
            });
        }
        self.items().iter().rev().find(|e| e.active(now)).copied()
    }

    fn remember(&mut self, id: i64) {
        self.recent[self.cursor as usize] = id;
        self.cursor = (self.cursor + 1) % RECENT as u32;
        self.used = (self.used + 1).min(RECENT as u32);
    }

    fn remove(&mut self, index: usize) -> Event {
        let event = self.pending[index];
        self.pending
            .copy_within(index + 1..self.count as usize, index);
        self.count -= 1;
        self.remember(event.id);
        event
    }

    fn begin(&mut self, id: i64, now: i64, pending: i64, flags: u32) -> i32 {
        if self.recent[..self.used as usize].contains(&id)
            || self.items().iter().any(|e| e.id == id)
        {
            return EMPTY;
        }
        self.previous = match self.visible(now) {
            None => {
                self.began = now;
                EMPTY
            }
            Some(e) if e.flags & WRAPPER != 0 => SAME,
            Some(e) => e.slot,
        };
        let slot = if self.count as usize == SLOTS {
            // Eviction also closes this id. A delayed duplicate must not
            // bring an old tool back on top of the current one.
            self.remove(0).slot
        } else {
            let in_use = self
                .items()
                .iter()
                .fold(0u32, |mask, e| mask | (1u32 << e.slot));
            (!in_use).trailing_zeros() as i32
        };
        let event = Event {
            id,
            start: now,
            until: expiry(now, 0, pending, flags),
            flags,
            slot,
        };
        self.pending[self.count as usize] = event;
        self.count += 1;
        self.last = event;
        self.current = slot;
        slot
    }

    fn finish(&mut self, id: i64, now: i64, flags: u32, cancel: bool) -> i32 {
        let Some(index) = self.items().iter().position(|e| e.id == id) else {
            return EMPTY;
        };
        let event = self.remove(index);
        self.current = SAME;
        if cancel {
            if self.last.slot >= 0 && self.last.id == id {
                self.last = self.items().last().copied().unwrap_or(Event {
                    slot: EMPTY,
                    ..Event::default()
                });
                self.current = self.last.slot;
            }
        } else if event.active(now) {
            let quiet = !self.items().iter().any(|e| e.active(now));
            let resume = self.last.slot >= 0 && !self.last.active(now) && quiet;
            // Do not cover a failed child with the wrapper's success.
            let surface_error = quiet && flags & FAILED != 0 && self.last.flags & FAILED == 0;
            if resume || self.last.id == id || surface_error {
                let outcome = (event.flags & !FAILED) | (flags & FAILED);
                self.last = Event {
                    flags: outcome,
                    until: expiry(event.start, now, 0, outcome),
                    ..event
                };
                self.current = FINISHED;
            }
        }
        event.slot
    }

    pub fn apply(&mut self, op: i32, id: i64, now: i64, pending: i64, flags: u32) -> i32 {
        if op == 0 {
            *self = Self::new();
            return 0;
        }
        if self.count as usize > SLOTS
            || self.used as usize > RECENT
            || self.cursor as usize >= RECENT
        {
            return BAD;
        }
        match op {
            1 => self.begin(id, now, pending, flags),
            2 | 3 => self.finish(id, now, flags, op == 3),
            4 => self.visible(now).map_or(EMPTY, |e| e.slot),
            5 => i32::from(self.items().iter().any(|e| e.id != id && e.active(now))),
            _ => BAD,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn header_offsets_and_invalid_commands() {
        assert_eq!(core::mem::offset_of!(Ledger, previous), 8);
        assert_eq!(core::mem::offset_of!(Ledger, current), 12);
        let mut queue = Ledger::new();
        assert_eq!(queue.apply(-1, 0, 0, 0, 0), BAD);
        queue.cursor = 48;
        assert_eq!(queue.apply(1, 0, 0, 0, 0), BAD);
        assert_eq!(queue.apply(0, 0, 0, 0, 0), 0);
        assert_eq!(queue.apply(4, 0, 0, 0, 0), EMPTY);
    }
    #[test]
    fn durations_do_not_wrap() {
        assert_eq!(expiry(100, 0, -1, 0), 101);
        assert_eq!(expiry(100, 0, i64::MAX, 0), 120100);
        assert_eq!(expiry(100, 200, 0, ART), 8100);
        assert_eq!(expiry(100, 200, 0, FAILED | ART), 2900);
        assert_eq!(expiry(i64::MAX - 1, i64::MAX, 100, 0), i64::MAX);
    }
    #[test]
    fn nested_and_cancelled_events_use_their_own_slots() {
        let mut l = Ledger::new();
        assert_eq!(l.apply(1, -13, 100, 30000, WRAPPER), 0);
        assert_eq!(l.apply(1, 0, 500, 30000, 0), 1);
        assert_eq!(l.previous, SAME);
        assert_eq!(l.apply(5, 0, 550, 0, 0), 1);
        assert_eq!(l.apply(3, 0, 0, 0, 0), 1);
        assert_eq!(l.current, 0);
        assert_eq!(l.apply(2, 0, 600, 0, FAILED), EMPTY);
        assert_eq!(l.apply(1, 1, 700, 30000, 0), 1);
        assert_eq!(l.apply(2, 1, 900, 0, FAILED), 1);
        assert_eq!(l.current, FINISHED);
        assert_eq!(l.apply(2, -13, 1000, 0, 0), 0);
        assert_eq!(l.current, SAME);
        assert_eq!(l.apply(4, 0, 3599, 0, 0), LAST);
        assert_eq!(l.apply(4, 0, 3600, 0, 0), EMPTY);
    }
    #[test]
    fn evicted_action_cannot_reappear_on_retransmission() {
        let mut l = Ledger::new();
        for i in 0..10000 {
            let slot = l.apply(1, i, i + 1, 30000, 0);
            assert_eq!(slot, (i % 16) as i32);
            if i >= 16 {
                assert_eq!(l.apply(1, i - 16, i + 2, 30000, 0), EMPTY);
            }
        }
        assert_eq!(l.count, 16);
        assert_eq!(l.used, 48);
        assert_eq!(l.last.id, 9999);
    }
}
