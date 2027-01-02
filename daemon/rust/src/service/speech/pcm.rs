//! Incremental PCM decoding. The network reader is independent of audio
//! callbacks: neither TCP packets nor RIFF chunks are guaranteed sample-aligned.
use super::Result;
use std::io::{BufRead, BufReader, Read};

pub(super) const BAD_AUDIO: &str = "Сервер должен вернуть звук PCM 16 бит или WAV с несжатым PCM.";
const SHORT: &str = "Ответ сервера озвучки оборвался.";
const TOO_LONG: &str = "Ответ сервера озвучки слишком длинный.";
const HEADER_LIMIT: usize = 64 * 1024;
const MAX_STREAM_SECONDS: usize = 120;
pub(super) const MAX_SAMPLE_SECONDS: usize = 12;
pub(super) struct Block {
    pub rate: u32,
    pub mono: Vec<i16>,
}
struct Format {
    rate: u32,
    channels: usize,
    remaining: Option<usize>,
}

fn bytes<const N: usize>(r: &mut impl Read) -> Result<[u8; N]> {
    let mut b = [0; N];
    r.read_exact(&mut b).map_err(|_| SHORT)?;
    Ok(b)
}
fn riff(input: &mut impl Read) -> Result<Format> {
    let header = bytes::<8>(input)?;
    if &header[4..] != b"WAVE" {
        return Err(BAD_AUDIO);
    }
    let mut format = None;
    let mut budget = HEADER_LIMIT;
    for _ in 0..64 {
        let tag = bytes::<4>(input)?;
        let len = u32::from_le_bytes(bytes(input)?) as usize;
        if &tag == b"data" {
            let (rate, ch) = format.ok_or(BAD_AUDIO)?;
            let remaining = if len == 0 || len >= 0x7fff_0000 {
                None
            } else {
                Some(len)
            };
            if remaining.is_some_and(|n| n % (2 * ch) != 0) {
                return Err(BAD_AUDIO);
            }
            return Ok(Format {
                rate,
                channels: ch,
                remaining,
            });
        }
        if len > budget {
            return Err(BAD_AUDIO);
        }
        budget -= len;
        let mut skip = len + len % 2;
        if &tag == b"fmt " {
            if len < 16 || format.is_some() {
                return Err(BAD_AUDIO);
            }
            let codec = u16::from_le_bytes(bytes(input)?);
            let ch = u16::from_le_bytes(bytes(input)?) as usize;
            let rate = u32::from_le_bytes(bytes(input)?);
            let _byte_rate = u32::from_le_bytes(bytes(input)?);
            let align = u16::from_le_bytes(bytes(input)?);
            let bits = u16::from_le_bytes(bytes(input)?);
            if codec != 1
                || !matches!(ch, 1 | 2)
                || !(8000..=48000).contains(&rate)
                || align as usize != ch * 2
                || bits != 16
            {
                return Err(BAD_AUDIO);
            }
            skip -= 16;
            format = Some((rate, ch));
        }
        let count =
            std::io::copy(&mut input.take(skip as u64), &mut std::io::sink()).map_err(|_| SHORT)?;
        if count != skip as u64 {
            return Err(SHORT);
        }
    }
    Err(BAD_AUDIO)
}
fn format(input: &mut impl Read, mime: &str) -> Result<Format> {
    // Inspect a small prefix even for generic application/octet-stream.
    // Compressed sound or error pages must never be played as raw samples.
    let magic = bytes::<4>(input)?;
    if &magic == b"RIFF" {
        return riff(input);
    }
    let (main, params) = mime.split_once(';').unwrap_or((mime, ""));
    let mut rate = 24000;
    let mut channels = 1;
    if !matches!(
        main.trim(),
        "audio/pcm"
            | "audio/x-pcm"
            | "audio/raw"
            | "application/octet-stream"
            | "audio/s16le"
            | "audio/pcm16"
    ) || matches!(&magic, b"OggS" | b"fLaC")
        || magic.starts_with(b"ID3")
        || (magic[0] == 0xff
            && matches!(magic[1], 0xfa | 0xfb | 0xf2 | 0xf3 | 0xe2 | 0xe3)
            && magic[2] & 0xf0 != 0xf0
            && magic[2] & 0xf0 != 0
            && magic[2] & 0x0c != 0x0c)
        || magic.starts_with(b"<!")
        || magic.starts_with(b"<h")
        || magic.starts_with(b"{\"")
    {
        return Err(BAD_AUDIO);
    }
    for p in params.split(';') {
        if let Some((k, v)) = p.trim().split_once('=') {
            match k.trim() {
                "rate" | "sample_rate" => rate = v.trim().parse().map_err(|_| BAD_AUDIO)?,
                "channels" => channels = v.trim().parse().map_err(|_| BAD_AUDIO)?,
                "format" if !matches!(v, "s16le" | "pcm_s16le" | "pcm") => return Err(BAD_AUDIO),
                _ => (),
            }
        }
    }
    if !(8000..=48000).contains(&rate) || !matches!(channels, 1 | 2) {
        return Err(BAD_AUDIO);
    }
    Ok(Format {
        rate,
        channels,
        remaining: None,
    })
}

