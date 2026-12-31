//! Only the synthetic bell's *digital* reference may skip duplicate keyword
//! inference. The microphone, acoustic echo canceller, and reference tracker
//! must still receive every sample. Custom sounds and mixed speech fail closed.
const NOTES: [f64; 4] = [659.25, 880., 1046.5, 1318.51];
const N: usize = 160;

// Goertzel power on a parabolic window. Test both partials: the stock
// 48 kHz clock sound has a second harmonic at 30% amplitude. Looking at
// only the strongest frequency would discard whistles and voiced vowels.
fn power(pcm: &[i16], cos2: f64) -> f64 {
    let (mut a, mut b) = (0., 0.);
    for (i, &sample) in pcm.iter().enumerate() {
        let v = f64::from(sample) * ((i + 1) * (pcm.len() - i)) as f64;
        (a, b) = (v + cos2 * a - b, a);
    }
    a * a + b * b - cos2 * a * b
}

fn known_note(pcm: &[i16]) -> bool {
    // Keep silent samples. The encoder needs the leading context and the
    // trailing blank after a spoken command to reject its acoustic echo.
    if pcm.len() < 96 {
        return false;
    }
    let n = pcm.len();
    let weights = (n * (n + 1) * (n + 2)) as f64 / 6.;
    let energy = pcm
        .iter()
        .enumerate()
        .map(|(i, &s)| f64::from(s).powi(2) * ((i + 1) * (n - i)) as f64)
        .sum::<f64>();
    if energy < 32. * 32. * weights {
        return false;
    }
    let scale = 2. / (energy * weights);
    NOTES.iter().any(|&f| {
        let c = 2. * (std::f64::consts::TAU * f / 16_000.).cos();
        let base = power(pcm, c) * scale;
        if !(0.76..=0.985).contains(&base) {
            return false;
        }
        let harmonic = power(pcm, c * c - 2.) * scale;
        (0.02..=0.23).contains(&harmonic) && base + harmonic >= 0.985
    })
}

fn bell_only(pcm: &[i16]) -> bool {
    if pcm.is_empty() || pcm.len() > 4096 {
        return false;
    }
    let mut samples = pcm;
    while samples.len() >= 2 * N {
        if !known_note(&samples[..N]) {
            return false;
        }
        samples = &samples[N..];
    }
    known_note(samples)
}

/// # Safety
/// Caller provides count readable 16 kHz mono samples for this call only,
/// after the echo tracker has consumed an unchanged copy.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_alert_bell_only(pcm: *const i16, count: usize) -> bool {
    if pcm.is_null() || !(1..=4096).contains(&count) {
        return false;
    }
    // SAFETY: checked length, caller supplies the immutable span.
    bell_only(unsafe { std::slice::from_raw_parts(pcm, count) })
}

#[cfg(test)]
mod tests {
    use super::*;
    fn render(note: f64, phase: f64, level: f64, harm: f64, len: usize, other: f64) -> Vec<i16> {
        (0..len)
            .map(|k| {
                let mut s = 0.;
                for d in 0..3 {
                    let t = std::f64::consts::TAU * (3 * k + d) as f64 / 48000.;
                    let a = note * t + phase;
                    s += level * (a.sin() + harm * (2. * a).sin() + other * (181. * t).sin());
                }
                (s / 3.).round() as i16
            })
            .collect()
    }
    #[test]
    fn recognizes_both_bell_partials_at_misaligned_playback_boundaries() {
        for f in NOTES {
            for n in [128, 160, 171, 256, 320, 341, 342, 480, 682, 1024] {
                for phase in [0., 1.4, 2.7, 5.6] {
                    for level in [160., 900., 13800.] {
                        assert!(
                            bell_only(&render(f, phase, level, 0.3, n, 0.)),
                            "note {f} count {n} phase {phase} level {level}"
                        );
                    }
                }
            }
        }
        assert!(!bell_only(&[0; 341]));
    }
    #[test]
    fn speech_mixtures_and_unknown_sounds_still_reach_the_reference_decoder() {
        for f in NOTES {
            for n in [128, 160, 341, 480, 960] {
                assert!(!bell_only(&render(f, 0., 3000., 0.3, n, 0.37)));
                assert!(!bell_only(&render(f, 0., 3000., 0., n, 0.)));
                assert!(!bell_only(&render(f - 60., 0., 3000., 0.3, n, 0.)));
            }
        }
        let mut block = render(880., 1., 2000., 0.3, 320, 0.);
        block.extend(render(200., 1., 2000., 0.18, 160, 0.6));
        assert!(!bell_only(&block));
        assert!(!bell_only(&[0; 0]));
        assert!(!bell_only(&[57; 50]));
        assert!(!bell_only(&[0; 4097]));
        // SAFETY: a null pointer explicitly denotes missing data.
        assert!(!unsafe { os_alert_bell_only(std::ptr::null(), 512) });
    }
}
