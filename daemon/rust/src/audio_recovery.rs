//! Audio HAL recovery and playback timing. The caller owns all state and buffers.
mod cadence;

use core::ffi::c_char;

/// Update the input meters exactly once. On Station One, a processed mono
/// period has ten physical input meters. Its energy belongs in monoRms only.
/// Other capture modes use their actual per-channel DC-filtered energies.
#[unsafe(no_mangle)]
pub extern "C" fn os_capture_levels(
    meters: &mut [f32; 16],
    power: &[f64; 16],
    channels: i32,
    frames: usize,
    one_inputs: Option<&[f32; 10]>,
) {
    let active = channels.clamp(0, 16) as usize;
    for (i, meter) in meters.iter_mut().enumerate() {
        let level = match one_inputs {
            Some(raw) => raw.get(i).copied(),
            None if i < active && frames != 0 => Some((power[i] / frames as f64).sqrt() as f32),
            None => None,
        };
        *meter = match level {
            Some(rms) => *meter * 0.55 + rms * 0.45,
            None => *meter * 0.8,
        };
    }
}

#[derive(Default)]
#[repr(C)]
pub struct CaptureChunkStats {
    max_abs: i32,
    min_sample: i32,
    max_sample: i32,
    sample_count: usize,
    hash: u64,
}

fn inspect(samples: &[i16]) -> CaptureChunkStats {
    let Some(&first) = samples.first() else {
        return CaptureChunkStats::default();
    };
    // Keep min/max vectorizable. Only sampled positions need a sequential hash,
    // with no per-frame division and no temporary copy of the input.
    let (mut lo, mut hi) = (first, first);
    for &sample in samples {
        lo = lo.min(sample);
        hi = hi.max(sample);
    }
    let mut hash = 14695981039346656037_u64;
    for sample in samples.iter().step_by((samples.len() / 1024).max(1)) {
        for byte in sample.to_le_bytes() {
            hash = (hash ^ u64::from(byte)).wrapping_mul(1099511628211);
        }
    }
    CaptureChunkStats {
        max_abs: (-i32::from(lo)).max(i32::from(hi)),
        min_sample: lo.into(),
        max_sample: hi.into(),
        sample_count: samples.len(),
        hash,
    }
}

/// # Safety
/// Non-null samples must be aligned, initialized and readable for count i16s
/// in a single allocation, disjoint from out, for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_capture_inspect(
    samples: *const i16,
    count: usize,
    out: &mut CaptureChunkStats,
) {
    if samples.is_null() || count == 0 || count > isize::MAX as usize / size_of::<i16>() {
        *out = CaptureChunkStats::default();
        return;
    }
    // SAFETY: size checked above, caller lends the PCM buffer for this call.
    *out = inspect(unsafe { core::slice::from_raw_parts(samples, count) });
}

