use super::{BYTES, CAP, Head, Mutex, fresh};

pub(super) static PLAYBACK: Mutex<Playback> = Mutex::new(Playback::new());

pub(super) struct Playback {
    pub(super) requested: bool,
    pub(super) route_epoch: u64,
    pub(super) stream: u64,
    pub(super) head: Head,
    pub(super) samples: [u8; BYTES],
    sum: [i32; 2],
    pending: u8,
}

impl Playback {
    pub(super) const fn new() -> Self {
        Self {
            requested: false,
            route_epoch: 0,
            stream: 0,
            head: Head { frames: 0, ns: 0 },
            samples: [0; BYTES],
            sum: [0; 2],
            pending: 0,
        }
    }

    pub(super) fn route(&mut self, enabled: bool) {
        if enabled != self.requested {
            self.requested = enabled;
            self.invalidate();
        }
    }

    pub(super) fn invalidate(&mut self) {
        self.route_epoch = self.route_epoch.wrapping_add(1);
        self.end();
    }

    pub(super) fn end(&mut self) {
        self.stream = self.stream.wrapping_add(1);
        self.head = Head::default();
        self.sum = [0; 2];
        self.pending = 0;
    }

    pub(super) fn write(&mut self, pcm: Option<&[i16]>, frames: usize, now: u64) {
        if !self.requested {
            return;
        }
        if !fresh(self.head.ns, now) {
            self.end();
        }
        if now == 0 {
            return;
        }
        // Match the v1 producer's 48 -> 16 kHz boxcar. Preserve phase and
        // both sums across arbitrary queue boundaries, including silence.
        for i in 0..frames {
            if let Some(data) = pcm {
                self.sum[0] += i32::from(data[2 * i]);
                self.sum[1] += i32::from(data[2 * i + 1]);
            }
            self.pending += 1;
            if self.pending == 3 {
                let idx = (self.head.frames as usize % CAP) * 4;
                let [l, r] = self.sum.map(|s| ((s / 3) as i16).to_le_bytes());
                self.samples[idx..idx + 4].copy_from_slice(&[l[0], l[1], r[0], r[1]]);
                self.head.frames += 1;
                self.sum = [0; 2];
                self.pending = 0;
            }
        }
        self.head.ns = now;
    }
}
