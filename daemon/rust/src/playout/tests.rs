use super::*;

fn start(n: usize) -> (Output, Port, u64) {
    let output = Output::default();
    let port = Port::default();
    let id = os_output_begin(&output);
    assert!(os_output_queue(&output, id, n));
    (output, port, id)
}

#[test]
fn no_follow_up_on_queue_empty_or_only_clock_writes() {
    let (out, mut port, id) = start(8640);
    os_output_seal(&out, id);
    assert!(!os_port_write(&out, &mut port, 0, 0, 9600, false));
    assert!(os_port_write(&out, &mut port, id, 8000, 8000, false));
    os_port_sample(&out, &mut port, 17600, false, 441);
    assert_eq!(os_output_time(&out, id), 0);
    assert!(os_port_write(&out, &mut port, id, 640, 640, false));
    for v in [-1, 0, 18239, 18241] {
        os_port_sample(&out, &mut port, v, false, 555);
        assert_eq!(os_output_time(&out, id), 0);
    }
    assert!(os_port_write(&out, &mut port, 0, 0, 480, false));
    os_port_sample(&out, &mut port, 18240, false, 570);
    assert_eq!(os_output_time(&out, id), 570);
    assert_eq!(os_output_backlog(&out, id), 0);
    assert!(!os_port_write(&out, &mut port, 0, 0, 480, false));
    os_port_close(&out, &mut port);
    assert_eq!(os_output_time(&out, id), 570);
}

#[test]
fn alsa_real_frames_exclude_pad_at_both_native_rates() {
    for rate in [1, 2] {
        let (out, mut port, id) = start(553);
        os_port_write(&out, &mut port, 0, 0, 960 * rate, rate == 2);
        os_port_write(&out, &mut port, id, 480, 480 * rate, rate == 2);
        os_port_write(&out, &mut port, id, 73, 480 * rate, rate == 2);
        os_output_seal(&out, id);
        assert_eq!(port.written, (1920 * rate) as u64);
        let pad = (480 - 73) * rate as i64;
        for delay in [-1, 1920 * rate as i64 + 1, pad + 1] {
            os_port_sample(&out, &mut port, delay, true, 81);
            assert_eq!(os_output_time(&out, id), 0);
        }
        os_port_sample(&out, &mut port, pad, true, 85);
        assert_eq!(os_output_time(&out, id), 85);
    }
}

#[test]
fn streamed_reply_waits_for_eof_and_all_samples_in_either_order() {
    for seal_first in [true, false] {
        let (out, mut port, id) = start(960);
        os_port_write(&out, &mut port, id, 960, 960, false);
        os_port_sample(&out, &mut port, 960, false, 100);
        assert_eq!(os_output_time(&out, id), 0);
        assert!(os_output_queue(&out, id, 792));
        assert_eq!(os_output_backlog(&out, id), 792);
        os_port_write(&out, &mut port, id, 792, 792, false);
        os_port_sample(&out, &mut port, 1280, false, 130);
        assert_eq!(os_output_backlog(&out, id), 472);
        if seal_first {
            os_output_seal(&out, id);
        }
        assert_eq!(os_output_time(&out, id), 0);
        os_port_sample(&out, &mut port, 1752, false, 173);
        if !seal_first {
            assert_eq!(os_output_time(&out, id), 0);
            os_output_seal(&out, id);
        }
        assert_eq!(os_output_time(&out, id), 173);
        assert!(!os_output_queue(&out, id, 1));
    }
}

#[test]
fn cancelled_and_stale_device_notifications_cannot_complete_another_reply() {
    let (out, mut port, old) = start(2000);
    os_port_write(&out, &mut port, old, 2000, 2000, false);
    os_output_cancel(&out, 0);
    assert_eq!(os_output_time(&out, old), -1);
    let id = os_output_begin(&out);
    assert_ne!(id, old);
    assert!(!os_output_queue(&out, old, 10));
    assert!(os_output_queue(&out, id, 10));
    os_output_seal(&out, id);
    os_port_sample(&out, &mut port, 2000, false, 100);
    os_output_cancel(&out, old);
    os_port_close(&out, &mut port);
    assert_eq!(os_output_time(&out, id), 0);
    os_port_write(&out, &mut port, id, 10, 10, false);
    os_port_close(&out, &mut port);
    assert_eq!(os_output_time(&out, id), -1);
    os_port_sample(&out, &mut port, 10, false, 200);
    assert_eq!(os_output_time(&out, id), -1);
}

#[test]
fn empty_truncated_and_inconsistent_streams_fail_closed() {
    let out = Output::default();
    let id = os_output_begin(&out);
    os_output_seal(&out, id);
    assert_eq!(os_output_time(&out, id), -1);
    for (real, native, twice) in [
        (0, 1, false),
        (513, 513, false),
        (512, 511, false),
        (512, 1023, true),
    ] {
        let (out, mut port, id) = start(512);
        os_port_write(&out, &mut port, id, real, native, twice);
        os_output_seal(&out, id);
        os_port_sample(&out, &mut port, 0, true, 120);
        assert_eq!(os_output_time(&out, id), -1);
    }
}

#[test]
fn concurrent_consumer_does_not_need_network_eof_to_make_progress() {
    let (out, mut port, id) = start(480);
    std::thread::scope(|s| {
        // Keep the network at most one packet ahead. A worker waiting for
        // the stream to finish cannot make progress on this bounded channel.
        let (ready, packets) = std::sync::mpsc::sync_channel(0);
        let output = &out;
        s.spawn(move || {
            for _ in 1..100 {
                assert!(os_output_queue(output, id, 480));
                ready.send(()).unwrap();
            }
        });
        for i in 1..=100 {
            if i > 1 {
                packets
                    .recv_timeout(std::time::Duration::from_secs(3))
                    .unwrap();
            }
            os_port_write(&out, &mut port, id, 480, 480, false);
            os_port_sample(&out, &mut port, 480 * (i - 1), false, 10 * i);
            let backlog = os_output_backlog(&out, id);
            assert!(backlog == 480 || (i < 100 && backlog == 960));
            assert_eq!(os_output_time(&out, id), 0);
        }
    });
    os_output_seal(&out, id);
    os_port_sample(&out, &mut port, 48000, false, 1010);
    assert_eq!(os_output_time(&out, id), 1010);
}
