//! Independent level memories for Max. The daemon owns the state and calls
//! us under vol_apply_mu. No file writes in mixer reconciliation, timer ticks,
//! ramp steps, or Android's 15-second background acknowledgement.
use std::ffi::{CStr, c_char};
use std::io::Read;

mod save;

const UNKNOWN: i32 = -1;
const SPEAKER: usize = 0;
const HDMI: usize = 1;
const JACK: usize = 2;
const BOTH: usize = 3;

fn route(s: &[u8]) -> Option<usize> {
    match s {
        b"speakers" => Some(SPEAKER),
        b"hdmi" => Some(HDMI),
        b"headphones" => Some(JACK),
        b"both" => Some(BOTH),
        _ => None,
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Memory {
    levels: [i32; 4],
    active: i32,
    last: i32,
    user: i32,
}
#[repr(C)]
#[derive(Debug)]
pub struct Update {
    pub level: i32,
    pub target: i32,
    pub resume: i32,
    pub save: [u8; 48],
}
impl Update {
    fn unchanged() -> Self {
        Self {
            level: -1,
            target: -1,
            resume: -1,
            save: [0; 48],
        }
    }
    fn write(level: i32, m: &Memory) -> Self {
        let mut out = Self {
            level,
            target: m.last,
            resume: m.resume(),
            save: [0; 48],
        };
        // Preserve the one-line rollback contract of older firmware. The
        // four slots form a single atomic record with the legacy percentage.
        let [spk, hdmi, hp, both] = m.levels;
        let s = format!("{}\noutputs1 {spk} {hdmi} {hp} {both}\n", m.last);
        if s.len() < out.save.len() {
            out.save[..s.len()].copy_from_slice(s.as_bytes())
        }
        out
    }
}
fn restore(record: &str, legacy: i32) -> Option<[i32; 4]> {
    let mut lines = record.lines();
    if lines.next()?.parse::<i32>().ok()? != legacy {
        return None;
    }
    let mut parts = lines.next()?.split_ascii_whitespace();
    if parts.next()? != "outputs1" || lines.next().is_some() {
        return None;
    }
    let mut levels = [UNKNOWN; 4];
    for slot in &mut levels {
        *slot = parts
            .next()?
            .parse::<i32>()
            .ok()
            .filter(|n| (UNKNOWN..=100).contains(n))?;
    }
    parts.next().is_none().then_some(levels)
}
impl Memory {
    fn boot(record: &str, output: Option<usize>, legacy: i32, cap: i32) -> Self {
        let legacy = legacy.clamp(0, 100);
        let saved = restore(record, legacy);
        let mut levels = saved.unwrap_or([UNKNOWN; 4]);
        let Some(i) = output else {
            return Self {
                levels,
                active: UNKNOWN,
                last: legacy,
                user: 0,
            };
        };
        if levels[i] == UNKNOWN || levels[i] == 0 {
            // A legacy station still starts at its former level. A newly
            // connected output has never had a user-selected volume yet.
            levels[i] = if legacy == 0 {
                cap.clamp(1, 25)
            } else if saved.is_none() {
                legacy
            } else {
                legacy.min(cap.clamp(1, 100))
            };
        }
        let last = if legacy == 0 { 0 } else { levels[i] };
        Self {
            levels,
            active: i as i32,
            last,
            user: 0,
        }
    }

    fn resume(&self) -> i32 {
        self.levels
            .get(self.active as usize)
            .copied()
            .filter(|v| *v > 0)
            .unwrap_or(25)
    }

    fn set(&mut self, output: Option<usize>, value: i32) -> Update {
        let Some(i) = output else {
            return Update::unchanged();
        };
        let value = value.clamp(0, 100);
        self.user = 1;
        if self.active == i as i32 && (value == 0 || self.levels[i] == value) && self.last == value
        {
            return Update::unchanged();
        }
        self.active = i as i32;
        if value > 0 {
            self.levels[i] = value
        }
        self.last = value;
        Update::write(value, self)
    }

    fn switch(&mut self, output: Option<usize>, current: i32, limits: Limits) -> Update {
        let Some(i) = output else {
            return Update::unchanged();
        };
        if self.active == i as i32 || limits.alert != 0 {
            return Update::unchanged();
        }
        self.active = i as i32;
        let current = current.clamp(0, 100);
        let default_limit = limits.initial.clamp(1, 100);
        if self.levels[i] <= 0 {
            self.levels[i] = if self.last == 0 {
                default_limit.min(25)
            } else {
                self.last.min(default_limit)
            };
        }
        // Zero from a startup ramp or the night cap is not a user mute.
        // Never undo a real mute when the cable is removed.
        self.last = if self.last == 0 || (current == 0 && limits.pending == 0 && limits.cap > 0) {
            0
        } else {
            self.levels[i]
        };
        let cap = if self.user == 0 {
            limits.cap.min(limits.boot)
        } else {
            limits.cap
        };
        let safe = self.last.min(cap.clamp(0, 100));
        let level = if limits.pending != 0 {
            current.min(safe)
        } else {
            safe
        };
        Update::write(level, self)
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Limits {
    pub cap: i32,
    pub boot: i32,
    pub initial: i32,
    pub pending: u8,
    pub alert: u8,
}

/// # Safety
/// Caller lends nul-terminated byte strings for a route and fixed data path.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_output_boot(
    name: *const c_char,
    file: *const c_char,
    legacy: i32,
    initial: i32,
) -> Memory {
    if name.is_null() || file.is_null() {
        return Memory::boot("", None, legacy, initial);
    }
    // SAFETY: strings are borrowed for this call and not retained.
    let output = route(unsafe { CStr::from_ptr(name) }.to_bytes());
    // SAFETY: the C++ data directory is constant for this process.
    let path = unsafe { CStr::from_ptr(file) }.to_str().unwrap_or_default();
    let mut record = String::new();
    if std::fs::File::open(path)
        .and_then(|f| f.take(129).read_to_string(&mut record))
        .is_err()
        || record.len() > 128
    {
        record.clear()
    }
    Memory::boot(&record, output, legacy, initial)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_output_resume(m: Memory) -> i32 {
    m.resume()
}

/// # Safety
/// The caller lends a unique initialized Memory under the volume lock and
/// a nul-terminated effective route. No references escape the function.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_output_update(
    memory: *mut Memory,
    name: *const c_char,
    value: i32,
    user: u8,
    limits: Limits,
) -> Update {
    if memory.is_null() || name.is_null() {
        return Update::unchanged();
    }
    // SAFETY: both pointers are non-null, valid and disjoint per the caller.
    let (state, output) = unsafe { (&mut *memory, route(CStr::from_ptr(name).to_bytes())) };
    if user != 0 {
        state.set(output, value)
    } else {
        state.switch(output, value, limits)
    }
}

/// Startup, explicit key input and a real change still need a hardware sync.
/// The periodic health task independently repairs genuine external drift.
#[unsafe(no_mangle)]
pub extern "C" fn os_volume_needs_apply(previous: i32, incoming: i32, first: u8, manual: u8) -> u8 {
    u8::from(first != 0 || manual != 0 || previous != incoming)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn limits() -> Limits {
        Limits {
            cap: 100,
            boot: 30,
            initial: 30,
            pending: 0,
            alert: 0,
        }
    }
    fn saved(update: &Update) -> &str {
        CStr::from_bytes_until_nul(&update.save)
            .unwrap()
            .to_str()
            .unwrap()
    }

    #[test]
    fn legacy_record_and_cable_to_tv_and_back() {
        let mut m = Memory::boot("30\n", Some(SPEAKER), 30, 30);
        assert_eq!(m.set(Some(SPEAKER), 30).level, -1);
        assert_eq!(m.switch(Some(HDMI), 30, limits()).level, 30);
        let write = m.set(Some(HDMI), 64);
        assert_eq!(saved(&write), "64\noutputs1 30 64 -1 -1\n");
        assert_eq!(m.switch(Some(SPEAKER), 64, limits()).level, 30);
        assert_eq!(m.switch(Some(HDMI), 30, limits()).level, 64);
        let copy = Memory::boot(saved(&write), Some(SPEAKER), 64, 30);
        assert_eq!(copy.last, 30);
        let mut copy = Memory::boot(saved(&write), Some(HDMI), 64, 30);
        assert_eq!(copy.last, 64);
        assert_eq!(copy.switch(Some(SPEAKER), 30, limits()).level, 30);
    }
    #[test]
    fn levels_follow_effective_output_and_not_temporary_alarm_or_ramp() {
        let mut m = Memory::boot("", Some(SPEAKER), 61, 25);
        m.set(Some(SPEAKER), 61);
        assert_eq!(m.switch(Some(HDMI), 61, limits()).level, 30);
        m.set(Some(HDMI), 23);
        m.set(Some(JACK), 11);
        m.set(Some(BOTH), 16);
        let alarm = Limits {
            alert: 1,
            ..limits()
        };
        let before = m;
        assert_eq!(m.switch(Some(HDMI), 90, alarm).level, -1);
        assert_eq!(m, before);
        for (i, p) in [(HDMI, 23), (JACK, 11), (BOTH, 16), (SPEAKER, 61)] {
            let update = m.switch(Some(i), m.last, limits());
            assert_eq!(update.level, p);
            assert_eq!(m.last, p);
            let retry = m.switch(Some(i), p, limits());
            assert_eq!(retry.level, -1);
            assert_eq!(saved(&retry), "");
        }
        let before = m;
        assert_eq!(m.switch(None, 15, limits()).level, -1);
        assert_eq!(m, before);
    }

    #[test]
    fn mute_is_sticky_and_resume_uses_the_current_output() {
        let mut m = Memory::boot("29", Some(SPEAKER), 29, 20);
        m.set(Some(HDMI), 83);
        m.set(Some(HDMI), 0);
        let change = m.switch(Some(SPEAKER), 0, limits());
        assert_eq!((change.level, change.resume, change.target), (0, 29, 0));
        assert_eq!(saved(&change), "0\noutputs1 29 83 -1 -1\n");
        let mut after = Memory::boot(saved(&change), Some(SPEAKER), 0, 30);
        assert_eq!(after.last, 0);
        assert_eq!(after.resume(), 29);
        assert_eq!(after.switch(Some(HDMI), 0, limits()).level, 0);
        assert_eq!(after.resume(), 83);
        after.set(Some(HDMI), 20);
        assert_eq!(after.switch(Some(SPEAKER), 20, limits()).level, 29);
    }
    #[test]
    fn caps_and_ramps_are_temporary_and_never_raise_a_muted_output() {
        let mut m = Memory::boot("48\noutputs1 48 78 28 30\n", Some(SPEAKER), 48, 25);
        let ramp = Limits {
            pending: 1,
            ..limits()
        };
        let change = m.switch(Some(HDMI), 2, ramp);
        assert_eq!((change.level, change.target), (2, 78));
        assert_eq!(m.switch(Some(SPEAKER), 15, limits()).level, 30);
        m.set(Some(SPEAKER), 48);
        let night = Limits { cap: 9, ..limits() };
        assert_eq!(m.switch(Some(HDMI), 48, night).level, 9);
        assert_eq!(m.switch(Some(SPEAKER), 9, night).level, 9);
        assert_eq!(m.switch(Some(HDMI), 9, limits()).level, 78);
        assert_eq!(
            m.switch(Some(SPEAKER), 78, Limits { cap: 0, ..limits() })
                .level,
            0
        );
        assert_eq!(m.last, 48);
        let mut m = Memory::boot("30", Some(SPEAKER), 30, 20);
        assert_eq!(m.switch(Some(HDMI), 0, ramp).target, 30);
    }
    #[test]
    fn bad_or_partial_saves_never_inject_a_second_level() {
        for s in [
            "23\noutputs1 30 92 3 4",
            "25\noutputs1 30 999 3 4",
            "25\noutputs1 30 94",
            "25\noutputs1 30 94 -5 1",
            "25\noutputs1 30 94 0 1\nmore",
            "25\nbad 20 94 0 0",
        ] {
            let m = Memory::boot(s, Some(HDMI), 25, 25);
            assert_eq!(m.last, 25);
            assert_eq!(m.levels[HDMI], 25);
        }
        assert_eq!(route(b"auto"), None);
        assert_eq!(route(b"speakers"), Some(SPEAKER));
        assert_eq!(route(b"both"), Some(BOTH));
        assert_eq!(route(b"hdmi"), Some(HDMI));
        assert_eq!(route(b"headphones"), Some(JACK));
    }

    #[test]
    fn no_reapply_on_repeated_heartbeats() {
        for old in 0..=100 {
            for new in 0..=100 {
                assert_eq!(os_volume_needs_apply(old, new, 0, 0), u8::from(new != old));
                assert_eq!(os_volume_needs_apply(old, new, 1, 0), 1);
                assert_eq!(os_volume_needs_apply(old, new, 0, 1), 1);
            }
        }
        assert_eq!(
            (0..240)
                .map(|_| os_volume_needs_apply(34, 34, 0, 0) as u32)
                .sum::<u32>(),
            0
        );
    }
}
