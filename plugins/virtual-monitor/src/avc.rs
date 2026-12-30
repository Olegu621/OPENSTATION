//! Streaming Annex B for the station's AVC capture output. No re-encoding.
//! A packet holds one access unit. Key frames carry the parameter sets so
//! that a new decoder can start without relying on earlier packets.
use std::io;

pub const MAX_PACKET: usize = 2 * 1024 * 1024;
pub const HEADER: usize = 9;
const MAX_PARAMETER: usize = 4096;
const START: &[u8] = &[0, 0, 0, 1];

#[derive(Default)]
pub struct AnnexB {
    pending: Vec<u8>,
    started: bool,
    access: Unit,
}
#[derive(Default)]
struct Unit {
    sps: Vec<u8>,
    pps: Vec<u8>,
    slices: Vec<u8>,
    synced: bool,
}
fn bad() -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, "invalid AVC access unit")
}
fn prefix_at(input: &[u8], one: usize) -> bool {
    one >= 2 && input[one - 2] == 0 && input[one - 1] == 0
}
fn trim(mut nal: &[u8]) -> &[u8] {
    while nal.last() == Some(&0) {
        nal = &nal[..nal.len() - 1];
    }
    nal
}
/// Valid complete NALs in one Annex B access unit without their start codes.
pub fn nals(input: &[u8]) -> impl Iterator<Item = &[u8]> {
    let ends = memchr::memchr_iter(1, input)
        .filter(|&i| prefix_at(input, i))
        .chain(std::iter::once(input.len()));
    let mut previous = None;
    ends.filter_map(move |i| {
        let start = previous.replace(i + 1)?;
        let nal = trim(&input[start..i]);
        (!nal.is_empty()).then_some(nal)
    })
}
pub fn codec(sps: &[u8]) -> Option<[u8; 3]> {
    (sps.len() >= 4 && sps[0] & 31 == 7).then(|| [sps[1], sps[2], sps[3]])
}
pub fn codec_name(v: [u8; 3]) -> String {
    format!("avc1.{:02X}{:02X}{:02X}", v[0], v[1], v[2])
}
pub fn timestamp(packet: &[u8]) -> Option<u64> {
    (packet.len() > HEADER && packet.len() <= MAX_PACKET && packet[0] <= 1)
        .then(|| u64::from_be_bytes(packet[1..HEADER].try_into().unwrap()))
}

impl AnnexB {
    /// Each input byte is scanned once, even if a large NAL is split across
    /// short pipe reads. Packet timestamps are assigned at the point of send.
    pub fn push(
        &mut self,
        chunk: &[u8],
        mut send: impl FnMut([u8; 3], Vec<u8>) -> io::Result<()>,
    ) -> io::Result<()> {
        if chunk.len() > MAX_PACKET {
            return Err(bad());
        }
        let old = self.pending.len();
        self.pending.extend_from_slice(chunk);
        let mut start = 0;
        for i in memchr::memchr_iter(1, chunk).map(|pos| pos + old) {
            if !prefix_at(&self.pending, i) {
                continue;
            }
            if self.started {
                let nal = trim(&self.pending[start..i]);
                if !nal.is_empty() {
                    self.access.add(nal, &mut send)?;
                }
            }
            start = i + 1;
            self.started = true;
        }
        if start > 0 {
            self.pending.drain(..start);
        }
        if self.pending.len() > MAX_PACKET {
            return Err(bad());
        }
        // As soon as the next slice header is visible, emit the previous
        // frame. Waiting for the whole following frame adds a frame of delay.
        if self.started {
            self.access.boundary(&self.pending, &mut send)?;
        }
        Ok(())
    }

    pub fn finish(
        mut self,
        mut send: impl FnMut([u8; 3], Vec<u8>) -> io::Result<()>,
    ) -> io::Result<()> {
        let last = trim(&self.pending);
        if self.started && !last.is_empty() {
            self.access.add(last, &mut send)?;
        }
        self.access.flush(&mut send)
    }
}
impl Unit {
    fn boundary(
        &mut self,
        nal: &[u8],
        send: &mut impl FnMut([u8; 3], Vec<u8>) -> io::Result<()>,
    ) -> io::Result<()> {
        let Some(&byte) = nal.first() else {
            return Ok(());
        };
        let ty = byte & 31;
        // first_mb_in_slice == 0 has exactly the single leading bit '1'
        // in unsigned Exp-Golomb form. Other slices belong to the same AU.
        if matches!(ty, 6..=11)
            || (matches!(ty, 1 | 5) && nal.get(1).is_some_and(|b| b & 0x80 != 0))
        {
            self.flush(send)?;
        }
        Ok(())
    }
    fn add(
        &mut self,
        nal: &[u8],
        send: &mut impl FnMut([u8; 3], Vec<u8>) -> io::Result<()>,
    ) -> io::Result<()> {
        if nal.len() > MAX_PACKET || nal[0] & 128 != 0 {
            return Err(bad());
        }
        self.boundary(nal, send)?;
        let ty = nal[0] & 31;
        match ty {
            7 | 8 => {
                if nal.len() > MAX_PARAMETER || nal.len() < 2 || (ty == 7 && codec(nal).is_none()) {
                    return Err(bad());
                }
                let set = if ty == 7 {
                    &mut self.sps
                } else {
                    &mut self.pps
                };
                if set != nal {
                    self.synced = false;
                    set.clear();
                    set.extend_from_slice(nal);
                }
            }
            1 | 5 => {
                if nal.len() < 2 {
                    return Err(bad());
                }
                if self.slices.is_empty() {
                    let key = ty == 5;
                    if nal[1] & 0x80 == 0
                        || (!key && !self.synced)
                        || self.sps.is_empty()
                        || self.pps.is_empty()
                    {
                        return Ok(());
                    }
                    self.slices = Vec::with_capacity(nal.len() + HEADER + 128);
                    self.slices.resize(HEADER, 0);
                    self.slices[0] = u8::from(key);
                    if key {
                        self.synced = true;
                        for set in [&self.sps, &self.pps] {
                            self.slices.extend_from_slice(START);
                            self.slices.extend_from_slice(set);
                        }
                    }
                }
                if self.slices.len() + START.len() + nal.len() > MAX_PACKET {
                    return Err(bad());
                }
                self.slices.extend_from_slice(START);
                self.slices.extend_from_slice(nal);
            }
            _ => {}
        }
        Ok(())
    }
    fn flush(
        &mut self,
        send: &mut impl FnMut([u8; 3], Vec<u8>) -> io::Result<()>,
    ) -> io::Result<()> {
        if self.slices.is_empty() {
            return Ok(());
        }
        send(
            codec(&self.sps).ok_or_else(bad)?,
            std::mem::take(&mut self.slices),
        )
    }
}

#[cfg(test)]
#[path = "avc_tests.rs"]
mod tests;
