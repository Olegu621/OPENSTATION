use super::abi::{os_relay_count, os_relay_id, os_relay_report, os_relay_resolve};
use super::*;
use std::ffi::c_void;

#[test]
fn missing_uart_retries_slowly_after_the_hotplug_window() {
    use super::abi::os_zigbee_probe_delay_ms as delay;
    for expected in [false, true] {
        assert_eq!(delay(0, expected), 2500);
        assert_eq!(delay(89_999, expected), 2500);
    }
    for elapsed in [90_000, u64::MAX] {
        assert_eq!(delay(elapsed, true), 12_000);
        assert_eq!(delay(elapsed, false), 30_000);
    }
}

const TWO: (&[u8], &[u8]) = (b"TS0012", b"_TZ3000_jl7qyupf");
const HOBEIAN: (&[u8], &[u8]) = (b"ZG-302Z2", b"HOBEIAN");
const THREE: (&[u8], &[u8]) = (b"TS0013", b"_TZ3000_teuxbx4c");
const SWITCH: u64 = 0x1234;
const SECOND: u64 = 0x0200_0000_0000_1236;
const THIRD: u64 = 0x0200_0000_0000_1237;
const FOURTH: u64 = 0x0200_0000_0000_1230;

#[test]
fn profiles_are_exact_and_unlisted_switches_stay_single() {
    for ((m, v), expected) in [(TWO, 2), (HOBEIAN, 2), (THREE, 3)] {
        assert_eq!(
            unsafe { os_relay_count(m.as_ptr(), m.len(), v.as_ptr(), v.len()) },
            expected
        );
        assert_eq!(count(m, b"unknown"), 1);
        assert_eq!(count(b"TS0011", v), 1);
        assert_eq!(count(m, &v[1..]), 1);
        assert_eq!(count(m, &[v, &[0]].concat()), 1);
        assert_eq!(
            unsafe { os_relay_count(m.as_ptr(), m.len(), std::ptr::null(), v.len()) },
            1
        );
        assert_eq!(
            unsafe { os_relay_count(m.as_ptr(), usize::MAX, v.as_ptr(), v.len()) },
            1
        );
    }
}

#[test]
fn the_model_of_a_tuya_switch_tells_the_number_of_outputs() {
    for vendor in [&b"_TZ3000_5gey1ohx"[..], b"_TZ3000_nPGIPl5D"] {
        for (model, expected) in [
            (&b"TS0001"[..], 1),
            (b"TS0002", 2),
            (b"TS0003", 3),
            (b"TS0004", 4),
            (b"TS0011", 1),
            (b"TS0012", 2),
            (b"TS0013", 3),
            (b"TS0014", 4),
            (b"TS0044", 1), // a remote
            (b"TS0002 ", 1),
        ] {
            assert_eq!(count(model, vendor), expected);
        }
    }
    for other in [
        &b"_TZ3000_"[..],
        b"_TZ3000_5gey1oh",
        b"_TZ3000_5gey1oh ",
        b"_TZE200_5gey1ohx",
        b"",
    ] {
        assert_eq!(count(b"TS0002", other), 1);
    }
}

#[test]
fn physical_and_virtual_ids_are_stable_across_upgrade() {
    for (ep, id) in [(1, SWITCH), (2, SECOND), (3, THIRD), (4, FOURTH)] {
        assert_eq!(os_relay_id(SWITCH, ep), id);
        assert_eq!(os_relay_id(id, ep), SWITCH);
        for n in 1..=4 {
            let mut reads = 0;
            let resolved = resolve(id, |i| {
                reads += 1;
                if i == SWITCH { n } else { 0 }
            });
            assert_eq!(resolved, if n >= ep { ep } else { 0 });
            assert!(reads <= 4);
        }
    }
}