/// Both HTTP bodies and WebSocket deltas may split a sample. Keep one
/// 40 ms block here and hand complete blocks to the bounded output queue.
pub(super) struct Blocks {
    rate: u32,
    width: usize,
    bytes: Vec<u8>,
    budget: usize,
    started: bool,
}
impl Blocks {
    pub(super) fn new(rate: u32, channels: usize, preview: bool) -> Self {
        let width = channels * 2;
        let seconds = if preview {
            MAX_SAMPLE_SECONDS
        } else {
            MAX_STREAM_SECONDS
        };
        Self {
            rate,
            width,
            bytes: Vec::with_capacity(rate as usize / 25 * width),
            budget: rate as usize * width * seconds,
            started: false,
        }
    }

    fn emit(&mut self, sink: &mut impl FnMut(Block) -> Result<()>) -> Result<()> {
        let mono = self
            .bytes
            .chunks_exact(self.width)
            .map(|frame| {
                let left = i16::from_le_bytes([frame[0], frame[1]]);
                if self.width == 4 {
                    let right = i16::from_le_bytes([frame[2], frame[3]]);
                    ((left as i32 + right as i32) / 2) as i16
                } else {
                    left
                }
            })
            .collect();
        self.bytes.clear();
        sink(Block {
            rate: self.rate,
            mono,
        })
    }

    pub(super) fn feed(
        &mut self,
        mut part: &[u8],
        sink: &mut impl FnMut(Block) -> Result<()>,
    ) -> Result<()> {
        self.budget = self.budget.checked_sub(part.len()).ok_or(TOO_LONG)?;
        let target = self.rate as usize / 25 * self.width;
        while !part.is_empty() {
            self.started = true;
            let n = part.len().min(target - self.bytes.len());
            self.bytes.extend_from_slice(&part[..n]);
            part = &part[n..];
            if self.bytes.len() == target {
                self.emit(sink)?;
            }
        }
        Ok(())
    }

    pub(super) fn finish(mut self, sink: &mut impl FnMut(Block) -> Result<()>) -> Result<()> {
        if !self.started || !self.bytes.len().is_multiple_of(self.width) {
            return Err(SHORT);
        }
        if !self.bytes.is_empty() {
            self.emit(sink)?;
        }
        Ok(())
    }
}

pub(super) fn decode(
    reader: impl Read,
    mime: &str,
    preview: bool,
    mut sink: impl FnMut(Block) -> Result<()>,
) -> Result<()> {
    let mut input = BufReader::with_capacity(8192, reader);
    let prefix = bytes::<4>(&mut input)?;
    let raw = &prefix != b"RIFF";
    let config = format(
        &mut prefix.as_slice().chain(&mut input),
        &mime.to_ascii_lowercase(),
    )?;
    let mut blocks = Blocks::new(config.rate, config.channels, preview);
    if config.remaining.is_some_and(|n| n > blocks.budget) {
        return Err(TOO_LONG);
    }
    let total = config.remaining.unwrap_or(usize::MAX);
    let mut consumed = 0;
    let mut input = prefix[..if raw { 4 } else { 0 }].chain(input);
    while consumed < total {
        let chunk = input.fill_buf().map_err(|_| SHORT)?;
        if chunk.is_empty() {
            break;
        }
        let take = chunk.len().min(total - consumed);
        blocks.feed(&chunk[..take], &mut sink)?;
        input.consume(take);
        consumed += take;
    }
    if total != usize::MAX && consumed != total {
        return Err(SHORT);
    }
    blocks.finish(&mut sink)
}

