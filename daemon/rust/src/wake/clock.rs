//! Sherpa's streaming keyword result is relative to the current decoder
//! segment. ResetKeywordStream and the internal trailing-blank reset both
//! clear the decoder offset without rewinding the submitted input samples.
use super::Bytes;
use crate::gate::ADDRESS_LIMIT_MS;

// The station's ru-vosk-small transducer advances by 16 output frames per
// decode, each spanning 40 ms. A 160 ms right context is already submitted.
// Matches surface on the second blank (num_trailing_blanks = 1).
const SHIFT: i32 = 640;
const RIGHT: i32 = 160;
const FRAME: i32 = 40;

/// A two-syllable word with its first token on chunk zero can lose its
/// onset. Never apply this to older timestamps or to just one frame.
pub(super) fn clipped_start(age: usize, last: usize) -> bool {
    age == (SHIFT + RIGHT) as usize
        && (2..=7).contains(&(age.saturating_sub(last) / FRAME as usize))
}

fn age(submitted: usize, first: f32, last: f32, local: bool) -> Option<i32> {
    if !first.is_finite() || first < 0. || first > submitted as f32 / 16000. {
        return None;
    }
    let input = i32::try_from(submitted / 16).ok()?;
    if !local {
        // Keep the address policy, including legacy fractional truncation.
        return Some(input - (first * 1000.) as i32);
    }
    if !last.is_finite() || last < first || last > submitted as f32 / 16000. {
        return None;
    }
    let start = (first * 1000.).round() as i32;
    let end = (last * 1000.).round() as i32;
    let direct = input - start;
    if input - end < RIGHT + SHIFT + 3 * FRAME {
        return Some(direct);
    }
    // A reset can only discard complete chunks. Locate the one containing
    // the final token + two blanks, then move both tokens together. Never
    // shorten a multi-second match or wrap it into the acceptance window.
    if input % SHIFT != RIGHT || end % FRAME != 0 || start % FRAME != 0 {
        return None;
    }
    let complete = end.checked_add(2 * FRAME)?;
    let segment = (complete / SHIFT + 1)
        .checked_mul(SHIFT)?
        .checked_add(RIGHT)?;
    (segment <= input).then_some(segment - start)
}

// The descriptor for stock volume changes is carried in the same 24
// reserved bits as the other labels' age. Two 12-bit millisecond counts
// cover the full foreground window. Ordinary addresses retain their age.
const MASK: i32 = 0xfff;
pub(super) fn volume_window(packed: usize) -> (usize, usize) {
    (packed & MASK as usize, packed >> 12)
}
fn result(submitted: usize, word: &[u8], base: f32, stamps: &[f32]) -> Option<i32> {
    let first = base + stamps.first()?;
    let last = base + stamps.last()?;
    let offset = age(
        submitted,
        first,
        last,
        word.starts_with(b"os_ic_") || word.starts_with(b"music_"),
    );
    // The three tokens of "а ли са" can follow a silent reset while the
    // input counter is still running. Only repair an otherwise unusable age.
    // Leave custom graphs, malformed timestamps and long matches alone.
    if word == "алиса".as_bytes()
        && stamps.len() == 3
        && offset.is_some_and(|ms| ms > ADDRESS_LIMIT_MS)
        && (first..=last).contains(&(base + stamps[1]))
    {
        return age(submitted, first, last, true)
            .filter(|ms| (1..=ADDRESS_LIMIT_MS).contains(ms))
            .or(offset);
    }
    if !matches!(
        word,
        b"music_quieter" | b"music_louder" | b"music_quieter_long" | b"music_louder_long"
    ) {
        return offset;
    }
    let Some(start @ 1..=2400) = offset else {
        return Some(MASK);
    };
    let end = start - ((last - first) * 1000.).round() as i32;
    if !(1..=start).contains(&end) {
        return Some(MASK);
    }
    let mut onset = start;
    // At chunk boundaries the first phoneme can land on the previous
    // blank. Corroborate it with the next token in multi-syllable commands.
    if stamps.len() >= 6 {
        let next = base + stamps[1];
        if !next.is_finite() || next < first || next > last {
            return Some(MASK);
        }
        let following = start - ((next - first) * 1000.).round() as i32;
        onset = onset.min(following + 192);
    }
    Some(onset | (end << 12))
}

