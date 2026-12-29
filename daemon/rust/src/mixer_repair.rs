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

#[repr(C)]
#[derive(Default, Debug)]
pub struct Report {
    attempted: u32,
    failed: u32,
    loopback: u32,
}
impl Recovery {
    fn check(&mut self, m: &mut impl Mixer, d: &Desired, lb: i32, now: i64) -> Report {
        let mut report = Report::default();
        let mut check = |i: usize, name: &CStr, target: i32, safety: bool| {
            let observed = m.read(name);
            if self.slots[i].due(observed, target, now, safety) {
                report.attempted |= 1 << i;
                if !m.write(name, target) {
                    report.failed |= 1 << i
                }
            }
        };
        if d.ti != 0 {
            check(0, c"Woofer Analog Playback Volume", d.analog, false);
            check(1, c"Tweeters Analog Playback Volume", d.analog, false);
            check(2, c"Tweeters Digital Playback Volume", d.digital, false);
            check(4, c"Woofer Digital Playback Volume", d.woofer, false);
            check(5, c"Tweeters DSP Playback Volume", d.tweeter, false);
            check(6, c"Headphone HPA Volume", d.headphone, false);
        } else {
            check(0, c"Woofer Ch1 Playback Volume", d.channel, false);
            check(1, c"Woofer Ch2 Playback Volume", d.channel, false);
            check(2, c"Tweeters Ch1 Playback Volume", d.channel, false);
            check(3, c"Tweeters Ch2 Playback Volume", d.channel, false);
            check(4, c"Woofer Master Playback Volume", d.woofer, false);
            check(5, c"Tweeters Master Playback Volume", d.tweeter, false);
            check(6, c"Headphone DAC Playback Volume", d.headphone, false);
        }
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
    }
    impl Mixer for Mock {
        fn read(&mut self, name: &CStr) -> i32 {
            *self.regs.get(name.to_str().unwrap()).unwrap_or(&MISSING)
        }
        fn write(&mut self, name: &CStr, level: i32) -> bool {
            let key = name.to_str().unwrap().to_string();
            self.writes.push((key.clone(), level));
            if self.refuse {
                return false;
            }
            self.regs.insert(key, level);
            true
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
