//! Selective repair after Android AudioHAL takes over the mixer. Touching a
//! healthy standby, routing or loopback switch can interrupt active playback.
//! Repeated readback of a clamped register must not cause whole-route resets.
use std::ffi::{CStr, c_char, c_void};
use std::sync::Mutex;

#[repr(C)]
pub struct Desired {
    ti: i32,
    woofer: i32,
    tweeter: i32,
    headphone: i32,
    analog: i32,
    digital: i32,
    channel: i32,
    speakers: i32,
    jack: i32,
    hdmi_mute: i32,
}

const MISSING: i32 = i32::MIN;
const CONTROLS: usize = 12;
const LOOPBACK: usize = 11;
#[derive(Clone, Copy, Default)]
struct Repair {
    seen: i32,
    want: i32,
    writes: u32,
    at: i64,
}
impl Repair {
    fn due(&mut self, seen: i32, want: i32, now: i64, critical: bool) -> bool {
        if seen == MISSING {
            return false;
        }
        if seen == want {
            self.writes = 0;
            return false;
        }
        if self.seen != seen || self.want != want || now < self.at {
            self.writes = 0;
        }
        let delay = if self.writes < 2 {
            0
        } else if critical {
            1000
        } else if self.writes == 2 {
            10_000
        } else {
            60_000
        };
        if now.saturating_sub(self.at) < delay && self.writes != 0 {
            return false;
        }
        self.seen = seen;
        self.want = want;
        self.writes = self.writes.saturating_add(1);
        self.at = now;
        true
    }
}

#[derive(Default)]
struct Recovery {
    slots: [Repair; CONTROLS],
}
trait Mixer {
    fn read(&mut self, name: &CStr) -> i32;
    fn write(&mut self, name: &CStr, level: i32) -> bool;
}

const INPUT_GAINS: [&CStr; 4] = [
    c"Loopback PGA1_setting",
    c"Loopback PGA2_setting",
    c"Loopback PGA3_setting",
    c"Loopback PGA4_setting",
];

// Only initialise a complete, uncalibrated ES7210 bank. Do not mix different
// gains in one microphone array, or overwrite a board/user calibration.
fn prepare_capture(mixer: &mut impl Mixer, chip: &str) -> i32 {
    const GAIN: i32 = 8;
    if !matches!(chip.trim(), "es7210" | "es7210_2ch" | "es7210_4ch")
        || INPUT_GAINS.iter().any(|key| mixer.read(key) != 0)
    {
        return 0;
    }
    for (i, key) in INPUT_GAINS.iter().enumerate() {
        if !mixer.write(key, GAIN) || mixer.read(key) != GAIN {
            let mut restored = true;
            for prior in INPUT_GAINS[..=i].iter().rev() {
                if mixer.read(prior) != 0 {
                    restored &= mixer.write(prior, 0) && mixer.read(prior) == 0;
                }
            }
            return if restored { -1 } else { -2 };
        }
    }
    GAIN
}

