//! One playback worker, one filter graph. It retains separate resampler
//! history for streamed replies, system sounds and Wyoming utterances.
//! The caller owns all buffers. Work space is independent of packet length.
use crate::{
    compressor::{self, Compressor},
    eq16::Eq16,
    limiter::{self, Limiter},
    pcm::{self, Converter, Input, separate, valid},
};
mod speech;

const BLOCK: usize = 480;
const EQ: u32 = 1;
const COMPRESS: u32 = 2;
const LIMIT: u32 = 4;
const TRUE_PEAK: u32 = 8;
const X8: u32 = 16;
const IDLE: u32 = 32;
const UTTERANCE: u32 = 64;
const SPEECH: u32 = 128;
const STREAM: u32 = 1;
const WYOMING: u32 = 2;
const MEASUREMENT: u32 = 3;

#[repr(C)]
pub struct Profile {
    gains: [f64; 16],
    pre_db: f64,
    amount: f64,
    ceiling: f64,
    voice: f64,
    compressor: u32,
    limiter: u32,
    flags: u32,
    source: u32,
    epoch: u64,
}

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Meters {
    compressor: f64,
    limiter: f64,
    peak: f64,
    momentary: f64,
    short: f64,
    active: u32,
    reserved: u32,
}

impl Default for Meters {
    fn default() -> Self {
        Self {
            compressor: 0.,
            limiter: 0.,
            peak: -120.,
            momentary: -70.,
            short: -70.,
            active: 0,
            reserved: 0,
        }
    }
}

struct Filters {
    speech: speech::Envelope,
    eq: Eq16,
    compressor: Compressor,
    limiter: Limiter,
    seed: u64,
    active: u32,
}

struct Plan {
    pre: f64,
    voice: f64,
    speech_ceiling: Option<f64>,
    dither: bool,
}

impl Filters {
    fn configure(&mut self, p: &Profile, rate: i32, reset: bool) -> Plan {
        let normal = p.source != MEASUREMENT;
        let flags = if normal { p.flags } else { 0 };
        let mut active = 0;
        if flags & EQ != 0 {
            self.eq.configure(&p.gains, 2.1, 48000.);
            if self.eq.active() {
                active |= EQ;
            }
        }
        if flags & COMPRESS != 0 && p.amount > 0.01 {
            active |= COMPRESS;
        }
        if flags & LIMIT != 0 {
            active |= LIMIT;
        }
        let changed = self.active ^ active;
        if reset || changed & EQ != 0 {
            self.eq.reset();
        }
        if reset || changed & COMPRESS != 0 {
            self.compressor.reset();
        }
        if reset || changed & LIMIT != 0 {
            self.limiter.reset();
        }
        self.active = active;
        if active & COMPRESS != 0 {
            self.compressor
                .set(compressor::Settings::studio(p.amount, p.compressor));
        }
        if active & LIMIT != 0 {
            self.limiter.set(limiter::Settings::studio(
                p.ceiling,
                p.limiter,
                flags & TRUE_PEAK != 0,
                flags & X8 != 0,
            ));
        }
        let pre = if normal && p.pre_db.is_finite() && p.pre_db.abs() > 0.05 {
            10.0_f64.powf(p.pre_db.clamp(-6., 6.) / 20.)
        } else {
            1.
        };
        let voice = if matches!(p.source, STREAM | WYOMING)
            && p.voice.is_finite()
            && (p.voice - 1.).abs() > 0.01
        {
            p.voice.clamp(0.10, 4.)
        } else {
            1.
        };
        // Preserve the TPDF sequence even at compressor amount zero.
        let dither = normal && (rate != 48000 || pre != 1. || active != 0 || flags & COMPRESS != 0);
        // STREAM also carries clocked music. Only protect tagged replies
        // and Wyoming, leaving the 48 kHz unity bypass bit exact.
        let protect =
            p.source == WYOMING || (p.source == STREAM && (flags & SPEECH != 0 || voice != 1.));
        if reset || !protect || flags & UTTERANCE != 0 {
            self.speech.reset();
        }
        let speech_ceiling = (protect && (dither || voice != 1.)).then(|| {
            if active & LIMIT != 0 {
                let db = if p.ceiling.is_finite() {
                    p.ceiling.clamp(-6., -0.05)
                } else {
                    -1.
                };
                10_f64.powf(db / 20.).min(0.96)
            } else {
                0.96
            }
        });
        Plan {
            pre,
            voice,
            speech_ceiling,
            dither,
        }
    }

