use super::*;
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::{Path, PathBuf};

struct Rig {
    play: Mutex<Playback>,
    capture: Reference,
    mic: Vec<f32>,
    output: Vec<f32>,
    now: u64,
}

impl Rig {
    fn new(delay: i32) -> Self {
        let mut playback = Playback::new();
        playback.route(true);
        let mut capture = Reference::new();
        capture.mix.delay_ms = delay;
        Self {
            play: Mutex::new(playback),
            capture,
            mic: vec![0.; N * MICS],
            output: vec![1.; N * REFS],
            now: 2 * SECOND,
        }
    }

    fn send(&self, pcm: &[[i16; 2]]) {
        let raw: Vec<_> = pcm.iter().flat_map(|&p| [p; 3]).collect();
        lock(&self.play).write(Some(raw.as_flattened()), raw.len(), self.now);
    }

    fn fill(&mut self) -> Status {
        let enabled = lock(&self.play).requested;
        let s = self
            .capture
            .fill_at(&self.mic, &mut self.output, &self.play, enabled, || {
                self.now
            });
        for row in self.output.as_chunks::<5>().0 {
            assert_eq!(row[..3], [1.; 3]);
            if !s.active {
                assert_eq!(row[3..], [0.; 2]);
            }
        }
        if !s.active {
            assert_eq!((s.rms, s.estimated_ms, s.correlation), (0., -1, 0.));
        }
        s
    }

    fn check(&self, frames: &[[i16; 2]]) {
        for (i, row) in self.output.as_chunks::<5>().0.iter().enumerate() {
            let frame = frames.get(i).copied().unwrap_or([0; 2]);
            assert_eq!(row[3..], frame.map(|v| f32::from(v) / 32768.), "row {i}");
        }
    }
}

#[test]
fn three_to_one_preserves_phase_sign_and_stereo_across_uneven_writes() {
    let mut rig = Rig::new(0);
    let source = [
        [100, -100],
        [301, -303],
        [800, -800],
        [i16::MIN, i16::MAX],
        [i16::MIN, i16::MAX],
        [i16::MIN, i16::MAX],
        [17, -17],
        [-20, 20],
        [1, -1],
    ];
    let mut first = 0;
    for count in [1, 4, 1, 2, 1] {
        let chunk = &source[first..first + count];
        lock(&rig.play).write(Some(chunk.as_flattened()), count, rig.now);
        first += count;
    }
    assert!(rig.fill().active);
    rig.check(&[[400, -401], [i16::MIN, i16::MAX], [0, 0]]);
    assert!(!rig.fill().active);
    lock(&rig.play).write(Some(&[1200, -1800]), 1, rig.now);
    lock(&rig.play).write(None, 2, rig.now);
    assert!(rig.fill().active);
    rig.check(&[[400, -600]]);
}

#[test]
fn queue_cadence_keeps_surplus_from_twenty_ms_writes_across_capture_periods() {
    let mut rig = Rig::new(0);
    let pcm: Vec<_> = (0..15360i16).map(|i| [i + 1, -i]).collect();
    let mut sent = 0;
    for (period, count) in [1280, 960, 960, 960, 960]
        .into_iter()
        .cycle()
        .take(15)
        .enumerate()
    {
        rig.now += 64_000_000;
        rig.send(&pcm[sent..sent + count]);
        sent += count;
        assert!(rig.fill().active);
        rig.check(&pcm[period * 1024..(period + 1) * 1024]);
    }
    assert_eq!(sent, pcm.len());
    assert!(!rig.fill().active);
}

#[test]
fn delayed_wrapped_period_never_rewinds_on_delay_change() {
    let mut rig = Rig::new(380);
    let pcm: Vec<_> = (0..8232i16).map(|x| [x, -x]).collect();
    rig.send(&pcm);
    assert!(rig.fill().active);
    rig.check(&pcm[1128..2152]);
    rig.capture.mix.delay_ms = 64;
    assert!(rig.fill().active);
    rig.check(&pcm[6184..7208]);
    rig.capture.mix.delay_ms = 380;
    assert!(!rig.fill().active);
    rig.capture.mix.delay_ms = 0;
    assert!(rig.fill().active);
    rig.check(&pcm[7208..8232]);
    assert!(!rig.fill().active);
}