#[repr(C)]
#[derive(Default, Debug)]
pub struct Report {
    attempted: u32,
    failed: u32,
    loopback: u32,
    applied: Applied,
}
// Gain-only updates and drift repair share the same register map. In particular
// the TI crossover is on the tweeter DSP. The woofer uses its digital trim.
impl Desired {
    fn gains(&self, mut visit: impl FnMut(usize, &'static CStr, i32)) {
        if self.ti != 0 {
            visit(0, c"Woofer Analog Playback Volume", self.analog);
            visit(1, c"Tweeters Analog Playback Volume", self.analog);
            visit(2, c"Tweeters Digital Playback Volume", self.digital);
            visit(4, c"Woofer Digital Playback Volume", self.woofer);
            visit(5, c"Tweeters DSP Playback Volume", self.tweeter);
            visit(6, c"Headphone HPA Volume", self.headphone.clamp(0, 63));
        } else {
            visit(0, c"Woofer Ch1 Playback Volume", self.channel);
            visit(1, c"Woofer Ch2 Playback Volume", self.channel);
            visit(2, c"Tweeters Ch1 Playback Volume", self.channel);
            visit(3, c"Tweeters Ch2 Playback Volume", self.channel);
            visit(4, c"Woofer Master Playback Volume", self.woofer);
            visit(5, c"Tweeters Master Playback Volume", self.tweeter);
            visit(6, c"Headphone DAC Playback Volume", self.headphone);
        }
    }

    fn apply(
        &self,
        last: Applied,
        force: bool,
        mut write: impl FnMut(&CStr, i32) -> bool,
    ) -> Applied {
        // A missing jack or a failed trim must never invalidate its siblings.
        let mut result = last;
        self.gains(|index, name, value| {
            if force || last.levels[index] != value {
                result.levels[index] = if write(name, value) { value } else { -1 };
            }
        });
        result
    }
}

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Applied {
    levels: [i32; 7],
}

impl Default for Applied {
    fn default() -> Self {
        Self { levels: [-1; 7] }
    }
}

/// # Safety
/// The daemon serializes calls under the volume lock. Both pointers and the
/// hardware callback remain valid until this synchronous function returns.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_mixer_apply_gains(
    ctx: *mut c_void,
    set: Option<Write>,
    d: *const Desired,
    last: Applied,
    force: bool,
) -> Applied {
    // SAFETY: the desired state is lent by the daemon while the lock is held.
    let (Some(d), Some(set)) = (unsafe { d.as_ref() }, set) else {
        return last;
    };
    d.apply(last, force, |key, value| {
        // SAFETY: register names are static NUL-terminated strings.
        unsafe { set(ctx, key.as_ptr(), value) != 0 }
    })
}

impl Recovery {
    fn check(&mut self, m: &mut impl Mixer, d: &Desired, lb: i32, now: i64) -> Report {
        let mut report = Report::default();
        let mut check = |i: usize, name: &CStr, target: i32, safety: bool| {
            let observed = m.read(name);
            let mut applied = observed;
            if self.slots[i].due(observed, target, now, safety) {
                report.attempted |= 1 << i;
                if m.write(name, target) {
                    applied = target;
                } else {
                    report.failed |= 1 << i;
                }
            }
            if let Some(slot) = report.applied.levels.get_mut(i) {
                *slot = if applied == MISSING { -1 } else { applied };
            }
        };
        d.gains(|i, name, target| check(i, name, target, false));
        check(
            7,
            c"Woofer Master Playback Switch",
            d.speakers,
            d.speakers == 0,
        );
        check(
            8,
            c"Tweeters Master Playback Switch",
            d.speakers,
            d.speakers == 0,
        );
        if d.ti != 0 {
            check(
                9,
                c"Headphone HPA Mute Switch",
                i32::from(d.jack == 0),
                d.jack == 0,
            );
        } else {
            check(9, c"Headphone Headphone Switch", d.jack, d.jack == 0);
        }
        check(10, c"Audio hdmi-out mute", d.hdmi_mute, d.hdmi_mute != 0);
        if self.slots[LOOPBACK].due(lb, 0, now, false) {
            report.loopback = 1;
            report.attempted |= 1 << LOOPBACK;
        }
        report
    }
}

type Read = unsafe extern "C" fn(*mut c_void, *const c_char) -> i32;
type Write = unsafe extern "C" fn(*mut c_void, *const c_char, i32) -> u8;
struct Adapter {
    ctx: *mut c_void,
    get: Read,
    set: Write,
}
impl Mixer for Adapter {
    fn read(&mut self, key: &CStr) -> i32 {
        // SAFETY: the live mixer and callback are borrowed by os_mixer_repair.
        unsafe { (self.get)(self.ctx, key.as_ptr()) }
    }
    fn write(&mut self, key: &CStr, v: i32) -> bool {
        // SAFETY: the callback consumes a constant control name synchronously.
        unsafe { (self.set)(self.ctx, key.as_ptr(), v) != 0 }
    }
}