    fn apply(
        &mut self,
        plan: &Plan,
        left: &mut [f64],
        right: &mut [f64],
        out: &mut [i16],
        meters: &mut Meters,
    ) {
        if plan.pre != 1. {
            for x in left.iter_mut().chain(right.iter_mut()) {
                *x *= plan.pre;
            }
        }
        if self.active & EQ != 0 {
            self.eq.process(left, right);
        }
        if self.active & COMPRESS != 0 {
            meters.compressor = meters.compressor.max(self.compressor.process(left, right));
        }
        if self.active & LIMIT != 0 {
            let block = self.limiter.process_linked(left, right);
            meters.limiter = meters.limiter.max(block.reduction);
            meters.peak = meters.peak.max(block.peak);
            meters.momentary = block.momentary;
            meters.short = block.short;
        }
        if let Some(ceiling) = plan.speech_ceiling {
            self.speech.apply(left, right, plan.voice, ceiling);
        }
        if plan.dither {
            pcm::write::<true>(left, right, out, &mut self.seed);
        } else {
            pcm::write::<false>(left, right, out, &mut self.seed);
        }
    }
}

pub struct Studio {
    music_table: pcm::MusicTable,
    oneshot: Converter,
    stream: Converter,
    wyoming: Converter,
    filters: Filters,
    left: [f64; BLOCK],
    right: [f64; BLOCK],
    epoch: u64,
}

const _: () = {
    assert!(size_of::<Studio>() <= 136 * 1024);
    assert!(align_of::<Studio>() <= 8);
    assert!(size_of::<Profile>() == 184);
    assert!(size_of::<Meters>() == 48);
};

impl Studio {
    fn render(
        &mut self,
        mut input: Input,
        p: &Profile,
        samples: &[i16],
        output: &mut [i16],
    ) -> Option<(usize, Meters)> {
        let changed = self.epoch != p.epoch;
        let idle = p.flags & IDLE != 0 && p.source != MEASUREMENT;
        let keep = match p.source {
            STREAM => !changed && !idle,
            WYOMING => !changed && p.flags & UTTERANCE == 0,
            0 | MEASUREMENT => false,
            _ => return None,
        };
        input.continuous = i32::from(keep);
        let source = match p.source {
            STREAM => &self.stream,
            WYOMING => &self.wyoming,
            _ => &self.oneshot,
        };
        let frames = source.count(&input)?;
        let output = output.get_mut(..frames.checked_mul(2)?)?;

        // After this point validation is complete. A rejected packet cannot
        // change a delay line, a fractional cursor or the dither sequence.
        if self.filters.seed == 0 {
            self.filters.seed = 0x9E37_79B9_7F4A_7C15;
        }
        if changed || idle {
            self.stream.reset();
        }
        if changed || p.flags & UTTERANCE != 0 {
            self.wyoming.reset();
        }
        self.epoch = p.epoch;
        let converter = match p.source {
            STREAM => &mut self.stream,
            WYOMING => &mut self.wyoming,
            _ => &mut self.oneshot,
        };
        converter.prepare(&input);
        // Even a history-only packet can disable an effect or change the
        // current epoch. Discard its delay line before processing resumes.
        let plan = self.filters.configure(p, input.rate, changed || idle);
        let mut meters = Meters::default();
        if frames == 0 {
            // A downsampled packet can consist solely of history samples.
            converter.fill(samples, &mut [], &mut []);
            return Some((0, meters));
        }
        meters.active = self.filters.active;
        if input.rate == 48000 && !plan.dither && plan.voice == 1. {
            // No DSP or rate conversion. Copy stereo exactly, duplicate mono,
            // or select the front pair from a multichannel input.
            if input.channels == 2 {
                output.copy_from_slice(samples);
            } else {
                let right = usize::from(input.channels > 1);
                for (src, dst) in samples
                    .chunks_exact(input.channels as usize)
                    .zip(output.as_chunks_mut::<2>().0)
                {
                    dst[0] = src[0];
                    dst[1] = src[right];
                }
            }
            return Some((frames, meters));
        }
        let mut consumed = 0;
        for chunk in output.chunks_mut(2 * BLOCK) {
            let n = chunk.len() / 2;
            let (left, right) = (&mut self.left[..n], &mut self.right[..n]);
            consumed +=
                converter.render_music(&samples[consumed..], left, right, &mut self.music_table);
            self.filters.apply(&plan, left, right, chunk, &mut meters);
        }
        debug_assert_eq!(consumed, samples.len());
        Some((frames, meters))
    }
}