pub(super) fn wav(samples: &[i16], rate: u32) -> Vec<u8> {
    let n = 2 * samples.len() as u32;
    let mut b = Vec::with_capacity(n as usize + 44);
    b.extend_from_slice(b"RIFF");
    b.extend_from_slice(&(n + 36).to_le_bytes());
    b.extend_from_slice(b"WAVEfmt \x10\0\0\0\x01\0\x01\0");
    b.extend_from_slice(&rate.to_le_bytes());
    b.extend_from_slice(&(rate * 2).to_le_bytes());
    b.extend_from_slice(b"\x02\0\x10\0data");
    b.extend_from_slice(&n.to_le_bytes());
    for x in samples {
        b.extend_from_slice(&x.to_le_bytes());
    }
    b
}
#[cfg(test)]
mod tests {
    use super::*;
    struct Chopped<'a>(&'a [u8], usize);
    impl Read for Chopped<'_> {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
            let n = self.1.min(buf.len());
            self.0.read(&mut buf[..n])
        }
    }
    #[test]
    fn short_reads_keep_the_first_and_last_sample_in_order() {
        let samples = (0..3043)
            .map(|i| (i % 800 - 300) as i16)
            .collect::<Vec<_>>();
        let mut header = wav(&samples, 24000);
        for size in [1, 3, 7, 50, 960, 1921, 4096] {
            for raw in [false, true] {
                let mut out = vec![];
                let start = if raw { 44 } else { 0 };
                decode(Chopped(&header[start..], size), "audio/pcm", false, |b| {
                    assert_eq!(b.rate, 24000);
                    assert!(b.mono.len() <= 960);
                    out.extend(b.mono);
                    Ok(())
                })
                .unwrap();
                assert_eq!(out, samples);
            }
        }
        header[40..44].fill(0xff);
        header.splice(36..36, *b"JUNK\x03\0\0\0abc\0");
        let mut out = vec![];
        decode(Chopped(&header, 3), "audio/wav", false, |b| {
            out.extend(b.mono);
            Ok(())
        })
        .unwrap();
        assert_eq!(out, samples);
    }
    #[test]
    fn near_zero_pcm_is_not_an_mpeg_header() {
        let bytes = wav(&[-1, 24, 0, 0], 24000);
        for mime in ["audio/pcm", "application/octet-stream"] {
            let mut out = vec![];
            decode(&bytes[44..], mime, false, |b| {
                out.extend(b.mono);
                Ok(())
            })
            .unwrap();
            assert_eq!(out, [-1, 24, 0, 0]);
            assert!(decode(&[0xff, 0xfb, 0x90, 0x44][..], mime, false, |_| panic!()).is_err());
        }
    }
    #[test]
    fn stereo_downmix_and_incomplete_audio() {
        let mut wav = wav(&[32767, 32767, -32768, -32768, 23, -21], 16000);
        wav[22] = 2;
        wav[32] = 4;
        let mut out = vec![];
        decode(Chopped(&wav, 1), "audio/wav", false, |b| {
            out.extend(b.mono);
            Ok(())
        })
        .unwrap();
        assert_eq!(out, [32767, -32768, 1]);
        for n in 0..wav.len() {
            assert!(decode(&wav[..n], "audio/wav", false, |_| panic!()).is_err());
        }
        for mime in [
            "audio/pcm;rate=0",
            "application/json",
            "audio/mpeg",
            "audio/wav",
            "text/html",
        ] {
            assert!(decode(&b"test"[..], mime, false, |_| panic!()).is_err());
        }
        for bytes in [&b"ID3tag"[..], b"{\"ok\":false}", b"12345", b"OggSabc"] {
            assert!(decode(bytes, "application/octet-stream", false, |_| panic!()).is_err());
        }
    }
}
