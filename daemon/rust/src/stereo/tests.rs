use super::*;

pub(super) fn pcm(seq: u32, rate: u32, samples: &[i16]) -> Vec<u8> {
    let mut bytes = b"OSST\x01\x00\x02\x00".to_vec();
    bytes.extend(seq.to_le_bytes());
    bytes.extend(rate.to_le_bytes());
    bytes.extend((samples.len() as u16).to_le_bytes());
    bytes.extend([0, 0]);
    for sample in samples {
        bytes.extend(sample.to_le_bytes());
    }
    bytes
}

const MS: fn(u64) -> Duration = Duration::from_millis;

#[test]
fn live_delay_changes_apply_even_before_the_next_udp_packet() {
    let mut q = Queue::new();
    let mut batch = [0; BATCH];
    assert_eq!(q.wait(MS(0), 0), None);
    assert_eq!(q.push(&pcm(50, 48000, &[-27, 2047]), MS(50)), Some(0));
    assert_eq!(q.push(&pcm(51, 48000, &[55]), MS(61)), Some(0));
    assert_eq!(q.wait(MS(62), 25), Some(MS(13)));
    assert_eq!(q.wait(MS(62), 125), Some(MS(108)));
    assert_eq!(q.take(MS(75), 40, &mut batch), None);
    assert_eq!(q.take(MS(76), 25, &mut batch), Some((48000, 2)));
    assert_eq!(&batch[..2], &[-27, 2047]);
    assert_eq!(q.take(MS(76), 0, &mut batch), Some((48000, 1)));
    assert_eq!(batch[0], 55);
    assert_eq!(q.take(MS(76), 0, &mut batch), None);
    assert_eq!(q.push(&pcm(52, 48000, &[56]), MS(90)), Some(0));
}

#[test]
fn validate_datagrams_before_advancing_sequence() {
    let mut q = Queue::new();
    let good = pcm(10, 16000, &[2, -3]);
    for size in 0..good.len() {
        assert_eq!(q.push(&good[..size], MS(0)), None);
    }
    assert_eq!(q.push(&good, MS(0)), Some(0));
    for field in [0, 4, 16, 17] {
        let mut bad = pcm(11, 48000, &[1, -2]);
        bad[field] ^= 128;
        assert_eq!(q.push(&bad, MS(1)), None);
    }
    for bad in [
        pcm(11, 7999, &[1]),
        pcm(11, 96001, &[1]),
        pcm(11, 48000, &[]),
        pcm(11, 48000, &[0; FRAMES + 1]),
        [good.to_vec(), vec![0]].concat(),
    ] {
        assert_eq!(q.push(&bad, MS(1)), None);
    }
    assert_eq!(q.push(&pcm(11, 96000, &[i16::MIN]), MS(1)), Some(0));
    assert_eq!(q.len, 2);
}

#[test]
fn wrap_duplicates_losses_and_peer_restarts() {
    let mut queue = Queue::new();
    for (seq, expected) in [
        (u32::MAX, Some(0)),
        (0, Some(0)),
        (0, None),
        (u32::MAX, None),
        (3, Some(2)),
        (4, Some(0)),
        (2000, Some(0)),
        (0, Some(0)),
    ] {
        assert_eq!(queue.push(&pcm(seq, 8000, &[9]), MS(1)), expected);
    }
    assert_eq!(queue.len, 6);
}

#[test]
fn fixed_budget_batches_never_mix_rates_or_reuse_stale_tail() {
    let mut q = Queue::new();
    let storage = q.slots.as_ptr();
    for seq in 0..=CAPACITY as u32 {
        assert_eq!(
            q.push(&pcm(seq, 48000, &[seq as i16; FRAMES]), MS(1)),
            Some(u32::from(seq == CAPACITY as u32))
        );
    }
    let mut buf = [0; BATCH];
    assert_eq!(q.take(MS(10), 0, &mut buf), Some((48000, BATCH)));
    assert_eq!((buf[0], buf[BATCH - 1]), (1, 10));
    assert_eq!(
        q.push(&pcm(65, 16000, &[i16::MIN, i16::MAX]), MS(10)),
        Some(0)
    );
    for _ in 0..5 {
        assert_eq!(q.take(MS(10), 0, &mut buf), Some((48000, BATCH)));
    }
    assert_eq!(q.take(MS(10), 0, &mut buf), Some((48000, 4 * FRAMES)));
    assert_eq!(q.take(MS(10), 0, &mut buf), Some((16000, 2)));
    assert_eq!(&buf[..2], &[i16::MIN, i16::MAX]);
    assert!(q.take(MS(10), 0, &mut buf).is_none());
    assert_eq!(q.slots.as_ptr(), storage);
}
