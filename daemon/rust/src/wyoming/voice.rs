//! Clock for one Wyoming reply. Audio packets describe input frames, the
//! device queue reports stereo frames at 48 kHz. Neither is wall time.
const US: u64 = 1000;
const TIMEOUT: u64 = 30_000;
const RELEASE: u64 = 300;
const SLACK: u64 = 3_000;

#[derive(Default)]
pub(super) struct Voice {
    start_ms: Option<u64>,
    stopped_ms: Option<u64>,
    end_us: u64,
    length_us: u64,
    fraction: u64,
    rate: u32,
}

impl Voice {
    pub fn started(&self) -> bool {
        self.start_ms.is_some()
    }

    pub fn draining(&self) -> bool {
        self.stopped_ms.is_some()
    }

    pub fn start(&mut self, now: u64) {
        if self.draining() {
            // Back-to-back announcements can still share an output queue.
            let end_us = self.end_us;
            *self = Self {
                end_us,
                ..Self::default()
            };
        }
        self.start_ms = Some(now);
        self.end_us = self.end_us.max(now.saturating_mul(US));
    }

    pub fn add(&mut self, now: u64, frames: u64, rate: u32) {
        if !self.started() || self.draining() || frames == 0 || !(8000..=96000).contains(&rate) {
            return;
        }
        if self.rate != rate {
            self.rate = rate;
            self.fraction = 0;
        }
        // Carry the sub-microsecond remainder between chunks. Rounding each
        // small packet up to a millisecond can overestimate by seconds.
        let scaled = frames
            .saturating_mul(1_000_000)
            .saturating_add(self.fraction);
        let duration = scaled / u64::from(rate);
        self.fraction = scaled % u64::from(rate);
        self.length_us = self.length_us.saturating_add(duration);
        self.end_us = self
            .end_us
            .max(now.saturating_mul(US))
            .saturating_add(duration);
    }

    pub fn stop(&mut self, now: u64) {
        if self.started() {
            self.stopped_ms.get_or_insert(now);
        }
    }

    pub fn finished(&self, now: u64, busy: bool, queued: u64) -> bool {
        let expected = self.end_us.div_ceil(US);
        if let Some(stop) = self.stopped_ms {
            // A different sound may keep the device busy indefinitely.
            return (!busy && queued == 0 && now.saturating_sub(stop) >= RELEASE)
                || now.saturating_sub(stop.max(expected)) >= SLACK;
        }
        self.start_ms
            .is_some_and(|start| now.saturating_sub(start.max(expected)) >= TIMEOUT)
    }

    pub fn played_us(&self, queued: u64) -> u64 {
        // A whole frame is 20.833... microseconds. Round up so an unplayed
        // packet cannot release a caption a frame early.
        self.length_us
            .saturating_sub(queued.saturating_mul(1000).div_ceil(48))
    }

    pub fn spoken_chars(&self, chars: usize, queued: u64) -> usize {
        if self.length_us == 0 {
            return 0;
        }
        let played = self.played_us(queued);
        let proportional = (chars as u64).saturating_mul(played) / self.length_us;
        // Don't expose the whole reply on the first packet of a live stream.
        (if self.draining() {
            proportional
        } else {
            proportional.min(played / 80_000)
        }) as usize
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn exact_time_at_22050_hz_for_any_packet_size() {
        for size in [1, 16, 113, 512, 22050] {
            let mut voice = Voice::default();
            voice.start(700);
            let mut left = 22050_u64 * 8;
            while left > 0 {
                let packet = left.min(size);
                voice.add(701, packet, 22050);
                left -= packet;
            }
            assert_eq!(voice.length_us, 8_000_000);
            assert_eq!(voice.spoken_chars(320, 48000 * 4), 50);
            voice.stop(900);
            assert_eq!(voice.spoken_chars(320, 48000 * 4), 160);
            assert!(!voice.finished(11_700, true, 0));
            assert!(voice.finished(11_701, true, 0));
        }
    }

    #[test]
    fn delayed_start_and_packet_gaps_extend_the_deadline() {
        let mut voice = Voice::default();
        voice.start(1);
        voice.add(500, 48_000, 48_000);
        voice.add(2000, 24_000, 24_000);
        assert_eq!(voice.played_us(192_000), 0);
        assert!(!voice.finished(32999, false, 0));
        assert!(voice.finished(33000, false, 0));
        voice.stop(2500);
        voice.stop(2790);
        assert!(!voice.finished(2799, false, 0));
        assert!(!voice.finished(2800, false, 1));
        assert!(voice.finished(2800, false, 0));
    }
}
