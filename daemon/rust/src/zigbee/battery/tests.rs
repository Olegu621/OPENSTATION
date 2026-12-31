use super::*;

const T1: &[u8] = b"lumi.magnet.agl02";
const WEATHER: &[u8] = b"lumi.weather";

#[test]
fn t1_follows_the_curve_and_other_models_keep_their_scale() {
    for (mv, pct) in [
        (0, 0),
        (2000, 0),
        (2100, 0),
        (2200, 2),
        (2300, 4),
        (2400, 5),
        (2500, 8),
        (2600, 12),
        (2700, 16),
        (2800, 27),
        (2900, 42),
        (2950, 71),
        (3000, 100),
        (3300, 100),
        (u32::MAX, 100),
    ] {
        assert_eq!(percent(T1, mv), pct, "{mv} mV");
        assert_eq!(percent(b"lumi.sensor_ht.agl02", mv), pct, "{mv} mV");
    }
    for mv in 2000..3300 {
        assert!(coin_cell(mv) <= coin_cell(mv + 1));
    }
    for model in [
        WEATHER,
        b"lumi.magnet.acn001",
        b"",
        b".agl02",
        b"other.agl02",
    ] {
        for (mv, pct) in [
            (2000, 0),
            (2850, 0),
            (2851, 1),
            (2925, 50),
            (2985, 90),
            (3000, 100),
            (3577, 100),
        ] {
            assert_eq!(percent(model, mv), pct, "{mv} mV");
        }
    }
}

#[test]
fn rounded_voltage_waits_until_the_exact_one_is_a_day_old() {
    let r = |percent, exact| Reading {
        percent,
        accept: true,
        exact,
    };
    assert_eq!(reading(T1, true, 0xfcc0, 2925, -1, false), r(57, true));
    assert_eq!(reading(T1, true, 0, 2925, 5, false), r(57, true));
    assert_eq!(reading(T1, true, 1, 2800, -1, false), r(27, false));
    assert_eq!(reading(T1, true, 1, 2800, 0, false), REJECTED);
    assert_eq!(reading(T1, true, 1, 2800, DAY_MS - 1, false), REJECTED);
    assert_eq!(reading(T1, true, 1, 2800, DAY_MS, false), r(27, false));
    for mv in [0, 1999, 3701] {
        assert_eq!(reading(T1, true, 1, mv, -1, false), REJECTED);
    }
}

#[test]
fn percentage_of_the_device_itself_is_never_replaced() {
    assert_eq!(reading(T1, true, 1, 2900, -1, true).percent, -1);
    // Other vendors count it themselves. The model may not be known yet.
    for (model, sleepy) in [(&b"TS0203"[..], true), (b"", true), (b"lumi.plug", false)] {
        let r = reading(model, sleepy, 1, 2800, -1, false);
        assert!(r.accept && !r.exact && r.percent == -1);
    }
    assert_eq!(reading(b"", true, 0xfcc0, 2925, -1, false).percent, 50);
}

#[test]
fn requests_slow_down_but_never_stop() {
    let mut s = Schedule::default();
    let mut now = 1000;
    for i in 1..=40 {
        s = os_zb_battery_schedule(s, now, false, 2);
        assert_eq!((s.attempts, s.action), (i, ASK));
        let pause = if i <= 10 { 60_000 } else { 1_800_000 };
        assert_eq!(s.due_ms, now + pause);
        assert_eq!(
            os_zb_battery_schedule(s, s.due_ms - 1, false, 0).action,
            IDLE
        );
        now = s.due_ms;
    }
    // An answer is good for a day, the requests still in the queue are not.
    let known = os_zb_battery_schedule(s, now, true, 2);
    assert_eq!(
        (known.attempts, known.action, known.due_ms),
        (0, CANCEL, now + DAY_MS)
    );
    assert_eq!(
        os_zb_battery_schedule(known, now + 1, false, 0).action,
        IDLE
    );
    assert_eq!(
        os_zb_battery_schedule(known, now + DAY_MS, false, 0).action,
        ASK
    );
}

#[test]
fn second_request_is_not_pushed_back_for_ever() {
    let s = os_zb_battery_schedule(Schedule::default(), 0, false, 0);
    assert_eq!(os_zb_battery_schedule(s, 1, false, 2).action, MOVE_BACK);
    assert_eq!(os_zb_battery_schedule(s, 1, false, 1).action, IDLE);
    assert_eq!(os_zb_battery_schedule(s, 1, false, 0).action, IDLE);
}

#[test]
fn only_aqara_devices_see_an_aqara_coordinator() {
    assert_eq!(os_zb_coordinator_code(0x54ef_4410_00eb_1f3a), 0x115f);
    assert_eq!(os_zb_coordinator_code(0x04cf_8cdf_3c00_0001), 0x115f);
    assert_eq!(os_zb_coordinator_code(0x0015_8d00_08ce_c907), 0);
    assert_eq!(os_zb_coordinator_code(0), 0);
}

#[test]
fn raw_log_takes_private_data_and_battery_state_only() {
    let list = [0x1c, 0x5f, 0x11, 1, 0x0a, 0xf7, 0, 0x41, 2, 0x17, 0x20];
    assert_eq!(raw_attribute(0xfcc0, &list), Some(0xf7));
    for end in 0..7 {
        assert_eq!(raw_attribute(0xfcc0, &list[..end]), None);
    }
    assert_eq!(
        raw_attribute(0, &[0x18, 1, 0x0a, 1, 0xff, 0x42, 0]),
        Some(0xff01)
    );
    assert_eq!(raw_attribute(1, &[0x18, 1, 1, 0x20, 0, 0x86]), Some(0x20));
    assert_eq!(raw_attribute(6, &[0x18, 1, 0x0a, 0, 0, 0x10, 1]), None);
    assert_eq!(raw_attribute(0, &[0x18, 1, 0x0a, 5, 0, 0x42, 0]), None);
    // A cluster command and a write response.
    assert_eq!(
        raw_attribute(0xfcc0, &[0x1d, 0x5f, 0x11, 1, 0x0a, 0, 0]),
        None
    );
    assert_eq!(raw_attribute(0xfcc0, &[0x18, 1, 4, 0, 0]), None);
}
