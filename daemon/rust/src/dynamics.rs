//! Shared bounded audio primitives for the playback worker.
pub(crate) fn i0(x: f64) -> f64 {
    let y = 0.25 * x * x;
    let mut term = y;
    let mut sum = 1.;
    for k in 2..=31 {
        sum += term;
        if term < 1e-16 * sum {
            break;
        }
        term *= y / f64::from(k * k);
    }
    sum
}

pub(crate) fn bounded(value: f64, fallback: f64, min: f64, max: f64) -> f64 {
    if value.is_finite() {
        value.clamp(min, max)
    } else {
        fallback
    }
}

// 240 frames maximum hold time. Using wrapping *age* instead of ordering the
// sample indices keeps this correct even after the 32-bit sample clock wraps.
pub(crate) struct PeakHold {
    peaks: [f64; 256],
    at: [u32; 256],
    next: u32,
    read: u8,
    write: u8,
}

impl PeakHold {
    pub(crate) fn clear(&mut self) {
        self.read = 0;
        self.write = 0;
        self.next = 0;
    }

    #[inline]
    pub(crate) fn push(&mut self, peak: f64, hold: u32) -> f64 {
        let index = self.next;
        self.next = index.wrapping_add(1);
        while self.read != self.write {
            let prev = self.write.wrapping_sub(1);
            if self.peaks[prev as usize] > peak {
                break;
            }
            self.write = prev;
        }
        let pos = self.write as usize;
        self.peaks[pos] = peak;
        self.at[pos] = index;
        self.write = self.write.wrapping_add(1);
        // The window only changes after clear(), so at most one element expires.
        if index.wrapping_sub(self.at[self.read as usize]) >= hold {
            self.read = self.read.wrapping_add(1);
        }
        self.peaks[self.read as usize]
    }
}

/// # Safety
/// Caller provides two writable, separately allocated channels of at least
/// frames f64 samples with exclusive access throughout the returned borrow.
pub(crate) unsafe fn stereo_buffers<'a>(
    left: *mut f64,
    right: *mut f64,
    frames: usize,
) -> Option<(&'a mut [f64], &'a mut [f64])> {
    if left.is_null()
        || right.is_null()
        || !left.is_aligned()
        || !right.is_aligned()
        || frames == 0
        || frames > isize::MAX as usize / size_of::<f64>()
        || left.addr().abs_diff(right.addr()) < frames * size_of::<f64>()
    {
        return None;
    }
    // SAFETY: caller ensures lengths and ownership, overlap and alignment checked above.
    unsafe {
        Some((
            std::slice::from_raw_parts_mut(left, frames),
            std::slice::from_raw_parts_mut(right, frames),
        ))
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn peak_does_not_jump_when_frame_clock_wraps() {
        // SAFETY: all fields are numeric arrays or integers.
        let mut h: PeakHold = unsafe { std::mem::zeroed() };
        for win in [144, 192, 240] {
            h.clear();
            h.next = u32::MAX - 300;
            let first = h.next;
            let mut reference = Vec::new();
            for i in 0u32..2200 {
                let peak = if i < 900 {
                    f64::from(900 - i)
                } else {
                    f64::from(i * 83 % 101)
                };
                reference.push(peak);
                if reference.len() > win as usize {
                    reference.remove(0);
                }
                assert_eq!(
                    h.push(peak, win),
                    reference.iter().copied().fold(0., f64::max)
                );
            }
            assert_eq!(h.next, first.wrapping_add(2200));
        }
    }
}