#[test]
fn real_device_wins_and_ambiguous_secondaries_are_not_addressable() {
    let count = |id| {
        if id == SWITCH || id == SWITCH + 1 {
            3
        } else {
            0
        }
    };
    for id in [SECOND, THIRD] {
        assert_eq!(resolve(id, count), 0);
        assert_eq!(resolve(id, |key| if key == id { 1 } else { count(key) }), 1);
    }
    // Adjacent two-gang devices are not ambiguous. Neither has a third output.
    unsafe extern "C" fn lookup(_: *const c_void, id: u64) -> u32 {
        if id == SWITCH || id == SWITCH + 1 {
            2
        } else {
            0
        }
    }
    for id in [SECOND, THIRD] {
        assert_eq!(
            unsafe { os_relay_resolve(id, (&SWITCH as *const u64).cast(), Some(lookup)) },
            2
        );
        assert_eq!(
            unsafe { os_relay_resolve(id, std::ptr::null(), Some(lookup)) },
            0
        );
        assert_eq!(unsafe { os_relay_resolve(id, std::ptr::null(), None) }, 0);
    }
}

#[test]
fn reports_cannot_invent_a_third_output_or_redirect_unrelated_clusters() {
    for src in 0..=u8::MAX {
        for n in [2, 3, 4] {
            let ok = src >= 1 && u32::from(src) <= n;
            assert_eq!(
                os_relay_report(n, 6, src),
                if ok { u32::from(src) } else { 0 }
            );
            assert_eq!(os_relay_report(n, 8, src), 1);
            assert_eq!(os_relay_report(1, 6, src), 1);
        }
    }
}

type Packet = (u16, u16, u8, u8, u8, Vec<u8>);
fn run(wire: Wire, count: u32, bank: &mut Bank, ep: u32, event: Event<'_>) -> Vec<Packet> {
    let mut trace = vec![];
    Relay { wire, count }
        .process(bank, ep, event, |p| {
            trace.push((
                p.mux,
                p.cluster,
                p.endpoint,
                p.flags,
                p.command,
                p.bytes.into(),
            ));
            true
        })
        .unwrap();
    trace
}

#[test]
fn spinel_interview_reads_actual_lanes_and_configures_once_after_confirmation() {
    for n in [2, 3, 4] {
        let mut b = Bank::default();
        let init = run(Wire::Spinel, n, &mut b, 0, Event::Start);
        assert_eq!(init.len(), n as usize + 1);
        assert_eq!(
            init[0],
            (0, 0, 1, 16, 0, vec![4, 0, 0, 0, 1, 0, 5, 0, 7, 0, 254, 255])
        );
        for ep in 1..=n {
            assert_eq!(init[ep as usize], (0, 6, ep as u8, 0, 0, vec![0, 0]));
            let sent = run(Wire::Spinel, n, &mut b, ep, Event::Report(true));
            let (lo, hi) = if ep == 1 { (0x84, 3) } else { (8, 7) };
            assert_eq!(
                sent,
                [(0, 6, ep as u8, 0, 6, vec![0, 0, 0, 0x10, 1, 0, lo, hi])]
            );
            assert!(run(Wire::Spinel, n, &mut b, ep, Event::Report(false)).is_empty());
        }
    }
}

#[test]
fn zbhci_uses_big_endian_attributes_and_does_not_emit_spinel_commands() {
    for n in [2, 3, 4] {
        let mut b = Bank::default();
        let w = Wire::Zbhci(0x2010);
        let init = run(w, n, &mut b, 0, Event::Start);
        assert_eq!(init.len(), n as usize + 1);
        assert_eq!(
            init[0],
            (
                0x100,
                0,
                1,
                0,
                0,
                vec![
                    2, 0x20, 0x10, 1, 1, 1, 4, 0, 0, 0, 6, 0, 4, 0, 0, 0, 1, 0, 5, 0, 7, 255, 254
                ]
            )
        );
        for ep in 1..=n {
            assert_eq!(
                init[ep as usize],
                (
                    0x100,
                    6,
                    ep as u8,
                    0,
                    0,
                    vec![2, 0x20, 0x10, 1, ep as u8, 1, 4, 0, 0, 6, 1, 0, 0]
                )
            );
            assert!(run(w, n, &mut b, ep, Event::Report(true)).is_empty());
        }
    }
}

