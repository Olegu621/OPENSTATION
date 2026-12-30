//! Resolve speech volume once per utterance. Both providers use the same
//! calibrated speaker curve. No change to the amplifier or music volume.
#[derive(Clone, Copy, Debug)]
#[repr(C)]
pub struct SpeechGain {
    gain: f64,
    delta_db: f64,
    target: i32,
    system: i32,
    offset: i32,
    mode: u32,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_speech_gain(
    system: i32,
    night_cap: i32,
    fixed: i32,
    minimum: i32,
    offset: i32,
    protected: bool,
    speaker_reg: extern "C" fn(i32) -> i32,
) -> SpeechGain {
    let system = system.clamp(1, 100);
    let offset = offset.clamp(-20, 30);
    let mut result = SpeechGain {
        gain: 1.0,
        delta_db: 0.0,
        target: 0,
        system,
        offset,
        mode: 0,
    };
    if protected {
        return result;
    }
    // An explicitly fixed voice has priority, as in direct mode. The night
    // cap restricts upward relative adjustments, never lowers existing audio.
    let target = if fixed > 0 {
        result.mode = 1;
        fixed.min(100)
    } else {
        let cap = night_cap.clamp(system, 100);
        let candidate = (system + offset).clamp(1, cap);
        let floor = minimum.clamp(0, cap);
        if minimum > candidate {
            result.mode = if offset == 0 { 2 } else { 4 };
        } else if offset != 0 {
            result.mode = 3;
        }
        candidate.max(floor)
    };
    if fixed > 0 || target != system {
        result.target = target;
        let steps = f64::from(speaker_reg(target)) - f64::from(speaker_reg(system));
        result.delta_db = steps * 0.5;
        result.gain = 10_f64.powf(result.delta_db / 20.).clamp(0.15, 4.);
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    // One register step per percent between 20 and 50 percent on Max.
    extern "C" fn curve(pct: i32) -> i32 {
        pct + 165
    }

    #[test]
    fn speech_controls_do_not_escalate_unrelated_sound() {
        for system in 0..=100 {
            let mute = os_speech_gain(system, 80, 90, 50, 20, true, curve);
            let default = os_speech_gain(system, 80, 0, 0, 0, false, curve);
            assert_eq!((mute.gain, mute.target), (1., 0));
            assert_eq!((default.gain, default.target), (1., 0));
        }
    }

    #[test]
    fn offset_floor_and_fixed_follow_the_direct_profile() {
        let plus_ten = os_speech_gain(30, 100, 0, 0, 10, false, curve);
        assert_eq!(
            (plus_ten.target, plus_ten.delta_db, plus_ten.mode),
            (40, 5., 3)
        );
        assert!((plus_ten.gain - 1.77827941).abs() < 1e-7);
        let fixed = os_speech_gain(30, 20, 35, 40, -10, false, curve);
        assert_eq!((fixed.target, fixed.mode), (35, 1));
        let floor = os_speech_gain(30, 35, 0, 45, -10, false, curve);
        assert_eq!((floor.target, floor.mode), (35, 4));
        assert_eq!(os_speech_gain(30, 35, 0, 40, 0, false, curve).mode, 2);
        let negative = os_speech_gain(40, 25, 0, 0, -10, false, curve);
        assert_eq!(negative.target, 30);
        assert_eq!(os_speech_gain(30, 25, 0, 60, 10, false, curve).gain, 1.);
    }

    #[test]
    fn all_settings_bounded_even_for_out_of_range_input() {
        for p in [i32::MIN, 0, 1, 30, 100, i32::MAX] {
            for q in [i32::MIN, 0, 28, 100, i32::MAX] {
                for off in [i32::MIN, -10, 0, 7, 30, i32::MAX] {
                    let r = os_speech_gain(p, q, 0, q, off, false, curve);
                    assert!((0.15..=4.).contains(&r.gain));
                    assert!((1..=100).contains(&r.system));
                    assert!((0..=r.system.max(q.min(100))).contains(&r.target));
                }
            }
        }
        assert_eq!(os_speech_gain(1, 100, 100, 0, 0, false, curve).gain, 4.);
        assert_eq!(os_speech_gain(100, 100, 1, 0, 0, false, curve).gain, 0.15);
    }
}
