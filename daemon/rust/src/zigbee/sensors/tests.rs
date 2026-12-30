use super::*;
use std::ffi::CStr;

#[test]
fn aqara_measured_battery_and_unrelated_packets() {
    // Voltage, RSSI, LQI, temperature, humidity, pressure from lumi.weather.
    let bytes = [
        26, 0x01, 0x21, 0xa9, 0x0b, 0x04, 0x21, 0xa8, 0x13, 0x05, 0x21, 9, 0, 0x64, 0x29, 0x5d, 9,
        0x65, 0x21, 0x10, 0x11, 0x66, 0x2b, 0x6a, 0x87, 1, 0,
    ];
    for (cluster, id) in [(0, 0xff01), (0, 0xf7), (0xfcc0, 0xf7)] {
        for ty in [0x41, 0x42] {
            for mfg in [0x115f, -1] {
                assert_eq!(aqara(cluster, id, ty, mfg, &bytes), Some(90));
                for end in 0..bytes.len() {
                    assert_eq!(aqara(cluster, id, ty, mfg, &bytes[..end]), None);
                }
            }
        }
        assert_eq!(aqara(cluster, id, 0x42, 0xabcd, &bytes), None);
        assert_eq!(aqara(cluster, id, 0x21, 0x115f, &bytes), None);
    }
    assert_eq!(aqara(6, 0xff01, 0x42, -1, &bytes), None);
    assert_eq!(aqara(0xfcc0, 0xff01, 0x42, -1, &bytes), None);
    assert_eq!(
        aqara(0, 0xf7, 0x41, -1, &[4, 1, 0x21, 0x6d, 0x0b]),
        Some(50)
    );
    for (mv, pct) in [
        (2000, 0),
        (2850, 0),
        (2851, 1),
        (2925, 50),
        (3000, 100),
        (3577, 100),
    ] {
        assert_eq!(os_zb_battery_pct(mv), pct);
    }
}

#[test]
fn tag_parser_respects_zcl_boundaries() {
    assert_eq!(
        battery_mv(&[7, 0x28, 6, 2, 0x21, 0, 1, 1, 0x21, 0xb8, 0x0b]),
        Some(3000)
    );
    // A fake voltage tag inside a string must not count.
    let raw = [
        4, 0x42, 4, 1, 0x21, 0x6d, 0x0b, 8, 0x28, 4, 1, 0x21, 0xb8, 0x0b,
    ];
    for end in 0..raw.len() {
        assert_eq!(battery_mv(&raw[..end]), None);
    }
    assert_eq!(battery_mv(&raw), Some(3000));
    for raw in [
        &[1, 0x21, 0, 0][..],
        &[1, 0x21, 0xff, 0xff],
        &[1, 0x29, 0x6d, 0x0b],
        &[7, 0x53, 1, 0x21, 0x6d, 0x0b],
        &[7, 0x41, 0xff, 1, 0x21, 0x6d, 0x0b],
    ] {
        assert_eq!(battery_mv(raw), None);
    }
    for ty in 0..=255 {
        for cut in 0..=10 {
            let raw = [3, ty, 255, 255, 255, 255, 255, 255, 255, 255];
            assert_eq!(battery_mv(&raw[..cut]), None);
        }
    }
}

#[test]
fn battery_exclusion_is_local_to_aqara_lists() {
    let mains = profile(b"lumi.plug", -1, false, false);
    for cluster in [0, 0xfcc0] {
        assert!(adjust(mains, cluster, true, b"battery", false).drop);
        assert!(!adjust(mains, cluster, false, b"battery", false).drop);
    }
    assert!(!adjust(mains, 1, true, b"battery", false).drop);
}

#[test]
fn ms01_is_motion_and_real_thermostats_keep_their_setpoints() {
    let motion = profile(b"MS01", -1, true, false);
    let unknown = profile(b"any", -1, true, false);
    assert!(motion.motion);
    assert!(unknown.sensor && unknown.info.is_null());
    let contact = adjust(motion, 0x500, false, b"contact", false);
    assert!(contact.value && !contact.drop);
    assert_eq!(unsafe { CStr::from_ptr(contact.rename) }, c"occupancy");
    for key in [&b"on"[..], b"target_temp", b"cool_setpoint", b"hvac_mode"] {
        for p in [motion, unknown] {
            assert!(adjust(p, 0xef00, false, key, false).drop);
        }
        for p in [
            profile(b"TS0601", -1, false, false),
            profile(b"hybrid", 13, true, true),
        ] {
            assert!(!p.sensor);
            assert!(!adjust(p, 0xef00, false, key, false).drop);
        }
    }
    let old = Signals {
        has_contact: true,
        contact: false,
        has_on: true,
        on: true,
        ..Signals::default()
    };
    let corrected = os_zb_signals(motion, old, false);
    assert!(corrected.motion && corrected.has_motion);
    assert!(!corrected.has_contact && !corrected.has_on);
    assert!(!profile(b"MS01", CONTACT, true, false).motion);
}

