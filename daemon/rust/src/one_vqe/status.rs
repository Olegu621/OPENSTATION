//! No samples cross this boundary. Expire the whole snapshot if capture
//! stops producing complete 64 ms periods, even without an explicit gap.
use super::reference;
use std::time::{Duration, Instant};

const FRESH: Duration = Duration::from_millis(4 * 64);

pub(super) fn volume(percent: i32) -> i32 {
    (percent.clamp(0, 100) + 5) / 10
}

#[derive(Clone, Copy, Debug, PartialEq)]
#[repr(C)]
pub(super) struct Snapshot {
    doa: i32,
    speaker: i32,
    active: bool,
    has_signal: bool,
    rms: f32,
    estimated_ms: i32,
    correlation: f32,
    delay_ms: i32,
}

impl Snapshot {
    pub(super) const EMPTY: Self = Self {
        doa: -1,
        speaker: -1,
        active: false,
        has_signal: false,
        rms: 0.,
        estimated_ms: -1,
        correlation: 0.,
        delay_ms: 0,
    };
}

pub(super) struct State {
    at: Option<Instant>,
    last: Snapshot,
    head: Option<f64>,
}

impl State {
    pub(super) const EMPTY: Self = Self {
        at: None,
        last: Snapshot::EMPTY,
        head: None,
    };

    fn fresh(&self, now: Instant) -> bool {
        self.at.is_some_and(|at| now.duration_since(at) < FRESH)
    }

    pub(super) fn publish(
        &mut self,
        now: Instant,
        doa: i32,
        speaker: i32,
        hdmi: reference::Status,
    ) {
        if doa < 0 || !self.fresh(now) {
            self.head = None;
        }
        self.at = Some(now);
        self.last = Snapshot {
            doa,
            speaker,
            ..Snapshot::EMPTY
        };
        if hdmi.active && hdmi.rms.is_finite() && hdmi.correlation.is_finite() {
            self.last.active = true;
            // Same PCM16 RMS threshold as AudioEngine's analogue feedback.
            // Valid queued silence is a reference, but has no echo energy.
            self.last.has_signal = hdmi.rms > 5.;
            self.last.rms = hdmi.rms;
            self.last.estimated_ms = hdmi.estimated_ms;
            self.last.correlation = hdmi.correlation;
            self.last.delay_ms = hdmi.delay_ms;
        }
    }

    pub(super) fn snapshot(&self, now: Instant, routed: bool) -> Snapshot {
        if !self.fresh(now) {
            return Snapshot::EMPTY;
        }
        if !routed {
            return Snapshot {
                doa: self.last.doa,
                speaker: self.last.speaker,
                ..Snapshot::EMPTY
            };
        }
        self.last
    }

    pub(super) fn heading(&mut self, now: Instant, listening: bool) -> f64 {
        if !listening || !self.fresh(now) || !(0..360).contains(&self.last.doa) {
            self.head = None;
            return -1.;
        }
        // The renderer applies physical ring orientation and offset later.
        let target = f64::from(self.last.doa) / 15.;
        let head = self.head.map_or(target, |old| {
            let delta = (target - old + 12.).rem_euclid(24.) - 12.;
            (old + 0.25 * delta).rem_euclid(24.)
        });
        self.head = Some(head);
        head
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rounded_effective_volume_clamps_before_adding() {
        assert_eq!(
            [i32::MIN, 0, 4, 5, 14, 15, 54, 55, 94, 95, 100, i32::MAX].map(volume),
            [0, 0, 0, 1, 1, 2, 5, 6, 9, 10, 10, 10]
        );
    }

    #[test]
    fn listening_takes_short_path_both_ways_and_restarts_after_invalid_or_stale() {
        let now = Instant::now();
        for (start, end, expected) in [(359, 1, 359.5), (1, 359, 0.5)] {
            let mut s = State::EMPTY;
            assert_eq!(s.heading(now, true), -1.);
            s.publish(now, start, 8, reference::Status::default());
            assert_eq!(s.heading(now, true), f64::from(start) / 15.);
            s.publish(now, end, 8, reference::Status::default());
            assert!((s.heading(now, true) * 15. - expected).abs() < 1e-8);
            assert_eq!(s.heading(now, false), -1.);
            s.publish(now, 90, 8, reference::Status::default());
            assert_eq!(s.heading(now, true), 6.);
            s.publish(now, -1, 8, reference::Status::default());
            assert_eq!(s.heading(now, true), -1.);
            s.publish(now, 180, 8, reference::Status::default());
            assert_eq!(s.heading(now, true), 12.);
            assert_eq!(s.heading(now + FRESH, true), -1.);
            s.publish(now + FRESH, 270, 8, reference::Status::default());
            assert_eq!(s.heading(now + FRESH, true), 18.);
        }
    }

    #[test]
    fn diagnostics_clear_on_unplug_expiry_gap_and_invalid_float() {
        assert_eq!(size_of::<Snapshot>(), 28);
        let now = Instant::now();
        let mut s = State::EMPTY;
        let mut hdmi = reference::Status {
            active: true,
            rms: 37.,
            delay_ms: 64,
            estimated_ms: 68,
            correlation: 0.8,
        };
        s.publish(now, 0, 10, hdmi);
        assert_eq!(
            s.snapshot(now, true),
            Snapshot {
                doa: 0,
                speaker: 10,
                active: true,
                has_signal: true,
                rms: 37.,
                delay_ms: 64,
                estimated_ms: 68,
                correlation: 0.8,
            }
        );
        let analogue = Snapshot {
            doa: 0,
            speaker: 10,
            ..Snapshot::EMPTY
        };
        assert_eq!(s.snapshot(now, false), analogue);
        assert_eq!(s.snapshot(now + FRESH, true), Snapshot::EMPTY);
        hdmi.rms = 5.;
        s.publish(now, 0, 10, hdmi);
        assert!(s.snapshot(now, true).active);
        assert!(!s.snapshot(now, true).has_signal);
        hdmi.correlation = f32::NAN;
        s.publish(now, 0, 10, hdmi);
        assert_eq!(s.snapshot(now, true), analogue);
        s = State::EMPTY;
        assert_eq!(s.snapshot(now, true), Snapshot::EMPTY);
    }
}