#[test]
fn partial_delay_stop_gap_and_route_reset_clear_old_audio() {
    let mut rig = Rig::new(64);
    rig.send(&[[1000, -2000]; 1024]);
    assert!(!rig.fill().active);
    rig.send(&[[345, 678]; 13]);
    let first = rig.fill();
    assert!(first.active);
    assert_eq!(first.delay_ms, 64);
    assert!((first.rms - 1581.1388).abs() < 0.001);
    rig.check(&[[1000, -2000]; 13]);
    assert!(!rig.fill().active);
    rig.capture.reset(&rig.play);
    rig.send(&[[4, 5]; 1024]);
    assert!(!rig.fill().active);
    lock(&rig.play).route(false);
    rig.send(&[[6, 7]; 2048]);
    assert!(!rig.fill().active);
    lock(&rig.play).route(true);
    rig.send(&[[8, 9]; 1025]);
    assert!(rig.fill().active);
    rig.check(&[[8, 9]]);
    lock(&rig.play).end();
    assert!(!rig.fill().active);
    lock(&rig.play).write(Some(&[999; 4]), 2, rig.now);
    lock(&rig.play).invalidate();
    rig.send(&[[30, 60]; 1025]);
    assert!(rig.fill().active);
    rig.check(&[[30, 60]]);
}

#[test]
fn stale_future_and_discontinuous_positions_require_fresh_frames() {
    let mut rig = Rig::new(0);
    rig.send(&[[1, 2]; 100]);
    rig.now += 250_000_000;
    assert!(!rig.fill().active);
    rig.send(&[[9, 10]; 5]);
    assert!(rig.fill().active);
    rig.check(&[[9, 10]; 5]);
    rig.send(&[[11, 12]; 8]);
    rig.now -= 1;
    assert!(!rig.fill().active);
    rig.now += 1;
    assert!(!rig.fill().active);
    rig.send(&[[13, 14]; 2]);
    rig.now += 249_999_999;
    assert!(rig.fill().active);
    rig.check(&[[13, 14]; 2]);
}

#[test]
fn normalized_diagnostic_reads_mic_zero_only_and_never_tunes_applied_delay() {
    let mut rig = Rig::new(64);
    let mut seed = 13465u32;
    let mut noise = || {
        seed = seed.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
        (seed >> 16) as i16
    };
    let pcm: Vec<_> = (0..8192).map(|_| [noise(), noise()]).collect();
    rig.send(&pcm);
    rig.mic.fill(0.75);
    for (row, [l, r]) in rig
        .mic
        .as_chunks_mut::<7>()
        .0
        .iter_mut()
        .zip(&pcm[5376..6400])
    {
        row[0] = -(f32::from(*l) + f32::from(*r)) / (4. * PCM);
    }
    let status = rig.fill();
    assert_eq!((status.estimated_ms, status.delay_ms), (112, 64));
    assert!((0.99999..=1.).contains(&status.correlation));
    rig.check(&pcm[6144..7168]);
    rig.mic.fill(0.);
    for n in 1..=10 {
        rig.now += 100_000_000;
        rig.send(&[[32, 63]; N]);
        let s = rig.fill();
        assert_eq!(s.estimated_ms, if n < 10 { 112 } else { -1 });
        if n == 10 {
            assert_eq!(s.correlation, 0.);
        }
    }
    let muted = vec![0; BYTES];
    assert_eq!(estimate(&vec![1.; MICS * N], &muted, 8192), (-1, 0.));
}

#[cfg(not(target_os = "android"))]
#[test]
fn ffi_records_only_live_accepted_stereo_and_queued_silence() {
    os_one_reference_route(false);
    assert!(!requested());
    let mut capture = Reference::new();
    let mut refs = vec![0.; N * REFS];
    let mic = vec![0.; N * MICS];
    let input = [123i16, -1000].repeat(3072);
    os_one_reference_route(true);
    assert!(routed());
    // SAFETY: input has 3072 stereo frames and null represents silence.
    unsafe {
        os_one_reference_write(input.as_ptr(), 3072);
        os_one_reference_write(std::ptr::null(), 3072);
    }
    assert!(capture.fill(&mic, &mut refs).active);
    assert_eq!(refs[3..5], [123. / 32768., -1000. / 32768.]);
    os_one_reference_end();
    assert!(!capture.fill(&mic, &mut refs).active);
    invalidate();
    capture.gap();
    os_one_reference_route(false);
}

struct Fixture(PathBuf);

