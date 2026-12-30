//! Serialize live microphone blocks directly into the caller's WebSocket
//! payload. A null filter selects Gemini (16 kHz). An OpenAI stream owns a
//! 16 -> 24 kHz filter and counts the samples actually appended, including
//! fractions of milliseconds that span packets.
use super::{State, TAPS, taps};
use base64::{Engine as _, engine::general_purpose::STANDARD};
use std::slice;

const GEMINI: (&[u8], &[u8]) = (
    br#"{"realtimeInput":{"audio":{"data":""#,
    br#"","mimeType":"audio/pcm;rate=16000"}}}"#,
);
const OPENAI: (&[u8], &[u8]) = (
    br#"{"audio":""#,
    br#"","type":"input_audio_buffer.append"}"#,
);
// Every whole pair produces six bytes, so each scratch block ends exactly
// at a base64 group boundary. Bound stack use even for large input batches.
const BLOCK: usize = 1600;
const MAX_INPUT: usize = isize::MAX as usize / size_of::<i16>();

struct Packet {
    prefix: &'static [u8],
    suffix: &'static [u8],
    samples: usize,
    bytes: usize,
}

impl Packet {
    fn plan(state: Option<&State>, count: usize) -> Option<Self> {
        if count > MAX_INPUT {
            return None;
        }
        let (samples, (prefix, suffix)) = match state {
            Some(s) if s.pos < TAPS && s.has_pending <= 1 => {
                (((count + usize::from(s.has_pending)) / 2) * 3, OPENAI)
            }
            Some(_) => return None,
            None => (count, GEMINI),
        };
        let bytes = if samples == 0 {
            0
        } else {
            let encoded = base64::encoded_len(samples.checked_mul(2)?, true)?;
            encoded.checked_add(prefix.len() + suffix.len())?
        };
        (bytes <= isize::MAX as usize).then_some(Self {
            prefix,
            suffix,
            samples,
            bytes,
        })
    }

    fn write(&self, state: Option<&mut State>, pcm: &[i16], dst: &mut [u8]) -> bool {
        if dst.len() != self.bytes {
            return false;
        }
        if self.samples == 0 {
            if let Some(s) = state {
                s.process(&taps::TAPS, pcm, &mut []);
            }
            return true;
        }

        let (prefix, rest) = dst.split_at_mut(self.prefix.len());
        let (data, suffix) = rest.split_at_mut(rest.len() - self.suffix.len());
        prefix.copy_from_slice(self.prefix);
        suffix.copy_from_slice(self.suffix);

        let Some(s) = state else {
            return encode(pcm, data) == Some(data.len());
        };
        let mut scratch = [0i16; BLOCK / 2 * 3];
        let mut offset = 0;
        for chunk in pcm.chunks(BLOCK) {
            let used = (chunk.len() + usize::from(s.has_pending)) / 2 * 3;
            let block = &mut scratch[..used];
            s.process(&taps::TAPS, chunk, block);
            let Some(written) = encode(block, &mut data[offset..]) else {
                return false;
            };
            offset += written;
        }
        offset == data.len()
    }
}

fn encode(pcm: &[i16], dst: &mut [u8]) -> Option<usize> {
    #[cfg(target_endian = "little")]
    // SAFETY: i16 is fully initialized, has no padding and the byte slice
    // has the exact size and lifetime of the borrowed input.
    let bytes = unsafe { slice::from_raw_parts(pcm.as_ptr().cast::<u8>(), size_of_val(pcm)) };
    #[cfg(target_endian = "big")]
    let bytes: Vec<_> = pcm.iter().flat_map(|x| x.to_le_bytes()).collect();
    STANDARD.encode_slice(bytes, dst).ok()
}

/// Exact space for one compact JSON frame. A lone input sample can require
/// zero bytes and must still be passed to os_live_pcm_write. Invalid state
/// or arithmetic overflow returns usize::MAX.
///
/// # Safety
/// If present, state must point to a readable, initialized filter.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_live_pcm_size(state: *const State, count: usize) -> usize {
    Packet::plan(unsafe { state.as_ref() }, count).map_or(usize::MAX, |p| p.bytes)
}

/// # Safety
/// All buffers must be initialized, aligned where applicable, disjoint,
/// and valid for this call. The filter and 24 kHz sample counter are both
/// exclusive and either both present or both null. pcm and dst must point
/// to count readable samples and len writable bytes respectively. Empty
/// buffers may be null. Validation failures do not consume input.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_live_pcm_write(
    state: *mut State,
    appended: *mut u64,
    pcm: *const i16,
    count: usize,
    dst: *mut u8,
    len: usize,
) -> bool {
    if state.is_null() != appended.is_null()
        || (count != 0 && pcm.is_null())
        || (len != 0 && dst.is_null())
    {
        return false;
    }
    let state = unsafe { state.as_mut() };
    let Some(packet) = Packet::plan(state.as_deref(), count) else {
        return false;
    };
    if packet.bytes != len {
        return false;
    }
    // SAFETY: plan bounds both lengths and the owner lends these buffers
    // only for the duration of this call.
    let pcm = if count == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(pcm, count) }
    };
    let dst = if len == 0 {
        &mut []
    } else {
        unsafe { slice::from_raw_parts_mut(dst, len) }
    };
    if !packet.write(state, pcm, dst) {
        return false;
    }
    if let Some(total) = unsafe { appended.as_mut() } {
        *total = total.saturating_add(packet.samples as u64);
    }
    true
}

#[cfg(test)]
mod tests;
