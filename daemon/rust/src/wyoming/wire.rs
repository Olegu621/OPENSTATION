//! Fixed-capacity Wyoming writer. The microphone thread copies samples
//! straight into a free packet. Overload eviction moves slot IDs, not audio.
use std::{fmt::Write, slice};

const SLOTS: usize = 64;
const CAPACITY: usize = 768;
const BLOCK: usize = 320;
const WAKE: u8 = 1;
const ASR: u8 = 2;
const START: u8 = 3;
const STOP: u8 = 4;
const DETECTION: u8 = 5;
const AUDIO: u8 = 6;
const FORMAT: &str = r#"{"channels":1,"rate":16000,"width":2}"#;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Packet {
    size: u16,
    kind: u8,
    reserved: u8,
    bytes: [u8; CAPACITY],
}

impl std::fmt::Write for Packet {
    fn write_str(&mut self, data: &str) -> std::fmt::Result {
        let start = usize::from(self.size);
        let end = start + data.len();
        self.bytes
            .get_mut(start..end)
            .ok_or(std::fmt::Error)?
            .copy_from_slice(data.as_bytes());
        self.size = end as u16;
        Ok(())
    }
}

impl Packet {
    fn control(&mut self, kind: u8) -> std::fmt::Result {
        self.size = 0;
        self.kind = kind;
        let (event, data) = match kind {
            ASR => ("run-pipeline", r#"{"end_stage":"tts","start_stage":"asr"}"#),
            WAKE => (
                "run-pipeline",
                r#"{"end_stage":"tts","restart_on_end":true,"start_stage":"wake"}"#,
            ),
            START => ("audio-start", FORMAT),
            STOP => return self.write_str("{\"type\":\"audio-stop\"}\n"),
            DETECTION => ("detection", r#"{"name":"Алиса"}"#),
            _ => return Err(std::fmt::Error),
        };
        writeln!(
            self,
            r#"{{"data_length":{},"type":"{}"}}"#,
            data.len(),
            event
        )?;
        self.write_str(data)
    }

    fn pcm(&mut self, samples: &[i16]) -> std::fmt::Result {
        self.size = 0;
        self.kind = AUDIO;
        if samples.len() == BLOCK {
            // Fixed header for the 20 ms callback. The ABI test checks every
            // payload length, including this fast path, against the JSON writer.
            self.write_str(
                "{\"data_length\":37,\"payload_length\":640,\"type\":\"audio-chunk\"}\n",
            )?;
        } else {
            writeln!(
                self,
                r#"{{"data_length":{},"payload_length":{},"type":"audio-chunk"}}"#,
                FORMAT.len(),
                std::mem::size_of_val(samples)
            )?;
        }
        self.write_str(FORMAT)?;
        let start = usize::from(self.size);
        let end = start + std::mem::size_of_val(samples);
        let dst = self.bytes.get_mut(start..end).ok_or(std::fmt::Error)?;
        #[cfg(target_endian = "little")]
        {
            // Signed samples are already s16le on every station.
            let bytes = unsafe { slice::from_raw_parts(samples.as_ptr().cast::<u8>(), dst.len()) };
            dst.copy_from_slice(bytes);
        }
        #[cfg(target_endian = "big")]
        for (pair, sample) in dst.chunks_exact_mut(2).zip(samples) {
            pair.copy_from_slice(&sample.to_le_bytes());
        }
        self.size = end as u16;
        Ok(())
    }
}

#[repr(C)]
pub struct Queue {
    head: u32,
    len: u32,
    order: [u8; SLOTS],
    packets: [Packet; SLOTS],
}

impl Queue {
    fn index(&self, n: usize) -> usize {
        (self.head as usize + n) % SLOTS
    }
    fn slot(&self, n: usize) -> usize {
        self.order[self.index(n)] as usize
    }
    fn room(&mut self, kind: u8) -> Option<&mut Packet> {
        if self.len as usize == SLOTS {
            if kind == AUDIO {
                return None;
            }
            // Never drop a control in preference to a microphone chunk.
            let evict = (0..SLOTS)
                .find(|&i| self.packets[self.slot(i)].kind == AUDIO)
                .unwrap_or(0);
            let id = self.slot(evict) as u8;
            for i in (1..=evict).rev() {
                self.order[self.index(i)] = self.order[self.index(i - 1)];
            }
            self.order[self.index(0)] = id;
            self.head = self.index(1) as u32;
            self.len -= 1;
        }
        let idx = self.slot(self.len as usize);
        self.packets.get_mut(idx)
    }

    fn push(&mut self, kind: u8, pcm: &[i16]) -> bool {
        if kind != AUDIO {
            if !(WAKE..=DETECTION).contains(&kind) || !pcm.is_empty() {
                return false;
            }
            if self.room(kind).is_some_and(|p| p.control(kind).is_ok()) {
                self.len += 1;
                return true;
            }
            return false;
        }
        let mut pushed = false;
        for chunk in pcm.chunks(BLOCK) {
            let Some(frame) = self.room(AUDIO) else {
                break;
            };
            if frame.pcm(chunk).is_err() {
                break;
            }
            self.len += 1;
            pushed = true;
        }
        pushed
    }

    fn pop(&mut self, out: &mut Packet) -> bool {
        if self.len == 0 {
            return false;
        }
        let f = &self.packets[self.slot(0)];
        let n = usize::from(f.size);
        out.size = f.size;
        out.kind = f.kind;
        out.bytes[..n].copy_from_slice(&f.bytes[..n]);
        self.head = self.index(1) as u32;
        self.len -= 1;
        true
    }

    fn discard_audio(&mut self) {
        // Compact the ordered IDs in place. The free list remains a permutation.
        let mut keep = 0;
        for read in 0..self.len as usize {
            if self.packets[self.slot(read)].kind != AUDIO {
                let (a, b) = (self.index(keep), self.index(read));
                self.order.swap(a, b);
                keep += 1;
            }
        }
        self.len = keep as u32;
    }
}

/// # Safety
/// Caller owns a Queue initialized with slot IDs 0..63 under the TX lock.
/// The borrowed sample span does not overlap the queue.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wyoming_enqueue(
    state: *mut Queue,
    kind: u8,
    pcm: *const i16,
    count: usize,
) -> bool {
    let Some(q) = (unsafe { state.as_mut() }) else {
        return false;
    };
    if count == 0 {
        return q.push(kind, &[]);
    }
    if kind != AUDIO || pcm.is_null() || count > isize::MAX as usize / 2 {
        return false;
    }
    q.push(kind, unsafe { slice::from_raw_parts(pcm, count) })
}

/// # Safety
/// As for enqueue. The destination is an initialized, separate Packet.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wyoming_dequeue(state: *mut Queue, out: *mut Packet) -> bool {
    match (unsafe { state.as_mut() }, unsafe { out.as_mut() }) {
        (Some(q), Some(p)) => q.pop(p),
        _ => false,
    }
}