#[derive(Default)]
#[repr(C)]
pub struct SignalMonitor {
    zero: i32,
    frozen: i32,
    flat: i32,
    live: i32,
    last_hash: u64,
    last_sample_count: usize,
    has_prev: bool,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_capture_reset(state: &mut SignalMonitor) {
    *state = SignalMonitor::default();
}

#[unsafe(no_mangle)]
pub extern "C" fn os_capture_feed(
    state: &mut SignalMonitor,
    stats: &CaptureChunkStats,
    muted: bool,
) -> bool {
    if muted {
        os_capture_reset(state);
        return false;
    }
    let empty = stats.sample_count == 0;
    let repeated = state.has_prev
        && stats.hash == state.last_hash
        && stats.sample_count == state.last_sample_count;
    state.has_prev = !empty;
    if !empty {
        state.last_hash = stats.hash;
        state.last_sample_count = stats.sample_count;
    }
    let zero = empty || stats.max_abs == 0;
    let flat = empty || stats.max_abs <= 1;
    state.zero = if zero {
        state.zero.saturating_add(1)
    } else {
        0
    };
    state.flat = if flat {
        state.flat.saturating_add(1)
    } else {
        0
    };
    state.frozen = if zero {
        0
    } else if stats.min_sample == stats.max_sample {
        state.frozen.saturating_add(1)
    } else if repeated {
        // With two identical chunks, both are frozen.
        state.frozen.saturating_add(1).max(2)
    } else {
        0
    };
    state.live = if flat || state.frozen != 0 {
        0
    } else {
        state.live.saturating_add(1)
    };
    state.live == 5
}

#[unsafe(no_mangle)]
pub extern "C" fn os_capture_stalled(state: &SignalMonitor, limit: i32, raw: bool) -> bool {
    state.frozen >= limit || (if raw { state.flat } else { state.zero }) >= limit
}

#[derive(Default)]
#[repr(C)]
pub struct ReadGuard {
    empty_reads: i32,
    recoveries: i32,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_capture_read(
    guard: &mut ReadGuard,
    frames: i64,
    io_error: i32,
    capacity: usize,
    eio: i32,
) -> i32 {
    if io_error != 0 {
        return io_error;
    }
    if frames < 0 {
        return if frames >= -4095 {
            -(frames as i32)
        } else {
            eio
        };
    }
    if frames as u64 > capacity as u64 {
        return eio;
    }
    if frames == 0 {
        guard.empty_reads = guard.empty_reads.saturating_add(1);
        return if guard.empty_reads >= 50 { eio } else { 0 };
    }
    *guard = ReadGuard::default();
    0
}

#[unsafe(no_mangle)]
pub extern "C" fn os_capture_can_restart(guard: &mut ReadGuard) -> bool {
    guard.recoveries = guard.recoveries.saturating_add(1);
    guard.recoveries <= 3
}

// Use the target C library's constants. Errno numbers differ across hosts.
#[repr(C)]
pub struct Errnos {
    enoent: i32,
    enodev: i32,
    enxio: i32,
    ebusy: i32,
    eagain: i32,
    eacces: i32,
    eperm: i32,
}

#[repr(i32)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Failure {
    Healthy,
    NoDevice,
    Busy,
    IoError,
    DigitalSilenceBusy,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_capture_classify(err: i32, codes: &Errnos) -> Failure {
    if err == 0 {
        Failure::Healthy
    } else if [codes.enoent, codes.enodev, codes.enxio].contains(&err) {
        Failure::NoDevice
    } else if err == codes.ebusy || err == codes.eagain {
        Failure::Busy
    } else {
        Failure::IoError
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_capture_error_code(err: i32, codes: &Errnos) -> *const c_char {
    match os_capture_classify(err, codes) {
        Failure::Healthy => c"",
        Failure::NoDevice => c"no_pcm_device",
        Failure::Busy => c"device_busy",
        _ if err == codes.eacces || err == codes.eperm => c"permission_denied",
        _ => c"io_error",
    }
    .as_ptr()
}

#[derive(Default)]
#[repr(C)]
pub struct Recovery {
    busy: i32,
    attempts: i32,
    last_ms: i64,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_recovery_reset(state: &mut Recovery, clear_time: bool) {
    state.busy = 0;
    state.attempts = 0;
    if clear_time {
        state.last_ms = 0;
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_recovery_exhausted(state: &Recovery) -> bool {
    state.attempts >= 3
}

#[unsafe(no_mangle)]
pub extern "C" fn os_recovery_gave_up(state: &Recovery) -> bool {
    state.attempts >= 6
}

#[unsafe(no_mangle)]
pub extern "C" fn os_recovery_cooldown(state: &Recovery) -> i64 {
    if os_recovery_exhausted(state) {
        600_000
    } else {
        90_000
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_recovery_record(
    state: &mut Recovery,
    kind: i32,
    card: bool,
    enabled: bool,
    muted: bool,
    boot_completed: bool,
    now_ms: i64,
) -> bool {
    if !card || kind == Failure::NoDevice as i32 {
        state.busy = 0;
        return false;
    }
    if !enabled || muted || !boot_completed {
        return false;
    }
    if kind != Failure::Busy as i32 && kind != Failure::DigitalSilenceBusy as i32 {
        state.busy = 0;
        return false;
    }
    if os_recovery_gave_up(state) {
        return false;
    }
    state.busy = state.busy.saturating_add(1);
    if state.busy < 6
        || (state.last_ms > 0 && now_ms.saturating_sub(state.last_ms) < os_recovery_cooldown(state))
    {
        return false;
    }
    state.last_ms = now_ms;
    state.attempts += 1;
    state.busy = 0;
    true
}

// /proc strings can contain NULs and invalid UTF-8. Never decode or allocate.
fn decimal(input: &[u8]) -> Option<(i64, &[u8])> {
    let mut value = 0_i64;
    let mut count = 0;
    for &digit in input.iter().take_while(|b| b.is_ascii_digit()) {
        value = value
            .checked_mul(10)?
            .checked_add(i64::from(digit - b'0'))?;
        count += 1;
    }
    (count != 0).then_some((value, &input[count..]))
}

fn owner_pid(status: &[u8]) -> Option<i64> {
    const KEY: &[u8] = b"owner_pid";
    let pos = status.windows(KEY.len()).position(|s| s == KEY)?;
    let colon = status[pos..].iter().position(|&b| b == b':')?;
    let mut rest = &status[pos + colon + 1..];
    while let [b' ' | b'\t', tail @ ..] = rest {
        rest = tail;
    }
    let (pid, _) = decimal(rest)?;
    (pid > 0).then_some(pid)
}

fn is_capture(path: &[u8], card_index: i32) -> bool {
    let Some((card, rest)) = path.strip_prefix(b"/dev/snd/pcmC").and_then(decimal) else {
        return false;
    };
    if card > i64::from(i32::MAX) || (card_index >= 0 && card != i64::from(card_index)) {
        return false;
    }
    let Some(device) = rest.strip_prefix(b"D") else {
        return false;
    };
    let digits = device.iter().take_while(|b| b.is_ascii_digit()).count();
    digits != 0 && matches!(&device[digits..], [b'c'] | [b'c', b' ', ..])
}

fn trim(mut text: &[u8], cmd: bool) -> &[u8] {
    while let [rest @ .., 0 | b'\n' | b'\r' | b' '] = text {
        text = rest;
    }
    while let [first, rest @ ..] = text {
        if *first != b' ' && !(cmd && *first == 0) {
            break;
        }
        text = rest;
    }
    text
}

fn holder_name<'a>(comm: &'a [u8], cmd: &'a [u8]) -> &'a [u8] {
    let cmd = trim(cmd, true);
    if !cmd.is_empty() {
        let word = cmd
            .split(|&b| b == b' ' || b == 0)
            .next()
            .unwrap_or_default();
        let basename = word.rsplit(|&b| b == b'/').next().unwrap_or_default();
        return if basename.is_empty() { word } else { basename };
    }
    match trim(comm, false) {
        [] => b"unknown",
        name => name,
    }
}

// SAFETY: input is borrowed from a live std::string for the duration of the call.
unsafe fn bytes<'a>(input: *const u8, len: usize) -> &'a [u8] {
    if input.is_null() || len == 0 || len > isize::MAX as usize {
        return &[];
    }
    // SAFETY: caller provides len readable bytes. Size checked above.
    unsafe { core::slice::from_raw_parts(input, len) }
}

/// # Safety
/// Non-null input must point to len immutable bytes within one allocation.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_capture_owner_pid(input: *const u8, len: usize) -> i64 {
    // SAFETY: input is lent by the caller.
    owner_pid(unsafe { bytes(input, len) }).unwrap_or(-1)
}

/// # Safety
/// Non-null path must point to len immutable bytes within one allocation.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_capture_path(path: *const u8, len: usize, card: i32) -> bool {
    // SAFETY: path is lent by the caller.
    is_capture(unsafe { bytes(path, len) }, card)
}

/// Returns the exact byte count, writing only if the entire label fits.
///
/// # Safety
/// Each non-null input must be readable for its length in one allocation.
/// Non-null out must be writable for capacity bytes and disjoint from inputs.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_capture_label(
    comm: *const u8,
    comm_len: usize,
    cmd: *const u8,
    cmd_len: usize,
    mut pid: i64,
    out: *mut u8,
    capacity: usize,
) -> usize {
    // SAFETY: both immutable inputs are lent by the caller.
    let name = unsafe { holder_name(bytes(comm, comm_len), bytes(cmd, cmd_len)) };
    let mut suffix = [0_u8; 26]; // " (pid " + 19 digits + ")"
    let mut start = suffix.len();
    if pid > 0 {
        start -= 1;
        suffix[start] = b')';
        while pid > 0 {
            start -= 1;
            suffix[start] = b'0' + (pid % 10) as u8;
            pid /= 10;
        }
        start -= 6;
        suffix[start..start + 6].copy_from_slice(b" (pid ");
    }
    let suffix = &suffix[start..];
    let needed = name.len() + suffix.len();
    if !out.is_null() && capacity >= needed && needed <= isize::MAX as usize {
        // SAFETY: output capacity checked and distinct from immutable inputs.
        let buf = unsafe { core::slice::from_raw_parts_mut(out, needed) };
        buf[..name.len()].copy_from_slice(name);
        buf[name.len()..].copy_from_slice(suffix);
    }
    needed
}

#[repr(i32)]
#[derive(Debug, PartialEq, Eq)]
pub enum Gap {
    DrainTail,
    WarmIdle,
    CloseStream,
}

const TAIL_MS: i64 = 200;

fn gap(elapsed: i64, streamed: bool) -> Gap {
    let keepalive = if streamed { 1200 } else { 600 };
    if elapsed <= TAIL_MS {
        Gap::DrainTail
    } else if elapsed <= keepalive {
        Gap::WarmIdle
    } else {
        Gap::CloseStream
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_playback_reset(empty_ms: &mut i32, reported: &mut bool) {
    *empty_ms = 0;
    *reported = false;
}

#[unsafe(no_mangle)]
pub extern "C" fn os_playback_step(empty_ms: &mut i32, step: i32) -> Gap {
    *empty_ms = empty_ms.saturating_add(step.max(1));
    gap((*empty_ms).into(), false)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_playback_tail_done(elapsed_ms: i64, reported: &mut bool) -> bool {
    if elapsed_ms <= TAIL_MS || *reported {
        return false;
    }
    *reported = true;
    true
}

#[derive(Default)]
#[repr(C)]
pub struct StreamTimer {
    last_ms: i64,
    elapsed_ms: i64,
    streamed: bool,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_playback_clock_reset(
    timer: &mut StreamTimer,
    reported: &mut bool,
    now_ms: i64,
    streamed: bool,
) {
    timer.last_ms = now_ms;
    timer.elapsed_ms = 0;
    timer.streamed = streamed;
    *reported = false;
}

#[unsafe(no_mangle)]
pub extern "C" fn os_playback_clock_empty(timer: &mut StreamTimer, now_ms: i64) -> Gap {
    timer.elapsed_ms = now_ms.saturating_sub(timer.last_ms).max(0);
    gap(timer.elapsed_ms, timer.streamed)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn one_meters_do_not_mix_processed_audio_back_into_the_first_mic() {
        let mut meters = [20.; 16];
        let mut power = [0.; 16];
        power[0] = 8192. * 8192. * 1024.;
        let inputs = [80., 110., 50., 70., 95., 100., 120., 200., 30., 10.];
        os_capture_levels(&mut meters, &power, 1, 1024, Some(&inputs));
        for (&raw, &meter) in inputs.iter().zip(&meters) {
            assert_eq!(meter, 20. * 0.55 + raw * 0.45);
        }
        assert_eq!(&meters[10..], &[16.; 6]);
        let last = meters;
        os_capture_levels(&mut meters, &power, 1, 1024, None);
        assert_eq!(meters[0], last[0] * 0.55 + 8192. * 0.45);
        assert_eq!(meters[7], last[7] * 0.8);
    }

    #[test]
    fn normal_alsa_meters_keep_the_same_smoothing_and_decay_on_idle() {
        let mut meters = [10.; 16];
        let power = std::array::from_fn(|i| (i * i * 512) as f64);
        os_capture_levels(&mut meters, &power, 16, 512, None);
        for (i, &meter) in meters.iter().enumerate() {
            assert_eq!(meter, 10. * 0.55 + i as f32 * 0.45);
        }
        let last = meters;
        os_capture_levels(&mut meters, &power, 16, 0, None);
        assert_eq!(meters, last.map(|v| v * 0.8));
    }
    #[test]
    fn peaks_and_hash_cover_the_full_range() {
        let v = inspect(&[i16::MIN, 0, i16::MAX]);
        assert_eq!(
            (v.min_sample, v.max_sample, v.max_abs),
            (-32768, 32767, 32768)
        );
        assert_ne!(v.hash, inspect(&[0, 0, i16::MAX]).hash);
        assert_eq!(inspect(&[]).sample_count, 0);
    }
    #[test]
    fn raw_mic_is_conservative_after_mute() {
        let mut state = SignalMonitor::default();
        for _ in 0..150 {
            os_capture_feed(&mut state, &inspect(&[0; 32]), false);
        }
        assert!(os_capture_stalled(&state, 150, true));
        assert!(!os_capture_feed(&mut state, &inspect(&[0; 32]), true));
        assert!(!os_capture_stalled(&state, 150, true));
    }
    #[test]
    fn no_recovery_storm() {
        let mut r = Recovery::default();
        let kind = Failure::DigitalSilenceBusy as i32;
        for i in 1..=10 {
            let when = i * 600_000;
            for _ in 0..5 {
                assert!(!os_recovery_record(
                    &mut r, kind, true, true, false, true, when
                ));
            }
            assert_eq!(
                os_recovery_record(&mut r, kind, true, true, false, true, when),
                i <= 6
            );
        }
        assert!(os_recovery_gave_up(&r));
        os_recovery_reset(&mut r, false);
        assert!(!os_recovery_gave_up(&r));
        assert_eq!(r.last_ms, 3_600_000);
    }
    #[test]
    fn proc_status_and_device_numbers_are_checked() {
        assert_eq!(owner_pid(b"owner_pid:\t1337\n"), Some(1337));
        assert_eq!(owner_pid(b"owner_pid: 9223372036854775808"), None);
        assert!(is_capture(b"/dev/snd/pcmC2D3c (deleted)", 2));
        assert!(!is_capture(b"/dev/snd/pcmC2D3p", 2));
        assert_eq!(holder_name(b"worker", b"/system/bin/rec\0--test"), b"rec");
    }
    #[test]
    fn no_wrapping_on_long_silence() {
        let mut ms = i32::MAX - 2;
        assert_eq!(os_playback_step(&mut ms, 50), Gap::CloseStream);
        let mut timer = StreamTimer::default();
        let mut done = true;
        os_playback_clock_reset(&mut timer, &mut done, 5, true);
        assert!(!done);
        assert_eq!(os_playback_clock_empty(&mut timer, 0), Gap::DrainTail);
        assert_eq!(os_playback_clock_empty(&mut timer, 205), Gap::DrainTail);
        assert_eq!(os_playback_clock_empty(&mut timer, 206), Gap::WarmIdle);
        assert!(os_playback_tail_done(timer.elapsed_ms, &mut done));
        assert!(!os_playback_tail_done(timer.elapsed_ms, &mut done));
        assert_eq!(os_playback_clock_empty(&mut timer, 1205), Gap::WarmIdle);
        assert_eq!(os_playback_clock_empty(&mut timer, 1206), Gap::CloseStream);
    }
}
