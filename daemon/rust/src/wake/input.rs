//! Single-owner audio queue. The producer only copies signed PCM. The caller
//! swaps owners under its short queue lock, then normalizes on the KWS thread.
use std::collections::VecDeque;

const MAX_SAMPLES: usize = 32_000;

#[derive(Default)]
pub struct Input(VecDeque<i16>);

impl Input {
    fn push(&mut self, pcm: &[i16], limit: usize) -> usize {
        let n = pcm.len().min(limit);
        let discard = self.0.len().saturating_sub(limit - n);
        self.0.drain(..discard);
        self.0.extend(&pcm[pcm.len() - n..]);
        discard + (pcm.len() - n)
    }

    fn drain(&mut self, out: &mut [f32]) -> usize {
        let n = self.0.len();
        if out.len() < n {
            return 0;
        }
        let (left, right) = self.0.as_slices();
        let (a, b) = out.split_at_mut(left.len());
        for (src, dst) in [(left, a), (right, b)] {
            for (to, &from) in dst.iter_mut().zip(src) {
                *to = f32::from(from) * (1.0 / 32768.0);
            }
        }
        self.0.clear();
        n
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wake_input_new() -> *mut Input {
    Box::into_raw(Box::default())
}

/// # Safety
/// The caller owns this handle from os_wake_input_new and frees it once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_input_free(ptr: *mut Input) {
    if !ptr.is_null() {
        // SAFETY: ownership of the original allocation has returned to us.
        drop(unsafe { Box::from_raw(ptr) });
    }
}

/// # Safety
/// The caller holds exclusive access to a live handle during this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_input_clear(ptr: *mut Input) {
    // SAFETY: the owner serializes all access.
    if let Some(q) = unsafe { ptr.as_mut() } {
        q.0.clear();
    }
}

/// # Safety
/// The handle is exclusively borrowed. The caller provides n readable
/// samples, disjoint from the queue, for this call only.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_input_push(
    ptr: *mut Input,
    pcm: *const i16,
    n: usize,
    limit: usize,
) -> usize {
    if n == 0 || pcm.is_null() || ptr.is_null() || limit > MAX_SAMPLES {
        return 0;
    }
    // SAFETY: only the final, bounded slice is ever read. Use the original
    // length to count the skipped prefix on oversized single writes.
    let keep = n.min(limit);
    let tail = unsafe { std::slice::from_raw_parts(pcm.add(n - keep), keep) };
    // SAFETY: the input is separate from the queue and lives until return.
    let q = unsafe { &mut *ptr };
    (n - keep) + q.push(tail, limit)
}

/// # Safety
/// The consumer owns the handle and provides a disjoint, initialized
/// output slice of capacity floats. No memory is retained after return.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_input_drain(
    ptr: *mut Input,
    dst: *mut f32,
    capacity: usize,
) -> usize {
    if ptr.is_null() || dst.is_null() || capacity > MAX_SAMPLES {
        return 0;
    }
    // SAFETY: the worker exclusively holds both disjoint buffers.
    unsafe { (*ptr).drain(std::slice::from_raw_parts_mut(dst, capacity)) }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn overflow_and_shrinking_limit_keep_the_latest_samples() {
        let mut q = Input::default();
        assert_eq!(q.push(&[1, 2, 3, 4], 4), 0);
        assert_eq!(q.push(&[5, 6, 7], 4), 3);
        assert_eq!(q.push(&[8], 3), 2);
        let mut dst = [9.0; 5];
        assert_eq!(q.drain(&mut dst[..2]), 0);
        assert_eq!(q.drain(&mut dst), 3);
        assert_eq!(dst.map(|v| v * 32768.0), [6., 7., 8., 294912., 294912.]);
        assert_eq!(q.drain(&mut dst), 0);
        assert_eq!(q.push(&[4, 5, 6, 7], 0), 4);
        assert!(q.0.is_empty());
    }

    #[test]
    fn borrowed_pcm_is_copied_and_large_chunks_are_trimmed_once() {
        let input = os_wake_input_new();
        let mut pcm = [1_i16, 2, -32768, 0, 32767];
        let mut dst = [-2.0; 5];
        // SAFETY: the test owns all buffers for the entire call sequence.
        unsafe {
            assert_eq!(os_wake_input_push(input, pcm.as_ptr(), 5, 4), 1);
            assert_eq!(os_wake_input_push(input, pcm.as_ptr(), 5, 3), 6);
            pcm.fill(17);
            assert_eq!(os_wake_input_drain(input, dst.as_mut_ptr(), 3), 3);
            assert_eq!(dst, [-1., 0., 32767. / 32768., -2., -2.]);
            assert_eq!(os_wake_input_push(input, pcm.as_ptr(), 5, 5), 0);
            os_wake_input_clear(input);
            assert_eq!(os_wake_input_drain(input, dst.as_mut_ptr(), 5), 0);
            os_wake_input_free(input);
        }
    }
}
