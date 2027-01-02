//! Allocation-free decisions for 16 kHz microphone windows. The HAL, ONNX and
//! playback clock remain on their own threads. No audio is copied or retained.
use core::slice;

#[repr(C)]
#[derive(Default)]
pub struct FloorGuard {
    samples: usize,
    minimum: f32,
    previous: f32,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ns_level(vendor_input: bool, clarity: bool) -> i32 {
    if vendor_input || clarity { 1 } else { 3 }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_voice_level(kind: u32, sensitivity: f32, floor: f32) -> f32 {
    let s = sensitivity.clamp(0.1, 1.);
    match kind {
        0 => 1600. + 1200. * s,
        1 => 1.80 + 2.80 * s,
        2 => 1.02f32.max(1.02 + 0.43 * s),
        3 => floor * (1.28 - s * 0.12) + 6.,
        4 => 85f32.max(floor * 1.45 + 8.),
        5 => 44f32.max(floor * 1.65 + 10.),
        _ => 0.,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_floor_observe(
    state: &mut FloorGuard,
    rms: f32,
    floor: f32,
    sensitivity: f32,
    count: usize,
    eligible: bool,
) -> f32 {
    if !eligible || rms <= os_voice_level(3, sensitivity, floor) {
        *state = FloorGuard::default();
        return rms;
    }
    state.minimum = if state.samples == 0 {
        rms
    } else {
        state.minimum.min(rms)
    };
    state.samples = state.samples.saturating_add(count);
    if state.samples >= 480 * 16 {
        state.previous = state.minimum;
        state.samples = 0;
    }
    if state.previous == 0. {
        floor
    } else {
        rms.min(1.15 * state.previous.min(state.minimum))
    }
}

/// # Safety
/// Caller lends count initialized, aligned samples from a single allocation
/// and two distinct writable floats disjoint from the input.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_window_energy(
    data: *const f32,
    count: usize,
    rms: &mut f32,
    peak: &mut f32,
) {
    if data.is_null() || count == 0 || count > isize::MAX as usize / size_of::<f32>() {
        (*rms, *peak) = (0., 0.);
        return;
    }
    // SAFETY: checked length; the HAL keeps the samples stable during this call.
    let samples = unsafe { slice::from_raw_parts(data, count) };
    let mut power = 0f64;
    let mut max = 0f32;
    for &v in samples {
        power += f64::from(v) * f64::from(v);
        max = max.max(v.abs());
    }
    *rms = (power / count as f64).sqrt() as f32 * 32768.;
    *peak = max * 32768.;
}

/// # Safety
/// Caller lends count readable f32 samples from a single allocation.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_window_sibilance(data: *const f32, count: usize) -> bool {
    if data.is_null() || count < 2 || count > isize::MAX as usize / size_of::<f32>() {
        return false;
    }
    // SAFETY: null and length guards above; data is a borrowed mic window.
    let samples = unsafe { slice::from_raw_parts(data, count) };
    samples
        .windows(2)
        .filter(|p| (p[0] < 0.) != (p[1] < 0.))
        .count()
        > count / 3
}

#[repr(C)]
#[derive(Default)]
pub struct IdleGate {
    stationary: f32,
    initialized: bool,
    hold: i32,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_gate_threshold(
    state: &IdleGate,
    sensitivity: i32,
    noise: f32,
    kind: u32,
) -> f32 {
    let s = sensitivity.clamp(10, 100) as f32 / 100.;
    let floor = if state.initialized {
        state.stationary
    } else {
        noise
    }
    .clamp(25., 800.);
    let wake = (floor * (1.25 - s * 0.12) + (16. - s * 6.)).max(40.);
    match kind {
        1 => 380f32.max(os_voice_level(4, 0., noise).max(wake) * 1.30),
        2 => 60f32.max(wake * 1.15),
        _ => wake,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_gate_skip(
    gate: &mut IdleGate,
    rms: f32,
    peak: f32,
    noise: f32,
    sensitivity: i32,
    playing: bool,
    busy: bool,
    hangover: i32,
    command: bool,
) -> bool {
    if playing {
        gate.hold = 0;
        return false;
    }
    if !gate.initialized {
        gate.stationary = if noise > 1. { rms.min(noise) } else { rms }.clamp(25., 800.);
        gate.initialized = true;
    } else if !busy && !command {
        let base = gate.stationary;
        gate.stationary = if rms < base {
            base * 0.88 + rms * 0.12
        } else if rms <= base * 1.65 + 15. {
            base * 0.992 + rms * 0.008
        } else {
            base
        }
        .clamp(20., 900.);
    }
    let threshold = os_gate_threshold(gate, sensitivity, noise, 0);
    if busy || hangover > 0 || command || rms > threshold || peak > 210f32.max(threshold * 4.4) {
        // Keep 22 windows (~700 ms) to bridge pauses between syllables.
        gate.hold = 22;
        false
    } else if gate.hold > 0 {
        gate.hold -= 1;
        false
    } else {
        true
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_vad_seconds(quick: bool) -> f32 {
    if quick { 20. } else { 6. }
}
#[unsafe(no_mangle)]
pub extern "C" fn os_vad_windows(quick: bool, samples: usize) -> usize {
    // Limit a continuous voiced stream to 70% of the Silero ring.
    os_vad_seconds(quick) as usize * 11200 / samples.max(1)
}
#[unsafe(no_mangle)]
pub extern "C" fn os_gate_confidence(configured: f32, sensitivity: i32) -> f32 {
    (configured * (0.95 - sensitivity.clamp(10, 100) as f32 / 100. * 0.35)).clamp(0.09, 0.35)
}
#[unsafe(no_mangle)]
pub extern "C" fn os_gate_calibrate(guard: bool, threshold: f32, score: f32) -> bool {
    guard && (threshold - 0.20).abs() < 1e-4 && (score - 1.5).abs() < 1e-4
}

/// # Safety
/// If present, data must point to count bytes readable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_gate_bias(data: *const u8, count: usize, sensitivity: i32) -> f32 {
    if sensitivity >= 80 && !data.is_null() && count <= isize::MAX as usize {
        // SAFETY: bounded immutable range borrowed from the keyword list.
        let mut words = unsafe { slice::from_raw_parts(data, count) };
        while let [rest @ .., b'\n' | b'\r'] = words {
            words = rest;
        }
        if words == "▁а ли са @алиса".as_bytes() {
            return 0.05;
        }
    }
    0.5
}

const CAP: usize = 96;
pub(crate) const WAKE_ATTACK: usize = 4;
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Frame {
    level: f32,
    audible: bool,
    voiced: bool,
    sibilant: bool,
    above_music_floor: bool,
}

#[repr(C)]
pub struct History {
    frames: [Frame; CAP],
    head: i32,
    count: i32,
}

#[derive(Clone, Copy, Default)]
struct Foreground {
    threshold: f32,
    adaptive: bool,
}
impl Foreground {
    fn has(self, f: Frame) -> bool {
        f.level >= self.threshold && (f.audible || (self.adaptive && f.above_music_floor))
    }
}

impl History {
    fn len(&self) -> usize {
        (self.count as usize).min(CAP)
    }
    #[inline]
    fn ago(&self, i: usize) -> Frame {
        self.frames[(self.head as usize % CAP + CAP - 1 - i) % CAP]
    }
    fn foreground(&self) -> Foreground {
        let n = self.len().min(56);
        if n == 0 {
            return Foreground::default();
        }
        let mut peak = 0f32;
        let mut levels = [0.; 56];
        for (i, dest) in levels[..n].iter_mut().enumerate() {
            *dest = self.ago(i).level;
            peak = peak.max(*dest);
        }
        let mut fg = Foreground {
            threshold: peak * 0.07,
            adaptive: false,
        };
        // The local lower quartile separates background music from a short
        // spoken command without requiring it to dominate the whole window.
        if n >= 10 {
            let bed = *levels[..n].select_nth_unstable_by(n / 4, f32::total_cmp).1;
            if peak >= bed * 1.45 {
                fg.adaptive = n >= 16 && bed >= 40.;
                let adaptive = bed + (peak - bed) * 0.38;
                fg.threshold = fg
                    .threshold
                    .max((peak * 0.82).min((bed * 1.25).max(adaptive)));
            }
        }
        fg
    }

    fn isolated(&self, fg: Foreground, begin: usize, word: &Word) -> bool {
        let Word {
            require_s,
            max_frames,
            min_gap,
            weak,
            guard,
        } = *word;
        if begin == self.len() || !(if weak { 2..=32 } else { 3..=30 }).contains(&begin) {
            return false;
        }
        let (mut voiced, mut hiss, mut gap, mut total) = (0, 0, 0, 0);
        let mut strong = false;
        let mut peak = 0f32;
        for i in begin..self.len() {
            let frame = self.ago(i);
            if fg.has(frame) {
                if (i - begin) as i32 >= max_frames {
                    return false;
                }
                gap = 0;
                total += 1;
                peak = peak.max(frame.level);
                strong |= frame.audible;
                voiced += i32::from(frame.voiced);
                hiss += i32::from(frame.sibilant && !frame.voiced);
                continue;
            }
            gap += 1;
            if gap < min_gap {
                continue;
            }
            let voice =
                voiced >= 2 || (voiced == 1 && hiss >= 1) || (weak && (voiced >= 1 || hiss >= 2));
            if !voice || total < if strong { 2 } else { 3 } {
                return false;
            }
            let onset = i - gap as usize;
            if guard && self.len() > onset + 12 {
                let conversation = (1..=12)
                    .filter(|j| {
                        let prior = self.ago(onset + j);
                        prior.voiced && prior.audible && prior.level >= peak * 0.5
                    })
                    .count();
                if conversation >= 10 {
                    return false;
                }
            }
            if require_s && onset - begin >= 6 {
                for j in 0..6 {
                    let start = self.ago(onset - j);
                    if fg.has(start) && start.sibilant {
                        return j < 3;
                    }
                }
            }
            return true;
        }
        false
    }

    fn trailing(&self, fg: Foreground, begin: usize, max_frames: i32, min_gap: i32) -> bool {
        if begin >= 3 || begin == self.len() {
            return false;
        }
        let mut gap = 0;
        for i in begin..self.len() {
            if fg.has(self.ago(i)) {
                if (i - begin) as i32 >= max_frames {
                    return false;
                }
                gap = 0;
            } else {
                gap += 1;
                if gap >= min_gap {
                    return true;
                }
            }
        }
        false
    }

    /// A music keyword can be in the middle of a sentence. Check the *whole*
    /// foreground utterance, including its soft syllables, before committing.
    /// Frames are 32 ms. 0 rejects, 1 accepts, 2 waits for the trailing pause.
    pub(crate) fn standalone_command(&self, limit: usize, initial_s: bool) -> u8 {
        self.standalone_since(limit, initial_s, CAP)
    }

    /// Reject speech that started before the first matching Sherpa token.
    /// This also catches a negation immediately preceding a valid phrase.
    pub(crate) fn standalone_since(&self, limit: usize, initial_s: bool, oldest: usize) -> u8 {
        self.standalone_window(limit, initial_s, oldest, 0)
    }
    /// In reverse history, the first audible frame cannot be older than
    /// 'oldest' and the last one cannot be more recent than 'newest'.
    pub(crate) fn standalone_window(
        &self,
        limit: usize,
        initial_s: bool,
        oldest: usize,
        newest: usize,
    ) -> u8 {
        let n = self.len();
        if n < 12 {
            return 0;
        }
        let mut levels = [0f32; CAP];
        for (i, dst) in levels[..n].iter_mut().enumerate() {
            *dst = self.ago(i).level;
        }
        let peak = levels[..n.min(56)].iter().copied().fold(0., f32::max);
        let bed = *levels[..n].select_nth_unstable_by(n / 4, f32::total_cmp).1;
        // A percentage of the loudest vowel alone splits speech at unstressed
        // syllables. Only subtract a varying background if one is audible.
        let adaptive = bed >= 40. && peak >= bed * 1.45;
        let threshold = (peak * 0.09).max(bed * 1.28);
        let foreground = Foreground {
            threshold: if adaptive {
                threshold.max(bed + (peak - bed) * 0.30)
            } else {
                threshold
            },
            adaptive,
        };
        let Some(end) = (0..n).find(|&i| foreground.has(self.ago(i))) else {
            return 0;
        };
        if end > 34 || end < newest {
            return 0;
        }
        // A noisy room must not shorten the *pause* separating words.
        // 14 frames before the phrase and 16 after keep a short comma
        // ("тише воды, ниже травы") from acting as an end of command.
        let gap_needed = 14;
        let (mut gap, mut voiced, mut hiss, mut total) = (0, 0, 0, 0);
        for i in end..n {
            let f = self.ago(i);
            if foreground.has(f) {
                if i > oldest || i - end >= limit {
                    return 0;
                }
                gap = 0;
                voiced += usize::from(f.voiced);
                hiss += usize::from(f.sibilant && !f.voiced);
                total += 1;
            } else {
                gap += 1;
                if gap < gap_needed {
                    continue;
                }
                if total < 2 || voiced == 0 || (voiced == 1 && hiss == 0) {
                    return 0;
                }
                let onset = i - gap;
                if initial_s
                    && onset - end >= 6
                    && let Some(first) = (0..6).find(|&j| {
                        let start = self.ago(onset - j);
                        foreground.has(start) && start.sibilant
                    })
                    && first >= 3
                {
                    return 0;
                }
                return if end < 16 { 2 } else { 1 };
            }
        }
        0
    }

    fn delayed(&self) -> bool {
        if self.len() < 52 {
            return false;
        }
        let threshold = self.peak(52);
        let end = (0..38)
            .take_while(|&i| self.ago(i).level < threshold * 0.35)
            .count();
        if !(8..38).contains(&end) {
            return false;
        }
        let mut begin = end;
        let mut strong = 0;
        while begin < self.len() && begin - end <= 32 && self.ago(begin).level >= threshold * 0.35 {
            let f = self.ago(begin);
            begin += 1;
            strong += i32::from(f.audible && f.voiced && f.level >= threshold * 0.5);
        }
        strong >= 6
            && begin - end <= 32
            && begin + 8 <= self.len()
            && (begin..begin + 8).all(|i| self.ago(i).level < threshold * 0.35)
    }

    fn peak(&self, n: usize) -> f32 {
        (0..n.min(self.len()))
            .map(|i| self.ago(i).level)
            .fold(0., f32::max)
    }

    /// Two strong 32 ms frames after sustained background audio. The guard
    /// frame between them and the reference may already contain the vowel.
    /// Retain the full history for the independent mention/command filters.
    pub(crate) fn foreground_onset(&self, offset: usize, require_voice: bool) -> bool {
        if self.len().saturating_sub(offset) < 23 {
            return false;
        }
        let a = self.ago(offset);
        let b = self.ago(offset + 1);
        let high = a.level.min(b.level);
        if !a.above_music_floor
            || !b.above_music_floor
            || high < 160.
            || self.ago(offset + 2).level.min(self.ago(offset + 3).level) * 2. >= high
        {
            return false;
        }
        let mut energy = 0.;
        let mut audible = 0;
        for i in offset + 3..offset + 23 {
            let f = self.ago(i);
            if high < f.level * 1.22 {
                return false;
            }
            energy += f.level * f.level;
            audible += i32::from(if require_voice {
                f.audible && f.voiced
            } else {
                f.above_music_floor
            });
        }
        if require_voice
            && (offset + 23..self.len().min(offset + 28)).any(|i| high < self.ago(i).level * 1.22)
        {
            return false;
        }
        audible >= 8 && high * high > energy * (2.15 * 2.15 / 20.)
    }

    // Called only for a confirmed attack within the first encoder shift.
    // Avoid resetting when the last vowel gets louder just after the /s/.
    pub(crate) fn follows_fricative(&self) -> bool {
        (3..8.min(self.len()))
            .filter(|&i| {
                let f = self.ago(i);
                f.sibilant && f.voiced && f.above_music_floor
            })
            .nth(1)
            .is_some()
    }

    fn new_speaker(&self, start_ms: i32) -> bool {
        // After replaying the attack, Sherpa first decodes at 800 ms.
        // Its token timestamp can move with beam pruning. The capture
        // boundary itself remains exact, even when the stream wraps.
        const ATTACK_AGO: usize = 800 / 32 - WAKE_ATTACK;
        if !(480..=800).contains(&start_ms) || !self.foreground_onset(ATTACK_AGO, true) {
            return false;
        }
        let peak = self.peak(ATTACK_AGO + 2);
        // Include another 160 ms so that a pause between two equally loud
        // words is not mistaken for a speaker stepping in from the foreground.
        (ATTACK_AGO + 3..self.len().min(ATTACK_AGO + 28)).all(|i| peak >= 1.5 * self.ago(i).level)
    }

    // The first token can be reported at the next encoder boundary. Only
    // reconsider a mention when the entire utterance is present: silence,
    // a single uninterrupted word with a fricative and a final vowel,
    // then silence again. Never wait for more audio to prove isolation.
    fn isolated_at_boundary(&self, start_ms: i32) -> bool {
        if !(640..=800).contains(&start_ms) {
            return false;
        }
        let n = self.len();
        let tail = (0..n).take_while(|&i| !self.ago(i).audible).count();
        if tail < 4 || tail >= start_ms as usize / 32 {
            return false;
        }
        let length = (tail..n).take_while(|&i| self.ago(i).audible).count();
        let onset = tail + length;
        if !(10..=32).contains(&length)
            || onset + 12 > n
            || (onset..onset + 12).any(|i| self.ago(i).audible)
        {
            return false;
        }
        let mut word = (tail..onset).rev().map(|i| self.ago(i)).peekable();
        let mut vowel = 0;
        while let Some(f) = word.next_if(|f| !f.sibilant) {
            vowel += u8::from(f.voiced);
        }
        let mut hiss = 0;
        while word.next_if(|f| f.sibilant).is_some() {
            hiss += 1;
        }
        let mut ending = 0;
        for f in word {
            if f.sibilant {
                return false;
            }
            ending += u8::from(f.voiced);
        }
        vowel >= 5 && hiss >= 2 && ending >= 2
    }

    fn soft_tail(&self, span: usize) -> bool {
        // Silero can first assert speech on the last loud vowel. Count the
        // weaker voiced consonants only in a bounded window after that vowel,
        // and never lower the floor for triggering the decoder itself.
        let Some(vowel) = (0..span).find(|&i| {
            let f = self.ago(i);
            f.audible && f.voiced
        }) else {
            return false;
        };
        let (mut voice, mut hiss) = (0, 0);
        for i in vowel.saturating_sub(14)..vowel {
            let f = self.ago(i);
            if f.voiced && f.above_music_floor {
                voice += 1;
                hiss += u8::from(f.sibilant);
            }
        }
        voice >= 6 && hiss >= 2
    }
}

/// The speaker can be playing even when echo cancellation has left only
/// silence. Feeding those frames to KWS forever makes the decoder alignment
/// depend on how long the track has been playing. Keep Silero and the
/// circular pre-roll, but let KWS drain its normal 960 ms tail in that case.
/// Use a low, capped floor: music, quiet words and short transients still
/// start a stream even if Silero is uncertain or the noise estimate is high.
#[unsafe(no_mangle)]
pub extern "C" fn os_wake_playback_signal(rms: f32, peak: f32, floor: f32, voiced: bool) -> bool {
    // Silero can keep its speech flag set for more than two seconds
    // after a word has ended. A latched flag by itself is not a new
    // syllable. Keep the lower threshold for a faint voiced consonant,
    // but let the normal tail expire on echo-cancelled room noise.
    peak >= 144.
        || rms >= (floor * 1.35).clamp(24., 32.)
        || voiced && (peak >= 72. || rms >= (floor * 1.12).clamp(22., 24.))
}

/// Continuous speaker playback otherwise retains Sherpa state indefinitely.
/// Prefer a full quiet decoder tail. A single dip between syllables or right
/// at the last phoneme is too early: the last encoder chunk is still pending.
/// Keep the original hard upper bound for persistently loud backgrounds.
pub(crate) fn os_wake_rollover(
    h: &History,
    windows: i32,
    mean: f32,
    avg: f32,
    pending: bool,
) -> bool {
    const BEGIN: i32 = 937; // ~30 s
    const LIMIT: i32 = 1_250; // 40 s
    const QUIET: usize = 30; // 960 ms, as for the normal KWS hangover
    if windows >= LIMIT {
        return true;
    }
    if windows < BEGIN || pending || mean > avg * 0.85 || h.len() < QUIET {
        return false;
    }
    (0..QUIET).all(|i| {
        let f = h.ago(i);
        !f.audible && !(f.above_music_floor && (f.voiced || f.sibilant))
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn os_history_push(
    h: &mut History,
    rms: f32,
    floor: f32,
    voiced: bool,
    sibilant: bool,
) {
    let index = h.head as usize % CAP;
    h.frames[index] = Frame {
        level: rms,
        audible: rms >= 32f32.max(floor * 1.65),
        voiced,
        sibilant,
        above_music_floor: rms >= 40f32.max(floor * 1.25),
    };
    h.head = ((index + 1) % CAP) as i32;
    h.count = (h.len() + 1).min(CAP) as i32;
}

#[unsafe(no_mangle)]
pub extern "C" fn os_history_foreground(h: &History, adaptive: &mut bool) -> f32 {
    let fg = h.foreground();
    *adaptive = fg.adaptive;
    fg.threshold
}

#[unsafe(no_mangle)]
pub extern "C" fn os_history_delayed(h: &History) -> bool {
    h.delayed()
}

struct Word {
    require_s: bool,
    max_frames: i32,
    min_gap: i32,
    weak: bool,
    guard: bool,
}

// Compute the percentile only once, including the Wait case. Bits 0 and 1
// report isolation and a potentially unfinished word independently.
#[unsafe(no_mangle)]
pub extern "C" fn os_history_music(
    h: &History,
    require_s: bool,
    max_frames: i32,
    min_gap: i32,
    weak: bool,
    guard: bool,
) -> u8 {
    let fg = h.foreground();
    let begin = (0..h.len()).take_while(|&i| !fg.has(h.ago(i))).count();
    let isolated = h.isolated(
        fg,
        begin,
        &Word {
            require_s,
            max_frames,
            min_gap,
            weak,
            guard,
        },
    );
    let tail = h.trailing(fg, begin, max_frames, min_gap);
    u8::from(isolated) | (u8::from(tail) << 1)
}

#[repr(i32)]
#[derive(PartialEq, Debug)]
pub enum Address {
    Accept,
    NoSpeech,
    Mention,
}

pub(crate) const ADDRESS_LIMIT_MS: i32 = 2000;

#[unsafe(no_mangle)]
pub extern "C" fn os_history_address(
    h: &History,
    start_ms: i32,
    playback: bool,
    sensitivity: i32,
    music: bool,
) -> Address {
    let n = h.len();
    let span = ((start_ms / 32 + 3).clamp(38, CAP as i32) as usize).min(n);
    let (mut audible, mut voiced, mut whisper) = (0, 0, 0);
    let mut peak = 0f32;
    for i in 0..span {
        let f = h.ago(i);
        audible += i32::from(f.audible);
        voiced += i32::from(f.audible && f.voiced);
        whisper += i32::from(f.audible && f.sibilant);
        peak = peak.max(f.level);
    }
    let uncertain = !(0..=ADDRESS_LIMIT_MS).contains(&start_ms);
    if audible < 3 {
        return Address::NoSpeech;
    }
    if !playback && voiced < 2 {
        let soft =
            whisper >= 2 || (voiced == 1 && sensitivity >= 80 && !uncertain && h.soft_tail(span));
        if audible < 5 || !soft {
            return Address::NoSpeech;
        }
    }
    if (playback || uncertain)
        && (sensitivity < 80
            || (uncertain && n < 52)
            || (uncertain && music && playback && h.delayed()))
    {
        return Address::Accept;
    }
    let begin = if uncertain {
        28
    } else {
        (start_ms / 32 + 3) as usize
    };
    if playback || uncertain {
        peak = h.peak(begin)
    }
    let (mut speech, mut gap, mut sustained, mut continuous) = (0, 0, 0, 0);
    let mut preceding = 0f32;
    let mut power = 0f64;
    // At rest allow a short pause before a name inside a sentence. Decoder
    // jumps up to a chunk long are common for the first reported token.
    // Preserve the shorter pause during playback and for unknown timestamps.
    let gap_limit = if playback || uncertain || sensitivity < 80 {
        7
    } else {
        11
    };
    for i in begin..n.min(begin + 21) {
        let f = h.ago(i);
        if gap < gap_limit {
            if f.audible {
                gap = 0;
                speech += i32::from(f.voiced);
                preceding = preceding.max(f.level);
            } else {
                gap += 1
            }
        }
        if f.audible && f.voiced {
            sustained += i32::from(peak < 1.65 * f.level);
            let clipped = f64::from(peak.min(f.level));
            power += clipped * clipped;
            continuous += 1;
        }
    }
    let mention = if playback || uncertain {
        (!uncertain
            && continuous >= 19
            && speech >= 19
            && sustained >= 4
            && power * 4. >= 21. * f64::from(peak) * f64::from(peak))
            || if uncertain {
                speech >= 17 && sustained >= 12
            } else {
                speech >= 12 && sustained >= 8
            }
    } else {
        speech >= 6 && peak < 2.5 * preceding
    };
    if !mention {
        return Address::Accept;
    }
    // A second speaker can address the station over an ongoing conversation.
    // Recheck the attack near the first token only. An unrelated loud syllable
    // elsewhere in the history must not clear a mention.
    if sensitivity >= 80
        && ((!playback || music) && h.new_speaker(start_ms)
            || !playback && h.isolated_at_boundary(start_ms))
    {
        return Address::Accept;
    }
    Address::Mention
}

#[cfg(test)]
mod tests {
    use super::*;
    impl Default for History {
        fn default() -> Self {
            Self {
                frames: [Frame::default(); CAP],
                head: 0,
                count: 0,
            }
        }
    }

    #[test]
    fn a_louder_last_vowel_should_not_reset_a_short_name() {
        let history = |prior: usize, hiss: bool| {
            let mut h = History::default();
            for _ in 0..96 {
                os_history_push(&mut h, 22., 30., false, false);
            }
            for _ in 0..prior {
                os_history_push(&mut h, 400., 30., true, false);
            }
            for _ in 0..3 {
                os_history_push(&mut h, 170., 30., true, hiss);
            }
            for _ in 0..2 {
                os_history_push(&mut h, 1_500., 30., true, false);
            }
            h
        };
        assert!(history(9, true).foreground_onset(0, true));
        assert!(history(9, true).follows_fricative());
        assert!(!history(9, false).follows_fricative());
        assert!(!History::default().follows_fricative());
    }

    #[test]
    fn idle_noise_yields_to_nearby_speech() {
        let mut idle = IdleGate::default();
        for _ in 0..200 {
            assert!(os_gate_skip(
                &mut idle, 160., 610., 160., 80, false, false, 0, false
            ))
        }
        assert!(!os_gate_skip(
            &mut idle, 235., 650., 160., 80, false, false, 0, false
        ));
        for _ in 0..22 {
            assert!(!os_gate_skip(
                &mut idle, 160., 610., 160., 80, false, false, 0, false
            ))
        }
        assert!(os_gate_skip(
            &mut idle, 160., 610., 160., 80, false, false, 0, false
        ));
    }
    #[test]
    fn only_drain_in_quiet_echo_cancelled_playback() {
        for floor in [0., 16., 21., 90., 300.] {
            assert!(!os_wake_playback_signal(22., 85., floor, false));
            assert!(os_wake_playback_signal(32., 90., floor, false));
            assert!(os_wake_playback_signal(16., 150., floor, false));
            assert!(os_wake_playback_signal(16., 80., floor, true));
        }
    }

    #[test]
    fn lingering_vad_cannot_bridge_two_utterances_over_a_quiet_bed() {
        let mut tail = 30;
        for i in 0..66 {
            // The recorded classifier stayed high even after 66 quiet
            // windows. Closing the decoder must not require it to reset.
            let r = 20.25 + (i % 3) as f32 * 0.25;
            if os_wake_playback_signal(r, 35., 21., true) {
                tail = 30;
            } else if tail > 0 {
                tail -= 1;
            }
        }
        assert_eq!(tail, 0);
        assert!(os_wake_playback_signal(23.6, 51., 21., true));
        assert!(os_wake_playback_signal(16., 72., 90., true));
        assert!(!os_wake_playback_signal(0., 0., 0., true));
    }

    #[test]
    fn decoder_refresh_leaves_the_end_of_a_word_for_the_old_stream() {
        let mut h = History::default();
        for _ in 0..96 {
            os_history_push(&mut h, 18., 24., false, false);
        }
        assert!(!os_wake_rollover(&h, 936, 0., 1., false));
        assert!(os_wake_rollover(&h, 937, 0., 1., false));
        for _ in 0..37 {
            os_history_push(&mut h, 680., 24., true, false);
        }
        // This is where a single dip discarded "убавь громкость".
        for i in 0..29 {
            os_history_push(&mut h, 18., 24., false, false);
            assert!(!os_wake_rollover(&h, 937 + i, 0., 1., false));
        }
        os_history_push(&mut h, 18., 24., false, false);
        assert!(os_wake_rollover(&h, 966, 0., 1., false));
        assert!(!os_wake_rollover(&h, 966, 0., 1., true));
        os_history_push(&mut h, 900., 24., true, true);
        assert!(!os_wake_rollover(&h, 1249, 0., 1., false));
        assert!(os_wake_rollover(&h, 1250, 1., 1., false));
    }

    #[test]
    fn suppress_continuous_speech_not_an_isolated_name() {
        let mut h = History::default();
        assert_eq!(
            os_history_address(&h, 400, false, 80, false),
            Address::NoSpeech
        );
        for _ in 0..100 {
            os_history_push(&mut h, 90., 25., true, false)
        }
        assert_eq!(
            os_history_address(&h, 400, false, 80, false),
            Address::Mention
        );
        for _ in 0..25 {
            os_history_push(&mut h, 0., 20., false, false)
        }
        for _ in 0..7 {
            os_history_push(&mut h, 240., 25., true, true)
        }
        assert_eq!(
            os_history_address(&h, 400, false, 80, false),
            Address::Accept
        );
        assert_eq!(os_history_music(&h, false, 18, 5, false, true), 2);
        for _ in 0..3 {
            os_history_push(&mut h, 0., 20., false, false)
        }
        assert_eq!(os_history_music(&h, false, 18, 5, false, true), 1);
    }
    #[test]
    fn a_single_delayed_name_must_not_be_confused_with_a_sentence() {
        let utterance = |before: usize, first: usize, hiss: usize, last: usize, after: usize| {
            let mut h = History::default();
            for _ in 0..before {
                os_history_push(&mut h, 17., 30., false, false);
            }
            for _ in 0..first {
                os_history_push(&mut h, 400., 30., true, false);
            }
            for _ in 0..hiss {
                os_history_push(&mut h, 111., 30., true, true);
            }
            for _ in 0..last {
                os_history_push(&mut h, 410., 30., true, false);
            }
            for _ in 0..after {
                os_history_push(&mut h, 19., 30., true, false);
            }
            h
        };
        let h = utterance(80, 15, 3, 3, 18);
        assert_eq!(
            os_history_address(&h, 800, false, 85, false),
            Address::Accept
        );
        assert_eq!(
            os_history_address(&h, 760, false, 85, false),
            Address::Accept
        );
        assert_eq!(
            os_history_address(&h, 800, false, 70, false),
            Address::Mention
        );
        for bad in [
            utterance(4, 15, 3, 3, 18),
            utterance(80, 15, 0, 6, 18),
            utterance(80, 15, 5, 1, 18),
            utterance(80, 31, 3, 3, 18),
            utterance(80, 29, 3, 6, 0),
        ] {
            assert_eq!(
                os_history_address(&bad, 800, false, 85, false),
                Address::Mention
            );
        }
        let mut two = utterance(80, 15, 3, 3, 18);
        // A second speech fragment, even if separated by a short pause,
        // must not be reclassified as a standalone name.
        let old = (two.head as usize + CAP - 43) % CAP;
        two.frames[old] = two.ago(20);
        assert_eq!(
            os_history_address(&two, 800, false, 85, false),
            Address::Mention
        );
    }

    #[test]
    fn voice_at_the_tail_must_follow_a_clear_vowel() {
        let mut h = History::default();
        for _ in 0..4 {
            os_history_push(&mut h, 120., 60., false, false);
        }
        os_history_push(&mut h, 120., 60., true, false);
        for i in 0..5 {
            os_history_push(&mut h, 80., 60., true, i < 2);
        }
        assert_eq!(
            os_history_address(&h, 800, false, 85, false),
            Address::NoSpeech
        );
        os_history_push(&mut h, 80., 60., true, false);
        assert_eq!(
            os_history_address(&h, 800, false, 85, false),
            Address::Accept
        );
        assert_eq!(
            os_history_address(&h, 800, false, 60, false),
            Address::NoSpeech
        );
        assert_eq!(
            os_history_address(&h, -1, false, 85, false),
            Address::NoSpeech
        );
        // A separate sound well after an unsupported vowel is not a tail.
        let mut h = History::default();
        for _ in 0..4 {
            os_history_push(&mut h, 120., 60., false, false);
        }
        os_history_push(&mut h, 120., 60., true, false);
        for _ in 0..16 {
            os_history_push(&mut h, 0., 60., false, false);
        }
        for _ in 0..6 {
            os_history_push(&mut h, 88., 60., true, true);
        }
        assert_eq!(
            os_history_address(&h, 800, false, 85, false),
            Address::NoSpeech
        );
    }

    #[test]
    fn second_speaker_requires_a_fresh_local_attack() {
        let build = |previous, since| {
            let mut h = History::default();
            for _ in 0..114 {
                os_history_push(&mut h, 420., 50., true, false);
            }
            os_history_push(&mut h, previous, 50., true, false);
            for _ in 0..24 {
                os_history_push(&mut h, 420., 50., true, false);
            }
            for _ in 0..2 {
                os_history_push(&mut h, 970., 50., true, false);
            }
            for _ in 0..since {
                os_history_push(&mut h, 490., 50., true, false);
            }
            h
        };
        let h = build(420., 21);
        assert_eq!(
            os_history_address(&h, 800, false, 85, false),
            Address::Accept
        );
        assert_eq!(
            os_history_address(&h, 800, false, 79, false),
            Address::Mention
        );
        for other in [build(420., 20), build(420., 22), build(870., 21)] {
            assert_eq!(
                os_history_address(&other, 800, false, 85, false),
                Address::Mention
            );
        }
    }

    #[test]
    fn short_pause_in_a_sentence_does_not_make_a_name_an_address() {
        for pause in [7, 10, 11] {
            let mut h = History::default();
            for _ in 0..20 {
                os_history_push(&mut h, 250., 50., true, false);
            }
            for _ in 0..pause {
                os_history_push(&mut h, 35., 50., false, false);
            }
            for _ in 0..18 {
                os_history_push(&mut h, 290., 50., true, false);
            }
            let expected = if pause < 11 {
                Address::Mention
            } else {
                Address::Accept
            };
            assert_eq!(os_history_address(&h, 480, false, 85, false), expected);
        }
    }

    #[test]
    fn long_running_buffers_stay_bounded() {
        assert_eq!(os_vad_windows(false, 512), 131);
        assert_eq!(os_vad_windows(true, 512), 437);
        let mut h = History::default();
        for i in 0..1000 {
            os_history_push(&mut h, i as f32, 25., false, false)
        }
        assert_eq!(h.len(), CAP);
        assert_eq!(h.ago(0).level, 999.);
        assert_eq!(h.ago(95).level, 904.);
    }
    #[test]
    fn held_voice_does_not_immediately_raise_the_floor() {
        let mut gate = FloorGuard::default();
        for _ in 0..15 {
            assert_eq!(os_floor_observe(&mut gate, 150., 40., 1., 480, true), 40.)
        }
        assert_eq!(os_floor_observe(&mut gate, 150., 40., 1., 480, true), 150.);
        assert_eq!(os_floor_observe(&mut gate, 0., 40., 1., 480, false), 0.);
        assert_eq!(gate.samples, 0);
    }
}