/// # Safety
/// Caller provides a unique zeroed or initialized 136 KiB studio buffer, a valid
/// input descriptor and sample span, a separate profile, output storage for
/// capacity stereo frames and a meter destination. No writable arguments alias.
/// Returns the actual number of frames, or usize::MAX on invalid input.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_studio_render(
    state: *mut Studio,
    input: *const Input,
    profile: *const Profile,
    output: *mut i16,
    capacity: usize,
    meters: *mut Meters,
) -> usize {
    if !valid(state, 1)
        || !valid(input, 1)
        || !valid(profile, 1)
        || !valid(meters, 1)
        || capacity > isize::MAX as usize / (2 * size_of::<i16>())
        || !valid(output, 2 * capacity)
    {
        return usize::MAX;
    }
    // SAFETY: descriptors are initialized and readable for this call.
    let (input, profile) = unsafe { (*input, &*profile) };
    if input.frames == 0 || input.channels <= 0 || input.rate <= 0 {
        return usize::MAX;
    }
    let Some(n) = input.frames.checked_mul(input.channels as usize) else {
        return usize::MAX;
    };
    if !valid(input.samples, n) || !separate(input.samples, n, output, capacity * 2) {
        return usize::MAX;
    }
    // SAFETY: checked counts, alignment and sample/output separation above.
    let (state, samples, buffer) = unsafe {
        (
            &mut *state,
            std::slice::from_raw_parts(input.samples, n),
            std::slice::from_raw_parts_mut(output, 2 * capacity),
        )
    };
    match state.render(input, profile, samples, buffer) {
        Some((frames, result)) => {
            // SAFETY: the owner provided one writable meter record.
            unsafe { meters.write(result) };
            frames
        }
        None => usize::MAX,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn blank() -> Box<Studio> {
        // SAFETY: the C++ owner uses the very same zero initialization.
        Box::new(unsafe { std::mem::zeroed() })
    }

    fn profile() -> Profile {
        Profile {
            gains: [0.; 16],
            pre_db: 0.,
            amount: 0.6,
            ceiling: -1.,
            voice: 1.,
            compressor: 0,
            limiter: 0,
            flags: 0,
            source: STREAM,
            epoch: 1,
        }
    }

    fn input(samples: &[i16], rate: i32, channels: i32) -> Input {
        Input {
            samples: samples.as_ptr(),
            frames: samples.len() / channels as usize,
            rate,
            channels,
            continuous: 0,
        }
    }

    #[test]
    fn speech_gain_is_confined_to_tagged_replies_and_wyoming() {
        let mut studio = blank();
        let mut p = profile();
        let pcm = [1000, -1000, 1200, -1200];
        let mut out = [0; 4];
        for (src, gain, expected) in [
            (WYOMING, 2., 2000),
            (0, 2., 1000),
            (STREAM, 0.5, 500),
            (STREAM, 0.1, 100),
            (MEASUREMENT, 2., 1000),
            (WYOMING, 1., 1000),
            (WYOMING, f64::NAN, 1000),
        ] {
            p.source = src;
            p.voice = gain;
            let (n, _) = studio
                .render(input(&pcm, 48000, 2), &p, &pcm, &mut out)
                .unwrap();
            assert_eq!(n, 2);
            assert_eq!(&out[..2], &[expected, -expected]);
        }
    }

    #[test]
    fn boosted_24khz_speech_has_no_flat_tops_after_conversion() {
        // A 500 Hz probe at 75% full scale drives the previous per-sample
        // saturator hard. Compare the third harmonic after startup and allow
        // arbitrary resampler phase. Take an integral number of periods.
        use std::f64::consts::TAU;
        let tone: Vec<i16> = (0..4800)
            .map(|n| (24576. * (TAU * f64::from(n) / 48.).sin()).round() as i16)
            .collect();
        let render = |gain| {
            let mut s = blank();
            let mut p = profile();
            p.flags = SPEECH;
            p.voice = gain;
            let mut pcm = vec![0; tone.len() * 4];
            let (n, _) = s
                .render(input(&tone, 24000, 1), &p, &tone, &mut pcm)
                .unwrap();
            assert_eq!(n, 9600);
            pcm[2 * 2400..]
                .as_chunks::<2>()
                .0
                .iter()
                .map(|lr| f64::from(lr[0]) / 32768.)
                .collect::<Vec<_>>()
        };
        let mut old = render(1.);
        for x in &mut old {
            *x *= 4.;
            if x.abs() > 0.85 {
                *x = (0.85 + 0.145 * ((x.abs() - 0.85) / 0.145).tanh()).copysign(*x);
            }
        }
        let new = render(4.);
        let third = |pcm: &[f64]| {
            let magnitude = |harmonic: f64| {
                let mut re = 0.;
                let mut im = 0.;
                for (n, x) in pcm.iter().enumerate() {
                    let (sn, cs) = (TAU * harmonic * n as f64 / 96.).sin_cos();
                    re += x * cs;
                    im += x * sn;
                }
                f64::hypot(re, im)
            };
            magnitude(3.) / magnitude(1.)
        };
        let peak = new.iter().map(|x| x.abs()).fold(0., f64::max);
        assert!((0.93..=0.961).contains(&peak));
        println!(
            "500 Hz, gain 4x, H3/F1 before {:.6}, after {:.6}",
            third(&old),
            third(&new)
        );
        assert!(third(&old) > 0.1 && third(&new) < 0.001);
    }

    #[test]
    fn empty_downsample_packet_applies_profile_without_advancing_dither() {
        let mut s = blank();
        let mut p = profile();
        let samples = [1729];
        let packet = input(&samples, 192000, 1);
        let mut dst = [0; 2];
        p.flags = COMPRESS | LIMIT;
        let (n, m) = s.render(packet, &p, &samples, &mut dst).unwrap();
        assert_eq!((n, m.active), (1, COMPRESS | LIMIT));
        let seed = s.filters.seed;
        for flags in [0, COMPRESS, COMPRESS | LIMIT] {
            p.flags = flags;
            let (n, m) = s.render(packet, &p, &samples, &mut dst).unwrap();
            assert_eq!(n, 0);
            assert_eq!(m, Meters::default());
            assert_eq!(s.filters.active, flags);
            assert_eq!(s.filters.seed, seed);
        }
        assert_eq!(s.render(packet, &p, &samples, &mut dst).unwrap().0, 1);
    }

    #[test]
    fn rejection_keeps_previous_stream_and_delay_lines() {
        let (mut a, mut b) = (blank(), blank());
        let mut p = profile();
        p.flags = COMPRESS | LIMIT | EQ | TRUE_PEAK;
        p.gains[7] = 4.;
        let src: Vec<_> = (0..2562).map(|i| (i * 331) as i16).collect();
        let packet = input(&src, 44100, 2);
        let mut x = [0; 3000];
        let mut y = [0; 3000];
        for i in 0..3 {
            if i == 1 {
                let mut other = profile();
                other.epoch = 2;
                other.flags = IDLE | UTTERANCE;
                assert!(a.render(packet, &other, &src, &mut x[..1]).is_none());
                other.source = 4;
                assert!(a.render(packet, &other, &src, &mut x).is_none());
            }
            assert_eq!(
                a.render(packet, &p, &src, &mut x).unwrap(),
                b.render(packet, &p, &src, &mut y).unwrap()
            );
            assert_eq!(x, y);
        }
    }

    #[test]
    fn bypass_is_exact_and_measurement_ignores_all_effects() {
        let mut s = blank();
        let src = [i16::MIN, i16::MAX, 0, -1, 20000, -30000];
        let mut p = profile();
        for channels in [1, 2, 3] {
            let packet = input(&src, 48000, channels);
            for measurement in [false, true] {
                let mut dst = [777; 14];
                if measurement {
                    p.source = MEASUREMENT;
                    p.voice = 1.8;
                    p.pre_db = -6.;
                    p.flags = COMPRESS | LIMIT | EQ | TRUE_PEAK | X8;
                    p.gains[3] = 5.;
                } else {
                    p = profile();
                }
                let (n, m) = s.render(packet, &p, &src, &mut dst).unwrap();
                assert_eq!((n, m), (packet.frames, Meters::default()));
                for (i, pair) in src.chunks_exact(channels as usize).enumerate() {
                    assert_eq!(dst[2 * i], pair[0]);
                    assert_eq!(dst[2 * i + 1], *pair.get(1).unwrap_or(&pair[0]));
                }
                assert!(dst[2 * n..].iter().all(|x| *x == 777));
            }
        }
    }

    #[test]
    fn ffi_rejects_bad_sample_spans_before_writing() {
        let mut s = blank();
        let mut storage = [321_i16; 8];
        let mut out = [123_i16; 8];
        let p = profile();
        let packet = input(&storage, 48000, 2);
        let mut m = Meters::default();
        for (src, dst, cap) in [
            (packet, storage.as_mut_ptr(), 4),
            (packet, out.as_mut_ptr(), usize::MAX),
            (packet, out.as_mut_ptr(), 3),
            (
                Input {
                    frames: usize::MAX,
                    ..packet
                },
                out.as_mut_ptr(),
                4,
            ),
            (
                Input {
                    samples: std::ptr::null(),
                    ..packet
                },
                out.as_mut_ptr(),
                4,
            ),
            (packet, std::ptr::null_mut(), 4),
        ] {
            // SAFETY: invalid sizes and aliases must be rejected before
            // constructing slices. Descriptors themselves are valid.
            let n = unsafe { os_studio_render(&mut *s, &src, &p, dst, cap, &mut m) };
            assert_eq!(n, usize::MAX);
            assert_eq!(m, Meters::default());
            assert_eq!(storage, [321; 8]);
            assert_eq!(out, [123; 8]);
        }
    }
}
