//! Small fragmented MP4 muxer for MediaSource. It only repackages the AVC
//! access units from a live encoder. Neither audio nor a transcoder is needed.
//! The first sample is buffered until its true duration is known.
use crate::protocol::{
    Profile,
    avc::{self, HEADER, nals},
};

#[derive(Default)]
struct Boxes(Vec<u8>);
impl Boxes {
    fn u16(&mut self, n: u16) {
        self.0.extend_from_slice(&n.to_be_bytes());
    }
    fn u32(&mut self, n: u32) {
        self.0.extend_from_slice(&n.to_be_bytes());
    }
    fn words(&mut self, values: &[u32]) {
        for &v in values {
            self.u32(v);
        }
    }
    fn bytes(&mut self, src: &[u8]) {
        self.0.extend_from_slice(src);
    }
    fn atom(&mut self, name: &[u8; 4], content: impl FnOnce(&mut Self)) {
        let start = self.0.len();
        self.u32(0);
        self.bytes(name);
        content(self);
        let len = (self.0.len() - start) as u32;
        self.0[start..start + 4].copy_from_slice(&len.to_be_bytes());
    }
    fn matrix(&mut self) {
        self.words(&[0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000]);
    }
}
const SCALE: u32 = 1_000_000;
fn init(profile: Profile, sps: &[u8], pps: &[u8]) -> Option<Vec<u8>> {
    let code = avc::codec(sps)?;
    if sps.len() > 4096 || pps.len() < 2 || pps.len() > 4096 {
        return None;
    }
    let mut b = Boxes::default();
    b.atom(b"ftyp", |w| {
        w.bytes(b"iso6");
        w.u32(1);
        w.bytes(b"iso6isomavc1mp41");
    });
    b.atom(b"moov", |w| {
        w.atom(b"mvhd", |w| {
            w.words(&[0, 0, 0, SCALE, 0, 0x10000, 0x01000000, 0, 0]);
            w.matrix();
            w.bytes(&[0; 24]);
            w.u32(2);
        });
        w.atom(b"trak", |w| {
            w.atom(b"tkhd", |w| {
                w.words(&[7, 0, 0, 1, 0, 0, 0, 0, 0, 0]);
                w.matrix();
                w.u32((profile.width as u32) << 16);
                w.u32((profile.height as u32) << 16);
            });
            w.atom(b"mdia", |w| {
                w.atom(b"mdhd", |w| {
                    w.words(&[0, 0, 0, SCALE, 0, 0x55c40000]);
                });
                w.atom(b"hdlr", |w| {
                    w.words(&[0, 0]);
                    w.bytes(b"vide");
                    w.bytes(&[0; 12]);
                    w.bytes(b"Screen\0");
                });
                w.atom(b"minf", |w| {
                    w.atom(b"vmhd", |w| w.words(&[1, 0, 0]));
                    w.atom(b"dinf", |w| {
                        w.atom(b"dref", |w| {
                            w.words(&[0, 1]);
                            w.atom(b"url ", |w| w.u32(1));
                        })
                    });
                    w.atom(b"stbl", |w| {
                        w.atom(b"stsd", |w| {
                            w.words(&[0, 1]);
                            w.atom(b"avc1", |w| {
                                w.words(&[0, 1, 0, 0, 0, 0]);
                                w.u16(profile.width);
                                w.u16(profile.height);
                                w.words(&[0x00480000, 0x00480000, 0]);
                                w.u16(1);
                                w.bytes(&[0; 32]);
                                w.u16(24);
                                w.u16(0xffff);
                                w.atom(b"avcC", |w| {
                                    w.bytes(&[1, code[0], code[1], code[2], 0xff, 0xe1]);
                                    w.u16(sps.len() as u16);
                                    w.bytes(sps);
                                    w.bytes(&[1]);
                                    w.u16(pps.len() as u16);
                                    w.bytes(pps);
                                });
                            });
                        });
                        for kind in [b"stts", b"stsc", b"stco"] {
                            w.atom(kind, |w| w.words(&[0, 0]));
                        }
                        w.atom(b"stsz", |w| w.words(&[0, 0, 0]));
                    });
                });
            });
        });
        w.atom(b"mvex", |w| {
            w.atom(b"trex", |w| w.words(&[0, 1, 1, 0, 0, 0]))
        });
    });
    Some(b.0)
}