#[test]
fn reported_zone_overrides_the_magnet_hint_even_when_onoff_arrives_late() {
    let open = Signals {
        has_on: true,
        on: true,
        ..Signals::default()
    };
    for kind in [MOTION, WATER, 0x1234] {
        let p = profile(T1, kind, true, false);
        assert!(!p.magnet);
        assert!(adjust(p, 6, false, b"on", true).rename.is_null());
        assert!(!os_zb_signals(p, open, true).has_contact);
    }
    let p = profile(T1, MOTION, true, false);
    let old = Signals {
        has_contact: true,
        contact: false,
        ..open
    };
    let s = os_zb_signals(p, old, true);
    assert!(s.motion && s.has_motion && !s.has_contact && !s.has_on);
    assert!(profile(T1, CONTACT, true, false).magnet);
}

#[test]
fn t1_and_leak_keep_the_local_contact_semantics() {
    let magnet = profile(T1, -1, false, false);
    assert!(magnet.sensor && magnet.magnet);
    for opened in [false, true] {
        let c = adjust(magnet, 6, false, b"on", opened);
        assert!(!c.drop);
        assert_eq!(unsafe { CStr::from_ptr(c.rename) }, c"contact");
        assert_ne!(c.value, opened);
        let old = Signals {
            has_on: true,
            on: opened,
            ..Signals::default()
        };
        let result = os_zb_signals(magnet, old, true);
        assert!(result.has_contact && !result.has_on);
        assert_ne!(result.contact, opened);
    }
    let leak = profile(b"TS0207", -1, true, false);
    assert!(leak.sensor && leak.auxiliary_alarm);
    assert!(!profile(b"TS0207", -1, false, false).sensor);
    assert!(adjust(leak, 0x500, false, b"contact", true).value);
}

#[test]
fn all_ias_discovery_templates_are_bounded_and_preserve_missing_values() {
    for zone in &ZONES {
        assert_eq!(
            profile(b"other", zone.id, true, false).info,
            std::ptr::from_ref(zone)
        );
        let key = CStr::from_bytes_until_nul(&zone.key)
            .unwrap()
            .to_str()
            .unwrap();
        let tpl = CStr::from_bytes_until_nul(&zone.template)
            .unwrap()
            .to_str()
            .unwrap();
        assert!(tpl.starts_with(&format!("{{% if value_json.{key} is defined %}}")));
        assert!(tpl.ends_with("{% endif %}"));
        assert_eq!(tpl.contains("'OFF' if"), zone.id == CONTACT);
    }
    for bad in [i32::MIN, -1, 65535, i32::MAX] {
        assert_eq!(os_zb_zone_type(bad), -1);
    }
}

#[test]
fn awake_probe_respects_pending_join_slow_reports_and_limits() {
    let probe = Probe::default();
    let mut p = os_zb_probe(probe, 100, false, true, true, 3, 1);
    assert_eq!((p.attempts, p.request, p.endpoint), (0, 0, 3));
    for i in 0..5 {
        let now = 100 + i * 600_000;
        p = os_zb_probe(p, now, false, true, false, 0, 1);
        assert_eq!((p.attempts, p.request), ((i + 1) as u32, 3));
        p = os_zb_probe(p, now + 599_999, false, true, false, 0, 1);
        assert_eq!(p.request, 0);
    }
    assert_eq!(
        os_zb_probe(p, 8_000_000, false, true, false, 2, 1).request,
        0
    );
    assert_eq!(os_zb_probe(probe, 0, true, true, false, 2, 1).request, 0);
    assert_eq!(os_zb_probe(probe, 0, false, false, false, 1, 1).request, 0);
    assert_eq!(os_zb_probe(probe, 0, false, true, false, 0, 0).request, 0);
}
