//! Station One (tulip-d1) only. ALSA reads are not necessarily aligned to
//! native 64 ms periods. Keep exactly one partial period in the input layout
//! expected by the stock engine, without copying or shifting an int16 FIFO.

mod reference;
mod status;
#[cfg(test)]
mod tests;
mod vendor;
#[cfg(target_os = "android")]
mod wire;

#[cfg(target_os = "android")]
use wire::reference_enabled;

// Only this tulip-d1 image has a verified ABI for the extra calls and
// digital inputs. Keep the existing analogue-only path on other images.
fn verified_version(bytes: &[u8]) -> bool {
    bytes
        .strip_suffix(b"\r\n")
        .or_else(|| bytes.strip_suffix(b"\n"))
        .unwrap_or(bytes)
        == b"2.369.5.46.4778391386.20261013.52"
}

fn supported_build() -> bool {
    static KNOWN: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *KNOWN.get_or_init(|| {
        std::fs::read("/system/vendor/quasar/version_full").is_ok_and(|s| verified_version(&s))
    })
}

const N: usize = 1024;
const MICS: usize = 7;
const ANALOG: usize = 3;
const CHANNELS: usize = MICS + ANALOG;
const REFS: usize = ANALOG + 2;
const LIMIT: usize = 8 * N;
const PCM: f32 = 32768.;
const GAIN: f32 = 10.;

trait Processor {
    // The returned slice is valid only until the next process call.
    fn process(&mut self, mic: &[f32], reference: &[f32]) -> Result<&[f32], String>;
}

struct Capture<P> {
    processor: P,
    used: usize,
    mic: Box<[f32]>,
    reference: Box<[f32]>,
    hdmi: Option<reference::Reference>,
    hdmi_status: reference::Status,
    mono: Box<[i16]>,
}

struct Block<'a> {
    pcm: &'a [i16],
    rms: [f32; CHANNELS],
}

impl<P: Processor> Capture<P> {
    fn new(processor: P) -> Self {
        Self {
            processor,
            used: 0,
            mic: vec![0.; N * MICS].into_boxed_slice(),
            reference: vec![0.; N * REFS].into_boxed_slice(),
            hdmi: supported_build().then(reference::Reference::new),
            hdmi_status: reference::Status::default(),
            mono: vec![0; LIMIT].into_boxed_slice(),
        }
    }

    fn discontinuity(&mut self) {
        // Never join the beginning of a word to audio after an ALSA overrun.
        self.used = 0;
        if let Some(hdmi) = &mut self.hdmi {
            hdmi.gap();
            self.hdmi_status = reference::Status::default();
        }
    }

    fn feed(&mut self, input: &[i16]) -> Result<Block<'_>, String> {
        if input.is_empty()
            || !input.len().is_multiple_of(CHANNELS)
            || input.len() > LIMIT * CHANNELS
        {
            return Err("Invalid Station One capture dimensions".into());
        }
        let frames = input.len() / CHANNELS;
        let mut energy = [0u64; CHANNELS];
        let mut written = 0;
        for row in input.as_chunks::<CHANNELS>().0 {
            for (sum, &sample) in energy.iter_mut().zip(row) {
                let x = i32::from(sample);
                *sum += (x * x) as u64;
            }
            let m = self.used * MICS;
            let r = self.used * REFS;
            for (dst, &x) in self.mic[m..m + MICS].iter_mut().zip(row) {
                *dst = f32::from(x) / PCM;
            }
            // Only 3 real analogue references on this capture node. The
            // digital slots are filled independently once per complete block.
            for (dst, &x) in self.reference[r..r + ANALOG].iter_mut().zip(&row[MICS..]) {
                *dst = f32::from(x) / PCM;
            }
            self.used += 1;
            if self.used != N {
                continue;
            }
            self.used = 0;
            if let Some(hdmi) = &mut self.hdmi {
                self.hdmi_status = hdmi.fill(&self.mic, &mut self.reference);
            }
            let samples = self.processor.process(&self.mic, &self.reference)?;
            if samples.len() != N {
                return Err("Station One VQE returned an incomplete period".into());
            }
            // A prior partial period is strictly shorter than N and LIMIT is
            // a multiple of N, so there are at most LIMIT complete samples.
            let dst = &mut self.mono[written..written + N];
            for (out, &x) in dst.iter_mut().zip(samples) {
                if !x.is_finite() {
                    return Err("Nonfinite output from OneStockVqe".into());
                }
                // Rust's float-to-integer cast saturates at the i16 bounds.
                *out = (x * (PCM * GAIN)).round_ties_even() as i16;
            }
            written += N;
        }
        let rms = energy.map(|sum| (sum as f64 / frames as f64).sqrt() as f32);
        Ok(Block {
            pcm: &self.mono[..written],
            rms,
        })
    }
}
