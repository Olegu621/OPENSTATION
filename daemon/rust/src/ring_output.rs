//! Max's quasar_led_ring driver synchronously sends the entire ring over
//! I²C on any write. Only consider adjacent poses of the idle rainbow.
const BYTES: usize = 24 * 3;

/// # Safety
/// Both pointers must reference readable packed frames of `len` bytes for
/// the duration of this call. The previous frame is the last successful
/// hardware write, never an intermediate pose.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_ring_defer_rainbow(
    previous: *const u8,
    current: *const u8,
    len: usize,
    age_us: i64,
) -> bool {
    // At 50 Hz the next ordinary frame after one deferral is due at
    // 40 ms. A slower clock, a stalled worker or a lost frame must catch up.
    if len != BYTES || !(0..35_000).contains(&age_us) {
        return false;
    }
    // SAFETY: size checked above; the framebuffer worker owns both buffers.
    let (Some(old), Some(new)) = (unsafe {
        (
            previous.cast::<[u8; BYTES]>().as_ref(),
            current.cast::<[u8; BYTES]>().as_ref(),
        )
    }) else {
        return false;
    };
    // Bound the channel error to 5% of the actual peak, including at
    // night. A brightness change always goes through immediately.
    let peak = old.iter().copied().max().unwrap_or(0);
    peak > 0
        && new.iter().max() == Some(&peak)
        && old
            .iter()
            .zip(new)
            .all(|(a, b)| a.abs_diff(*b) <= peak / 20)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn defer(old: &[u8; BYTES], new: &[u8; BYTES], age: i64) -> bool {
        // SAFETY: both arrays have exactly BYTES elements.
        unsafe { os_ring_defer_rainbow(old.as_ptr(), new.as_ptr(), BYTES, age) }
    }

    #[test]
    fn changes_accumulate_from_the_displayed_frame() {
        let mut old = [4; BYTES];
        old[0] = 81;
        let mut new = old;
        new[71] += 3;
        assert!(defer(&old, &new, 20_000));
        assert!(!defer(&old, &new, 40_000));
        new[71] += 2;
        assert!(!defer(&old, &new, 28_000));
        assert!(!defer(&new, &old, 28_000));
    }

    #[test]
    fn dimming_invalid_buffers_and_stalls_are_never_filtered() {
        let mut a = [0; BYTES];
        a[0] = 81;
        let mut b = a;
        b[0] -= 1;
        assert!(!defer(&a, &b, 20_000));
        assert!(!defer(&a, &[0; BYTES], 20_000));
        assert!(!defer(&a, &a, -1));
        assert!(!defer(&a, &a, 35_000));
        // SAFETY: null indicates missing history, short buffers are rejected.
        unsafe {
            assert!(!os_ring_defer_rainbow(
                std::ptr::null(),
                a.as_ptr(),
                BYTES,
                1
            ));
            assert!(!os_ring_defer_rainbow(a.as_ptr(), a.as_ptr(), BYTES - 1, 1));
        }
    }
}
