use super::*;

struct Check {
    blocks: usize,
    raw: Vec<i16>,
    samples: Vec<f32>,
}

impl Check {
    fn new(raw: Vec<i16>) -> Self {
        Self {
            blocks: 0,
            raw,
            samples: vec![0.; N],
        }
    }
}

impl Processor for Check {
    fn process(&mut self, mic: &[f32], reference: &[f32]) -> Result<&[f32], String> {
        assert_eq!((mic.len(), reference.len()), (7 * 1024, 5 * 1024));
        for n in 0..1024 {
            let frame = (self.blocks * 1024 + n) * 10;
            for c in 0..7 {
                assert_eq!(mic[n * 7 + c], f32::from(self.raw[frame + c]) / 32768.);
            }
            for c in 0..3 {
                assert_eq!(
                    reference[n * 5 + c],
                    f32::from(self.raw[frame + 7 + c]) / 32768.
                );
            }
            assert_eq!(reference[n * 5 + 3..n * 5 + 5], [0., 0.]);
            self.samples[n] = mic[n * 7 + 4];
        }
        self.blocks += 1;
        Ok(&self.samples)
    }
}

fn sequence(frames: usize) -> Vec<i16> {
    (0..frames * 10)
        .map(|i| (i as i32 * 1193 + 3293) as i16)
        .collect()
}

#[test]
fn raw_channels_feedback_and_mono_preserved_across_uneven_reads() {
    // Includes a full input while still holding N - 1 pending samples.
    let periods = [1, 200, 820, 2, LIMIT, 1, 135, 166, 257, 466, 513];
    let input = sequence(periods.iter().sum());
    let mut capture = Capture::new(Check::new(input.clone()));
    let mono = capture.mono.as_ptr();
    let mut at = 0;
    let mut result = Vec::new();
    for frames in periods {
        let raw = &input[at..at + frames * CHANNELS];
        let block = capture.feed(raw).unwrap();
        assert_eq!(block.pcm.as_ptr(), mono);
        for (c, &rms) in block.rms.iter().enumerate() {
            let sum = raw
                .iter()
                .skip(c)
                .step_by(10)
                .map(|&x| f64::from(x).powi(2))
                .sum::<f64>();
            assert_eq!(rms, (sum / frames as f64).sqrt() as f32);
        }
        result.extend_from_slice(block.pcm);
        at += raw.len();
    }
    let count = input.len() / (10 * 1024);
    assert_eq!(capture.processor.blocks, count);
    assert_eq!(result.len(), count * 1024);
    for (i, &sample) in result.iter().enumerate() {
        assert_eq!(sample, input[i * 10 + 4].saturating_mul(10));
    }
}

#[test]
fn xrun_discards_the_incomplete_period_and_never_joins_two_utterances() {
    let second = sequence(N);
    let mut stream = Capture::new(Check::new(second.clone()));
    let head = vec![i16::MIN; (N - 1) * CHANNELS];
    let first = stream.feed(&head).unwrap();
    assert!(first.pcm.is_empty());
    assert_eq!(first.rms, [32768.; 10]);
    stream.discontinuity();
    assert!(stream.feed(&second[..10]).unwrap().pcm.is_empty());
    assert_eq!(stream.feed(&second[10..]).unwrap().pcm.len(), N);
    assert_eq!(stream.processor.blocks, 1);
}

struct Fixed(Vec<f32>);
impl Processor for Fixed {
    fn process(&mut self, _: &[f32], _: &[f32]) -> Result<&[f32], String> {
        Ok(&self.0)
    }
}

#[test]
fn rejects_partial_invalid_and_nonfinite_results_and_clamps_at_pcm_limits() {
    let raw = sequence(N);
    for input in [&[][..], &raw[..9], &raw[..31], &sequence(LIMIT + 1)] {
        assert!(Capture::new(Fixed(vec![0.; N])).feed(input).is_err());
    }
    assert!(Capture::new(Fixed(vec![0.; N - 1])).feed(&raw).is_err());
    for x in [f32::NAN, f32::INFINITY, f32::NEG_INFINITY] {
        let mut v = vec![0.; N];
        v[N - 1] = x;
        assert!(Capture::new(Fixed(v)).feed(&raw).is_err());
    }
    let mut samples = vec![0.; N];
    for (x, k) in samples
        .iter_mut()
        .zip([-3.5, -2.5, -1.5, -0.5, 0.5, 1.5, 2.5, 3.5, 32770., -32770.])
    {
        *x = k / (32768.0 * 10.0);
    }
    let mut capture = Capture::new(Fixed(samples));
    assert_eq!(
        &capture.feed(&raw).unwrap().pcm[..10],
        &[-4, -2, -2, 0, 0, 2, 2, 4, 32767, -32768]
    );
}