impl Fixture {
    fn new() -> Self {
        let p =
            std::env::temp_dir().join(format!("station-one-private-ring-{}", std::process::id()));
        let mkdir = fs::DirBuilder::new();
        #[cfg(unix)]
        let mut mkdir = mkdir;
        #[cfg(unix)]
        {
            use std::os::unix::fs::DirBuilderExt;
            mkdir.mode(0o700);
        }
        mkdir.create(&p).unwrap();
        Self(p)
    }

    fn write(path: &Path, bytes: &[u8]) {
        let mut options = OpenOptions::new();
        options.create(true).write(true).truncate(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            options.mode(0o600);
        }
        options.open(path).unwrap().write_all(bytes).unwrap();
    }

    fn mix(&self, written: u64, ns: u64, active: u32) {
        let mut ring = vec![0u8; 32832];
        for (at, v) in [
            (0, 0x48444D49u32),
            (4, 1),
            (8, 16000),
            (12, 2),
            (40, active),
        ] {
            ring[at..at + 4].copy_from_slice(&v.to_le_bytes());
        }
        ring[16..24].copy_from_slice(&written.to_le_bytes());
        ring[24..32].copy_from_slice(&ns.to_le_bytes());
        for (i, pair) in ring[64..].as_chunks_mut::<4>().0.iter_mut().enumerate() {
            let left = i as i16 + 1;
            pair[..2].copy_from_slice(&left.to_le_bytes());
            pair[2..].copy_from_slice(&(-left).to_le_bytes());
        }
        Self::write(&self.0.join("mix"), &ring);
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        for name in ["mix", "delay"] {
            let _ = fs::remove_file(self.0.join(name));
        }
        let _ = fs::remove_dir(&self.0);
    }
}

#[test]
fn private_file_mix_precedes_local_only_while_fresh_and_active() {
    let fixture = Fixture::new();
    let mut rig = Rig::new(64);
    let mix = fixture.0.join("mix");
    let delay = fixture.0.join("delay");
    rig.capture.mix = tap::Tap::with_files(mix.clone(), delay.clone());
    assert_eq!(rig.fill().delay_ms, 64);
    assert!(!mix.exists() && !delay.exists());
    Fixture::write(&delay, b"-10\n");
    fixture.mix(8190, rig.now, 1);
    rig.now += 900_000_000;
    assert_eq!(rig.fill().delay_ms, 64);
    rig.now += 100_000_000;
    fixture.mix(8190, rig.now, 1);
    assert_eq!(rig.fill().delay_ms, 0);
    fixture.mix(8194, rig.now, 1);
    let before = fs::read(&mix).unwrap();
    rig.send(&[[1, 2]; 8]);
    assert!(rig.fill().active);
    rig.check(&[[8191, -8191], [8192, -8192], [1, -1], [2, -2]]);
    assert_eq!(fs::read(&mix).unwrap(), before);
    assert!(!rig.fill().active);
    fixture.mix(8196, rig.now, 0);
    rig.send(&[[33, 99]; 2]);
    assert!(rig.fill().active);
    rig.check(&[[33, 99]; 2]);
    fixture.mix(8197, rig.now, 1);
    assert!(rig.fill().active);
    rig.check(&[[5, -5]]);
    fixture.mix(8199, rig.now + 1, 1);
    assert!(!rig.fill().active);
    rig.now += 1;
    assert!(!rig.fill().active);
    fixture.mix(8200, rig.now - 250_000_000, 1);
    assert!(!rig.fill().active);
    fixture.mix(8201, rig.now, 1);
    assert!(rig.fill().active);
    rig.check(&[[9, -9]]);
    lock(&rig.play).invalidate();
    fixture.mix(8202, rig.now, 1);
    assert!(!rig.fill().active);
    fixture.mix(8203, rig.now, 1);
    assert!(rig.fill().active);
    rig.check(&[[11, -11]]);
    fixture.mix(5, rig.now, 1);
    assert!(!rig.fill().active);
    fixture.mix(6, rig.now, 1);
    assert!(rig.fill().active);
    rig.check(&[[6, -6]]);
    Fixture::write(&mix, &[0; 64]);
    rig.send(&[[4, 3]; 3]);
    assert!(rig.fill().active);
    rig.check(&[[4, 3]; 3]);
    Fixture::write(&delay, b"999\n");
    rig.now += SECOND;
    assert_eq!(rig.fill().delay_ms, 380);
    Fixture::write(&delay, b"32ms");
    rig.now += SECOND;
    assert_eq!(rig.fill().delay_ms, 64);
    Fixture::write(&delay, &[b'1'; 33]);
    rig.now += SECOND;
    assert_eq!(rig.fill().delay_ms, 64);
}