/// # Safety
/// Caller lends the decoded label and the matching array of count token
/// timestamps, if present, only until the Sherpa result is released.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_result_age(
    submitted: usize,
    label: Bytes,
    base: f32,
    stamps: *const f32,
    count: i32,
) -> i32 {
    if stamps.is_null() || !(1..=4096).contains(&count) {
        return -1;
    }
    // SAFETY: both buffers belong to the same live result.
    let (word, times) = unsafe {
        (
            label.read(),
            std::slice::from_raw_parts(stamps, count as usize),
        )
    };
    result(submitted, word, base, times).unwrap_or(-1)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn late_alice_after_decoder_reset_uses_the_current_speech_not_old_audio() {
        let name = "алиса".as_bytes();
        let first = [0., 0.08, 0.24];
        assert_eq!(result(2720 * 16, name, 0., &first), Some(800));
        assert_eq!(result(2720 * 16, name, 0.04, &first), Some(760));
        assert_eq!(result(4000 * 16, name, 0., &[0., 0.24, 0.48]), Some(800));
        // A genuine long utterance, or an unknown graph, keeps its old age.
        assert_eq!(result(2080 * 16, name, 0., &[0., 0.6, 1.4]), Some(2080));
        assert_eq!(result(1440 * 16, name, 0., &first), Some(1440));
        assert_eq!(result(2720 * 16, b"custom", 0., &first), Some(2720));
        assert_eq!(result(2720 * 16, name, 0., &[0., 0.24]), Some(2720));
        for bad in [[0., 0.28, 0.24], [0., f32::NAN, 0.24], [0., 0.12, 0.25]] {
            assert_eq!(result(2720 * 16, name, 0., &bad), Some(2720));
        }
        assert_eq!(result(2721 * 16, name, 0., &first), Some(2721));
    }

    #[test]
    fn volume_only_combines_two_edges_and_checks_the_second_timestamp() {
        let word = b"music_quieter_long";
        let t = [0., 0.64, 0.68, 0.72, 0.84, 1.04, 1.12];
        let packed = result(20000 * 16, word, 0., &t).unwrap();
        assert_eq!(volume_window(packed as usize), (992, 320));
        assert_eq!(result(20000 * 16, b"music_prev", 0., &t), Some(1440));
        assert_eq!(result(20000 * 16, b"os_ic_00000042", 0., &t), Some(1440));
        assert_eq!(result(20000 * 16, b"alice", 0., &t), Some(20000));
        for next in [-0.1, 1.3, f32::NAN] {
            let mut bad = t;
            bad[1] = next;
            assert_eq!(result(20000 * 16, word, 0., &bad), Some(MASK));
        }
    }

    #[test]
    fn decoder_resets_do_not_age_the_next_utterance() {
        for (input, a, b, ms) in [
            (2080, 0., 1.44, 2080),
            (5280, 1.28, 2.60, 2080),
            (9120, 0., 1.52, 2080),
            (14880, 1.28, 2.44, 1440),
            (23840, 0., 0.88, 1440),
            (27040, 1.28, 2.64, 2080),
            (29600, 1.28, 2.40, 1440),
        ] {
            assert_eq!(age(input * 16, a, b, true), Some(ms));
            assert_eq!(age((input + 640 * 8) * 16, a, b, true), Some(ms));
        }
        assert_eq!(age(9120 * 16, 0., 1.52, false), Some(9120));
    }
    #[test]
    fn a_keyword_may_straddle_the_last_blank_of_a_chunk() {
        assert_eq!(age(5280 * 16, 0.64, 1.20, true), Some(1440));
        assert_eq!(age(5280 * 16, 0.64, 1.16, true), Some(800));
        assert!(age(5280 * 16, 0., 3.2, true).unwrap() > 2400);
        for (a, b) in [
            (-0.1, 0.),
            (1., 0.9),
            (5., 5.8),
            (f32::NAN, 1.),
            (1., f32::INFINITY),
        ] {
            assert!(age(5280 * 16, a, b, true).is_none());
        }
        assert_eq!(age(5400 * 16, 0.64, 1.20, true), None);
        assert_eq!(age(5280 * 16, 0.64, 1.21, true), None);
    }
}