#[test]
fn commands_do_not_mutate_confirmed_state_and_only_read_the_requested_channel() {
    for n in [2, 3, 4] {
        for wire in [Wire::Spinel, Wire::Zbhci(0x2010)] {
            let mut b = Bank::default();
            let init = run(wire, n, &mut b, 0, Event::Start);
            for ep in 1..=n {
                for (command, zcl, mux) in [
                    ("turn_on", 1, 0x140),
                    ("off", 0, 0x141),
                    ("toggle", 2, 0x142),
                    ("on", 1, 0x140),
                    ("turn_off", 0, 0x141),
                ] {
                    let before = b;
                    let frames = run(wire, n, &mut b, ep, Event::Command(command.as_bytes()));
                    assert_eq!(frames.len(), 2);
                    assert_eq!(
                        frames[0],
                        match wire {
                            Wire::Spinel => (0, 6, ep as u8, 1, zcl, vec![]),
                            Wire::Zbhci(_) =>
                                (mux, 6, ep as u8, 0, 0, vec![2, 0x20, 0x10, 1, ep as u8]),
                        }
                    );
                    assert_eq!(frames[1], init[ep as usize]);
                    let poll = run(wire, n, &mut b, ep, Event::Command(b"refresh"));
                    assert_eq!(poll, std::slice::from_ref(&frames[1]));
                    assert_eq!(b, before);
                }
            }
        }
    }
}

#[test]
fn all_independent_relay_states_survive_reverse_order_reports() {
    for n in [2, 3, 4] {
        for wire in [Wire::Spinel, Wire::Zbhci(0x2010)] {
            let mut b = Bank::default();
            run(wire, n, &mut b, 0, Event::Start);
            for mask in 0..(1 << n) {
                for ep in (1..=n).rev() {
                    let before = b;
                    let on = mask & (1 << (ep - 1)) != 0;
                    run(wire, n, &mut b, ep, Event::Report(on));
                    for (i, current) in b.lanes.iter().enumerate() {
                        if i + 1 == ep as usize {
                            assert_eq!(
                                *current,
                                Lane {
                                    known: true,
                                    on,
                                    pending: false
                                }
                            );
                        } else {
                            assert_eq!(*current, before.lanes[i]);
                        }
                    }
                }
            }
        }
    }
}

#[test]
fn discovery_after_an_early_report_does_not_inherit_ep_two_on_the_main_light() {
    let second = Lane {
        known: true,
        on: true,
        pending: false,
    };
    for prior in [2, 3, 200] {
        let mut b = Bank {
            primary: prior,
            lanes: [second, Lane::default(), Lane::default(), Lane::default()],
        };
        run(Wire::Zbhci(1), 2, &mut b, 0, Event::Start);
        assert_eq!(b.primary, 1);
        assert!(!b.lanes[0].known);
        assert_eq!(b.lanes[1].on, prior == 2);
        assert_eq!(b.lanes[1].known, prior == 2);
        assert_eq!(b.lanes[2], Lane::default());
    }
}

#[test]
fn invalid_command_channel_or_wire_cannot_accidentally_broadcast() {
    for wire in [Wire::Spinel, Wire::Zbhci(1)] {
        let r = Relay { wire, count: 2 };
        let mut b = Bank::default();
        for ep in [0, 3, 4, 0x102, u32::MAX] {
            for event in [Event::Command(b"toggle"), Event::Report(true)] {
                assert_eq!(
                    r.process(&mut b, ep, event, |_| panic!()),
                    Err(Error::Unsupported)
                );
            }
        }
        for cmd in ["", "on ", "off\0", "scene", "brightness", "start"] {
            assert_eq!(
                r.process(&mut b, 2, Event::Command(cmd.as_bytes()), |_| panic!()),
                Err(Error::Unsupported)
            );
        }
        assert_eq!(b, Bank::default());
    }
    for short in [0, 0xfff8, 0xffff] {
        let r = Relay {
            wire: Wire::Zbhci(short),
            count: 2,
        };
        assert_eq!(
            r.process(&mut Bank::default(), 1, Event::Command(b"on"), |_| panic!()),
            Err(Error::Transport)
        );
    }
}

#[test]
fn a_failed_command_stops_immediately_without_retrying_toggle() {
    for failure in 1..=2 {
        let mut b = Bank::default();
        let mut sends = 0;
        let r = Relay {
            wire: Wire::Zbhci(1),
            count: 2,
        };
        assert_eq!(
            r.process(&mut b, 2, Event::Command(b"toggle"), |_| {
                sends += 1;
                sends != failure
            }),
            Err(Error::Transport)
        );
        assert_eq!(sends, failure);
        assert_eq!(b, Bank::default());
    }
}
