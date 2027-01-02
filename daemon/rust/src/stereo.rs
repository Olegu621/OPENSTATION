//! OSST v1 mono PCM receiver. The delay is a live parameter and is never
//! baked into a packet. Keep the sender's order and each local arrival time
//! across changes. Memory is allocated just once when the pair connects.
use std::time::Duration;

#[cfg(any(target_os = "android", target_os = "linux"))]
mod receiver;
#[cfg(test)]
mod tests;

const HEADER: usize = 20;
const FRAMES: usize = 480;
const MAX_PACKET: usize = HEADER + 2 * FRAMES;
const CAPACITY: usize = 64;
const BATCH: usize = 4800;
const MAX_DELAY_MS: u32 = 120;

/// Disambiguate stations with the same vendor MAC or fallback PID. Append once
/// to the opaque discovery ID, never to the saved peer address. This is a
/// collision discriminator, not a credential.
#[unsafe(no_mangle)]
pub extern "C" fn os_stereo_instance() -> u64 {
    use std::hash::{BuildHasher, RandomState};
    RandomState::new().hash_one(b"OSPD")
}

#[derive(Clone)]
struct Chunk {
    arrival: Duration,
    rate: u32,
    len: usize,
    pcm: [i16; FRAMES],
}

struct Queue {
    slots: Vec<Chunk>,
    head: usize,
    len: usize,
    next_seq: Option<u32>,
}

impl Queue {
    fn new() -> Self {
        Self {
            slots: vec![
                Chunk {
                    arrival: Duration::ZERO,
                    rate: 0,
                    len: 0,
                    pcm: [0; FRAMES],
                };
                CAPACITY
            ],
            head: 0,
            len: 0,
            next_seq: None,
        }
    }

    /// Return missing/evicted packet count, or None for invalid, repeated
    /// and stale data. Decode little endian explicitly even on unaligned input.
    fn push(&mut self, data: &[u8], now: Duration) -> Option<u32> {
        if !(HEADER + 2..=MAX_PACKET).contains(&data.len()) || data[..6] != *b"OSST\x01\x00" {
            return None;
        }
        let seq = u32::from_le_bytes(data[8..12].try_into().ok()?);
        let rate = u32::from_le_bytes(data[12..16].try_into().ok()?);
        let frames = usize::from(u16::from_le_bytes([data[16], data[17]]));
        if !(8000..=96000).contains(&rate) || data.len() != HEADER + frames * 2 {
            return None;
        }

        // Wrap at 2^32. Preserve the v1 discontinuity convention for
        // peers which restart their stream at a new sequence number.
        let delta = seq.wrapping_sub(self.next_seq.unwrap_or(seq)) as i32;
        let mut lost = match delta {
            -999..=-1 => return None,
            1..=999 => delta as u32,
            _ => 0,
        };
        self.next_seq = Some(seq.wrapping_add(1));
        if self.len == CAPACITY {
            self.pop();
            lost += 1;
        }
        let slot = &mut self.slots[(self.head + self.len) % CAPACITY];
        slot.arrival = now;
        slot.rate = rate;
        slot.len = frames;
        for (sample, &bytes) in slot.pcm.iter_mut().zip(data[HEADER..].as_chunks::<2>().0) {
            *sample = i16::from_le_bytes(bytes);
        }
        self.len += 1;
        Some(lost)
    }

    fn pop(&mut self) {
        self.head = (self.head + 1) % CAPACITY;
        self.len -= 1;
    }

    fn wait(&self, now: Duration, delay_ms: u32) -> Option<Duration> {
        let delay = Duration::from_millis(delay_ms.min(MAX_DELAY_MS).into());
        (self.len != 0).then(|| {
            self.slots[self.head]
                .arrival
                .saturating_add(delay)
                .saturating_sub(now)
        })
    }

    fn take(
        &mut self,
        now: Duration,
        delay_ms: u32,
        batch: &mut [i16; BATCH],
    ) -> Option<(u32, usize)> {
        let rate = self.slots[self.head].rate;
        let mut n = 0;
        while self.wait(now, delay_ms) == Some(Duration::ZERO) {
            let item = &self.slots[self.head];
            if item.rate != rate || n + item.len > BATCH {
                break;
            }
            batch[n..n + item.len].copy_from_slice(&item.pcm[..item.len]);
            n += item.len;
            self.pop();
        }
        (n > 0).then_some((rate, n))
    }
}