struct Sample {
    ts: u64,
    key: bool,
    body: Vec<u8>,
}
impl Sample {
    fn segment(self, seq: u32, at: u64, duration: u32) -> Vec<u8> {
        let mut b = Boxes(Vec::with_capacity(self.body.len() + 128));
        let mut offset = 0;
        b.atom(b"moof", |w| {
            w.atom(b"mfhd", |w| w.words(&[0, seq]));
            w.atom(b"traf", |w| {
                w.atom(b"tfhd", |w| w.words(&[0x020000, 1]));
                w.atom(b"tfdt", |w| {
                    w.u32(1 << 24);
                    w.bytes(&at.to_be_bytes());
                });
                w.atom(b"trun", |w| {
                    w.words(&[0x701, 1]);
                    offset = w.0.len();
                    let flags = if self.key { 0x0200_0000 } else { 0x0101_0000 };
                    w.words(&[0, duration, self.body.len() as u32, flags]);
                });
            });
        });
        let start = (b.0.len() + 8) as u32;
        b.0[offset..offset + 4].copy_from_slice(&start.to_be_bytes());
        b.atom(b"mdat", |w| w.bytes(&self.body));
        b.0
    }
}

#[derive(Default)]
pub struct Muxer {
    next: Option<Sample>,
    base: u64,
    seq: u32,
}
impl Muxer {
    /// An init segment for the first keyframe, a media segment thereafter.
    pub fn packet(&mut self, profile: Profile, p: &[u8]) -> Option<Vec<u8>> {
        let ts = avc::timestamp(p)?;
        let key = p[0] == 1;
        if self.next.as_ref().is_some_and(|s| ts <= s.ts) {
            return None;
        }
        let mut body = Boxes(Vec::with_capacity(p.len()));
        let mut sps = None;
        let mut pps = None;
        for nal in nals(&p[HEADER..]) {
            match nal[0] & 31 {
                7 => sps = Some(nal),
                8 => pps = Some(nal),
                1 | 5 => {
                    if (nal[0] & 31 == 5) != key {
                        return None;
                    }
                    body.u32(nal.len() as u32);
                    body.bytes(nal);
                }
                _ => {}
            }
        }
        if body.0.is_empty() {
            return None;
        }
        let now = Sample {
            ts,
            key,
            body: body.0,
        };
        if self.next.is_none() {
            if !key {
                return None;
            }
            let init = init(profile, sps?, pps?)?;
            self.base = ts;
            self.next = Some(now);
            return Some(init);
        }
        let prev = self.next.replace(now)?;
        self.seq = self.seq.checked_add(1)?;
        let start = prev.ts - self.base;
        let duration = u32::try_from(ts - prev.ts).ok()?;
        Some(prev.segment(self.seq, start, duration))
    }
    pub fn finish(mut self, duration_us: u32) -> Option<Vec<u8>> {
        let s = self.next.take()?;
        let start = s.ts - self.base;
        Some(s.segment(self.seq + 1, start, duration_us.max(1)))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn packet(key: bool, ts: u64) -> Vec<u8> {
        let mut data = vec![u8::from(key)];
        data.extend_from_slice(&ts.to_be_bytes());
        if key {
            data.extend_from_slice(&[
                0, 0, 1, 0x67, 0x42, 0x80, 0x28, 0, 0, 0, 1, 0x68, 0x12, 0, 0, 1, 0x65, 0x80, 0x43,
            ]);
        } else {
            data.extend_from_slice(&[0, 0, 1, 0x41, 0x80, 0x23]);
        }
        data
    }
    fn at(data: &[u8], kind: &[u8; 4]) -> usize {
        data.windows(4).position(|v| v == kind).unwrap()
    }
    fn u32_at(data: &[u8], n: usize) -> u32 {
        u32::from_be_bytes(data[n..n + 4].try_into().unwrap())
    }
    #[test]
    fn first_frame_has_parameter_sets_and_relative_offsets() {
        let p = Profile::ALL[1];
        let mut mux = Muxer::default();
        assert!(mux.packet(p, &packet(false, 0)).is_none());
        let header = mux.packet(p, &packet(true, 1_000_037)).unwrap();
        assert!(at(&header, b"ftyp") < at(&header, b"moov"));
        assert!(at(&header, b"avcC") < at(&header, b"mvex"));
        assert!(mux.packet(p, &packet(false, 300)).is_none());
        let seg = mux.packet(p, &packet(false, 1_016_701)).unwrap();
        let trun = at(&seg, b"trun");
        assert_eq!(u32_at(&seg, trun + 12) as usize, at(&seg, b"mdat") + 4);
        assert_eq!(u32_at(&seg, trun + 16), 16664);
        assert_eq!(u32_at(&seg, trun + 20), 7);
        assert_eq!(u32_at(&seg, trun + 24), 0x02000000);
        let tail = mux.finish(1).unwrap();
        assert_eq!(u32_at(&tail, at(&tail, b"tfdt") + 12), 16664);
        assert_eq!(u32_at(&tail, at(&tail, b"trun") + 24), 0x01010000);
    }
    #[test]
    fn reject_invalid_packet_boundaries_and_flags() {
        let mut mux = Muxer::default();
        let p = Profile::ALL[1];
        for i in 0..22 {
            assert!(mux.packet(p, &packet(true, 3)[..i]).is_none());
        }
        let mut v = packet(false, 4);
        v[0] = 1;
        assert!(mux.packet(p, &v).is_none());
        assert!(mux.finish(20).is_none());
    }
}
