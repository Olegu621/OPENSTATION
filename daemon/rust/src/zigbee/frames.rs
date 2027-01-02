//! Borrowed payloads. The coordinator owns the MAC, sequence numbers and
//! checksums. Telink command identifiers do not match the ZCL opcodes.
use super::ON_OFF;

#[derive(Clone, Copy)]
pub(super) enum Wire {
    Spinel,
    Zbhci(u16),
}

#[derive(Clone, Copy)]
pub(super) enum Write {
    Identify,
    Read,
    Configure,
    On,
    Off,
    Toggle,
}

pub(super) struct Frame<'a> {
    pub mux: u16,
    pub cluster: u16,
    pub endpoint: u8,
    pub flags: u8,
    pub command: u8,
    pub bytes: &'a [u8],
}

const BASIC: [u16; 6] = [4, 0, 1, 5, 7, 0xfffe];
const STATUS: [u16; 1] = [0];

impl Wire {
    pub fn transmit(self, ep: u8, op: Write, send: &mut impl FnMut(Frame<'_>) -> bool) -> bool {
        let cluster = if matches!(op, Write::Identify) {
            0
        } else {
            ON_OFF
        };
        let attrs: &[u16] = match op {
            Write::Identify => &BASIC,
            Write::Read => &STATUS,
            _ => &[],
        };
        let mut frame = Frame {
            mux: 0,
            cluster,
            endpoint: ep,
            flags: 0,
            command: 0,
            bytes: &[],
        };
        match self {
            Self::Spinel => {
                let mut payload = [0u8; BASIC.len() * 2];
                match op {
                    Write::Identify | Write::Read => {
                        for (dst, attr) in payload.as_chunks_mut::<2>().0.iter_mut().zip(attrs) {
                            dst.copy_from_slice(&attr.to_le_bytes());
                        }
                        if cluster == 0 {
                            frame.flags = 0x10;
                        }
                        frame.bytes = &payload[..attrs.len() * 2];
                    }
                    Write::Configure => {
                        frame.command = 6;
                        let max = if ep == 1 { 900_u16 } else { 1800_u16 };
                        let [lo, hi] = max.to_le_bytes();
                        payload[..8].copy_from_slice(&[0, 0, 0, 0x10, 1, 0, lo, hi]);
                        frame.bytes = &payload[..8];
                    }
                    Write::On | Write::Off | Write::Toggle => {
                        frame.flags = 1;
                        frame.command = match op {
                            Write::On => 1,
                            Write::Toggle => 2,
                            _ => 0,
                        };
                    }
                }
                send(frame)
            }
            Self::Zbhci(short) => {
                if !(1..0xfff8).contains(&short) {
                    return false;
                }
                let [hi, lo] = short.to_be_bytes();
                let mut payload = [0u8; 11 + BASIC.len() * 2];
                payload[..5].copy_from_slice(&[2, hi, lo, 1, ep]);
                frame.mux = match op {
                    Write::On => 0x0140,
                    Write::Off => 0x0141,
                    Write::Toggle => 0x0142,
                    Write::Read | Write::Identify => 0x0100,
                    Write::Configure => return false,
                };
                if attrs.is_empty() {
                    frame.bytes = &payload[..5];
                } else {
                    let [hi, lo] = cluster.to_be_bytes();
                    payload[5..11].copy_from_slice(&[1, 4, 0, hi, lo, attrs.len() as u8]);
                    for (dst, attr) in payload[11..].as_chunks_mut::<2>().0.iter_mut().zip(attrs) {
                        dst.copy_from_slice(&attr.to_be_bytes());
                    }
                    frame.bytes = &payload[..11 + attrs.len() * 2];
                }
                send(frame)
            }
        }
    }
}
