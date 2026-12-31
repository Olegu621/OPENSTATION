//! Budget for a single queue wait before writing silence to a blocking output.
//! Playback consumes 48 frames/ms. Waiting the entire step before every blocking
//! write steadily drains the FIFO when a streamed reply pauses. Reserve four
//! fifths for the write, mixing and scheduling. Room packets get their existing
//! jitter allowance once, until the first gap, to avoid inserting extra audio.
#[unsafe(no_mangle)]
pub extern "C" fn os_playback_gap_wait_ms(step_frames_48k: u32, clocked: bool) -> u32 {
    if clocked {
        return 90;
    }
    (step_frames_48k / (48 * 5)).clamp(1, 10)
}

/// Max's default shared output holds just two 1026-frame bursts. Two extra
/// mixer periods add ~43 ms of slack without changing synchronized streams.
/// A reopened stream retries with the HAL default if this hint was rejected.
#[unsafe(no_mangle)]
pub extern "C" fn os_playback_capacity(max: bool, synchronized: bool, retry: bool) -> i32 {
    if max && !synchronized && !retry {
        4096
    } else {
        0
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spare_period_only_for_unsynchronized_max_first_open() {
        assert_eq!(os_playback_capacity(true, false, false), 4096);
        assert_eq!(os_playback_capacity(true, true, false), 0);
        assert_eq!(os_playback_capacity(true, false, true), 0);
        assert_eq!(os_playback_capacity(false, false, false), 0);
    }

    #[test]
    fn blocking_output_keeps_headroom_between_chunks() {
        for (frames, wait) in [
            (0, 1),
            (240, 1),
            (480, 2),
            (512, 2),
            (960, 4),
            (1024, 4),
            (u32::MAX, 10),
        ] {
            assert_eq!(os_playback_gap_wait_ms(frames, false), wait);
            assert_eq!(os_playback_gap_wait_ms(frames, true), 90);
        }
        // Every supported ALSA period and the Android 10 ms output step.
        for frames in 240..=4096 {
            let wait = os_playback_gap_wait_ms(frames, false);
            assert!((1..=10).contains(&wait));
            assert!(wait * 48 * 5 <= frames);
        }
    }
}