/// # Safety
/// Caller owns a valid Queue under the TX lock.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wyoming_discard_audio(state: *mut Queue) {
    if let Some(q) = unsafe { state.as_mut() } {
        q.discard_audio();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const EMPTY: Packet = Packet {
        size: 0,
        kind: 0,
        reserved: 0,
        bytes: [0; CAPACITY],
    };
    fn queue() -> Queue {
        Queue {
            head: 0,
            len: 0,
            order: std::array::from_fn(|i| i as u8),
            packets: [EMPTY; SLOTS],
        }
    }
    #[test]
    fn full_queue_keeps_controls_and_reuses_all_slots() {
        let mut q = queue();
        let mut p = EMPTY;
        for _ in 0..130 {
            assert!(q.push(ASR, &[]));
            assert!(q.push(START, &[]));
            for _ in 2..SLOTS {
                assert!(q.push(AUDIO, &[33; BLOCK]));
            }
            assert!(!q.push(AUDIO, &[44]));
            assert!(q.push(STOP, &[]));
            q.discard_audio();
            for expected in [ASR, START, STOP] {
                assert!(q.pop(&mut p));
                assert_eq!(p.kind, expected);
            }
            assert!(!q.pop(&mut p));
            let mut ids = q.order;
            ids.sort_unstable();
            assert_eq!(ids, std::array::from_fn(|i| i as u8));
        }
    }

    #[test]
    fn partial_little_endian_and_invalid_empty_payloads() {
        let mut q = queue();
        let mut p = EMPTY;
        assert!(!q.push(77, &[]) && !q.push(AUDIO, &[]) && !q.push(START, &[1]));
        let mut pcm = [-1; BLOCK + 1];
        pcm[BLOCK] = 0x1234;
        assert!(q.push(AUDIO, &pcm));
        assert!(q.pop(&mut p));
        let n = usize::from(p.size);
        assert!(p.bytes[..n].ends_with(&[255; BLOCK * 2]));
        assert!(q.pop(&mut p));
        assert!(p.bytes[..usize::from(p.size)].ends_with(&[0x34, 0x12]));
        assert!(!q.pop(&mut p));
    }
}