/// # Safety
/// Max owns the mixer during this synchronous call. The callbacks must not
/// unwind. No register names or callback pointers are retained.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_mixer_prepare_capture(
    ctx: *mut c_void,
    get: Option<Read>,
    set: Option<Write>,
) -> i32 {
    let (Some(get), Some(set)) = (get, set) else {
        return 0;
    };
    if ctx.is_null() {
        return 0;
    }
    let Ok(chip) = std::fs::read_to_string("/sys/bus/i2c/devices/2-0040/name") else {
        return 0;
    };
    prepare_capture(&mut Adapter { ctx, get, set }, &chip)
}

/// # Safety
/// Caller owns one mixer, its read/write functions and a valid control
/// snapshot until return. No callback may unwind or reenter this function.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_mixer_repair(
    ctx: *mut c_void,
    get: Option<Read>,
    set: Option<Write>,
    d: *const Desired,
    lb: i32,
    now: i64,
) -> Report {
    static DEVICE: Mutex<Option<Recovery>> = Mutex::new(None);
    let (Some(get), Some(set)) = (get, set) else {
        return Report::default();
    };
    if ctx.is_null() || d.is_null() {
        return Report::default();
    }
    let mut device = DEVICE.lock().unwrap_or_else(|e| e.into_inner());
    // SAFETY: d points at a read-only stack value valid for the call.
    device.get_or_insert_with(Recovery::default).check(
        &mut Adapter { ctx, get, set },
        unsafe { &*d },
        lb,
        now,
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeMap;
    #[derive(Default)]
    struct Mock {
        regs: BTreeMap<String, i32>,
        writes: Vec<(String, i32)>,
        refuse: bool,
        refuse_key: Option<String>,
    }
    impl Mixer for Mock {
        fn read(&mut self, name: &CStr) -> i32 {
            *self.regs.get(name.to_str().unwrap()).unwrap_or(&MISSING)
        }
        fn write(&mut self, name: &CStr, level: i32) -> bool {
            let key = name.to_str().unwrap().to_string();
            self.writes.push((key.clone(), level));
            if self.refuse || self.refuse_key.as_deref() == Some(&key) {
                return false;
            }
            self.regs.insert(key, level);
            true
        }
    }

    fn microphone() -> Mock {
        let mut m = Mock::default();
        for key in INPUT_GAINS {
            m.regs.insert(key.to_str().unwrap().to_string(), 0);
        }
        m
    }

    #[test]
    fn es7210_boot_and_reset_only_initialise_the_zero_bank() {
        let mut m = microphone();
        assert_eq!(prepare_capture(&mut m, "es7210_2ch\n"), 8);
        assert_eq!(m.writes.len(), 4);
        assert!(m.regs.values().all(|v| *v == 8));
        assert_eq!(prepare_capture(&mut m, "es7210"), 0);
        assert_eq!(m.writes.len(), 4);
        m.regs.values_mut().for_each(|v| *v = 0);
        assert_eq!(prepare_capture(&mut m, "es7210"), 8);
        assert_eq!(m.writes.len(), 8);
    }

    #[test]
    fn unrecognised_or_calibrated_arrays_are_untouched() {
        let mut m = microphone();
        for chip in ["", "es7210_other", "es8156", "unknown"] {
            assert_eq!(prepare_capture(&mut m, chip), 0);
        }
        let last = INPUT_GAINS[3].to_str().unwrap();
        m.regs.insert(last.to_string(), 4);
        assert_eq!(prepare_capture(&mut m, "es7210"), 0);
        m.regs.remove(last);
        assert_eq!(prepare_capture(&mut m, "es7210"), 0);
        assert!(m.writes.is_empty());
    }

    #[test]
    fn failed_pga_writes_restore_previous_channels() {
        for key in INPUT_GAINS {
            let mut m = microphone();
            m.refuse_key = Some(key.to_str().unwrap().to_string());
            assert_eq!(prepare_capture(&mut m, "es7210"), -1);
            assert!(m.regs.values().all(|v| *v == 0));
        }
    }
    fn speakers() -> Desired {
        Desired {
            ti: 0,
            woofer: 115,
            tweeter: 113,
            headphone: 80,
            analog: 12,
            digital: 207,
            channel: 194,
            speakers: 1,
            jack: 0,
            hdmi_mute: 1,
        }
    }
    #[test]
    fn wheel_turns_skip_fixed_channels_and_duplicate_indices() {
        for ti in [0, 1] {
            let mut d = speakers();
            d.ti = ti;
            let mut m = Mock::default();
            let cold = Applied::default();
            let mut last = d.apply(cold, false, |n, v| m.write(n, v));
            let all = if ti != 0 { 6 } else { 7 };
            assert_eq!(m.writes.len(), all);
            assert_eq!(last.levels[6], if ti != 0 { 63 } else { 80 });
            m.writes.clear();
            for step in 1..=100 {
                d.woofer = 115 + step;
                d.tweeter = 113 + step / 2;
                last = d.apply(last, false, |n, v| m.write(n, v));
                assert_eq!(d.apply(last, false, |_, _| panic!("duplicate write")), last);
            }
            assert_eq!(m.writes.len(), 150);
            assert!(m.writes.iter().all(|(k, _)| !k.contains("Ch")
                && !k.contains("Analog")
                && !k.contains("Switch")
                && !k.contains("Woofer DSP")));
            m.writes.clear();
            d.apply(last, true, |n, v| m.write(n, v));
            assert_eq!(m.writes.len(), all);
        }
    }

    #[test]
    fn amplifier_trim_changes_and_io_failures_are_retried_selectively() {
        let mut d = speakers();
        let empty = Applied::default();
        let last = d.apply(empty, false, |_, _| true);
        d.channel += 1;
        d.woofer += 1;
        let failed = d.apply(last, false, |n, _| !n.to_bytes().starts_with(b"Woofer"));
        assert_eq!(
            failed.levels,
            [-1, -1, d.channel, d.channel, -1, d.tweeter, d.headphone]
        );
        let mut m = Mock::default();
        let ok = d.apply(failed, false, |n, v| m.write(n, v));
        assert_eq!(m.writes.len(), 3);
        assert!(m.writes.iter().all(|(name, _)| name.starts_with("Woofer")));
        assert_eq!(ok.levels[0], d.channel);
        assert_eq!(ok.levels[4], d.woofer);
        d.apply(ok, false, |_, _| panic!("wrote a healthy gain"));
    }

    #[test]
    fn missing_jack_and_failed_trim_cannot_mask_a_speaker_repair() {
        for ti in [0, 1] {
            let mut d = speakers();
            d.ti = ti;
            let mut hw = Mock::default();
            d.gains(|i, name, target| {
                if i != 6 {
                    hw.regs.insert(
                        name.to_str().unwrap().into(),
                        target - i32::from(i == 0 || i == 4),
                    );
                }
            });
            let mut recovery = Recovery::default();
            hw.refuse = true;
            let failed = recovery.check(&mut hw, &d, MISSING, 1);
            assert_eq!(failed.failed, 0x11);
            assert_eq!(failed.applied.levels[4], d.woofer - 1);
            assert_eq!(failed.applied.levels[6], -1);
            hw.refuse = false;
            let fixed = recovery.check(&mut hw, &d, MISSING, 1200);
            assert_eq!(fixed.attempted, 0x11);
            assert_eq!(fixed.failed, 0);
            assert_eq!(fixed.applied.levels[4], d.woofer);
            hw.writes.clear();
            d.apply(fixed.applied, false, |n, v| hw.write(n, v));
            assert_eq!(hw.writes.len(), 1);
            assert!(hw.writes[0].0.starts_with("Headphone"));
        }
    }

    #[test]
    fn one_changed_gain_never_cycles_the_audio_path() {
        let mut m = Mock::default();
        for (reg, v) in [
            ("Woofer Master Playback Volume", 115),
            ("Tweeters Master Playback Volume", 113),
            ("Headphone DAC Playback Volume", 81),
            ("Audio hdmi-out mute", 1),
            ("Woofer Master Playback Switch", 1),
            ("Tweeters Master Playback Switch", 1),
            ("Tweeters Ch2 Playback Volume", 194),
        ] {
            m.regs.insert(reg.to_owned(), v);
        }
        let mut device = Recovery::default();
        let d = speakers();
        assert_eq!(device.check(&mut m, &d, 0, 1).attempted, 1 << 6);
        for n in 1..=3600 {
            assert_eq!(device.check(&mut m, &d, 0, n * 1000).attempted, 0)
        }
        assert_eq!(
            m.writes,
            [("Headphone DAC Playback Volume".to_string(), 80)]
        );
        m.regs
            .insert("Tweeters Ch2 Playback Volume".to_string(), 17);
        assert_eq!(device.check(&mut m, &d, 0, 3600001).attempted, 1 << 3);
        assert_eq!(
            m.writes[1],
            ("Tweeters Ch2 Playback Volume".to_owned(), 194)
        );
        let result = device.check(&mut m, &d, 1, 3600002);
        assert_eq!((result.attempted, result.loopback), (1 << 11, 1));
        assert_eq!(m.writes.len(), 2);
    }
    #[test]
    fn clamped_control_cannot_delay_a_mute_or_real_level_change() {
        let mut m = Mock {
            refuse: true,
            ..Mock::default()
        };
        m.regs.insert("Woofer Master Playback Volume".into(), 110);
        let mut r = Recovery::default();
        let mut d = speakers();
        for time in (0..=60_000).step_by(1000) {
            let response = r.check(&mut m, &d, MISSING, time);
            assert_eq!(response.failed, response.attempted);
            assert_eq!(response.loopback, 0)
        }
        assert_eq!(m.writes.len(), 3);
        d.speakers = 0;
        m.regs.insert("Woofer Master Playback Switch".into(), 1);
        m.refuse = false;
        assert_eq!(r.check(&mut m, &d, 0, 60_001).attempted, 1 << 7);
        assert_eq!(m.regs["Woofer Master Playback Switch"], 0);
        d.woofer = 15;
        assert_eq!(r.check(&mut m, &d, 0, 60_002).attempted, 1 << 4);
        assert_eq!(m.regs["Woofer Master Playback Volume"], 15);
        assert_eq!(r.check(&mut m, &d, 0, 60_003).attempted, 0);
        m.regs.insert("Woofer Master Playback Volume".into(), 110);
        assert_eq!(r.check(&mut m, &d, 0, 60_004).attempted, 1 << 4);
    }
    #[test]
    fn ti_mute_polarity_and_absent_controls() {
        let mut m = Mock::default();
        let mut r = Recovery::default();
        let mut d = Desired {
            ti: 1,
            headphone: 63,
            ..speakers()
        };
        assert_eq!(r.check(&mut m, &d, MISSING, 1).attempted, 0);
        for name in [
            "Woofer Digital Playback Volume",
            "Tweeters DSP Playback Volume",
            "Headphone HPA Mute Switch",
        ] {
            m.regs.insert(name.into(), 0);
        }
        assert_eq!(
            r.check(&mut m, &d, 0, 50).attempted,
            (1 << 4) | (1 << 5) | (1 << 9)
        );
        assert_eq!(m.regs["Headphone HPA Mute Switch"], 1);
        d.jack = 1;
        assert_eq!(r.check(&mut m, &d, 0, 51).attempted, 1 << 9);
        assert_eq!(m.regs["Headphone HPA Mute Switch"], 0);
        assert_eq!(m.writes.len(), 4);
    }
}
