//! Independent outputs of verified Tuya switches. The physical IEEE address
//! is always used on air. Existing automations keep their local TS0013 IDs.
mod abi;
mod battery;
mod frames;
mod hobeian;
mod retained;
mod sensors;
#[cfg(test)]
mod tests;

use frames::{Frame, Wire, Write};
use std::ops::RangeInclusive;

const ON_OFF: u16 = 0x0006;
const MAX_CHANNELS: u32 = 4;

// Tuya puts the number of outputs into the model: TS000x have a neutral wire,
// TS001x don't. Endpoints 1..n are standard OnOff servers in the _TZ3000_ series.
fn count(model: &[u8], manufacturer: &[u8]) -> u32 {
    if hobeian::profile(model, manufacturer) == 2 {
        return 2;
    }
    let tuya = manufacturer
        .strip_prefix(b"_TZ3000_")
        .is_some_and(|id| id.len() == 8 && id.iter().all(u8::is_ascii_alphanumeric));
    match model {
        b"TS0002" | b"TS0012" if tuya => 2,
        b"TS0003" | b"TS0013" if tuya => 3,
        b"TS0004" | b"TS0014" if tuya => 4,
        _ => 1,
    }
}

fn local_id(ieee: u64, ep: u32) -> u64 {
    match ep {
        2..=MAX_CHANNELS => ieee ^ (0x0200_0000_0000_0000 | u64::from(ep)),
        _ => ieee,
    }
}

/// A real address always wins. Inverting the identifier transformation costs
/// at most three further lookups even when listing hundreds of switches.
fn resolve(id: u64, mut channels: impl FnMut(u64) -> u32) -> u32 {
    if channels(id) != 0 {
        return 1;
    }
    let mut found = 0;
    for ep in 2..=MAX_CHANNELS {
        if (ep..=MAX_CHANNELS).contains(&channels(local_id(id, ep))) {
            if found != 0 {
                return 0;
            }
            found = ep;
        }
    }
    found
}

fn report_channel(count: u32, cluster: u16, src: u8) -> u32 {
    if count == 1 || cluster != ON_OFF {
        return 1;
    }
    match u32::from(src) {
        ep @ 1..=MAX_CHANNELS if ep <= count => ep,
        _ => 0,
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) struct Lane {
    known: bool,
    on: bool,
    pending: bool,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) struct Bank {
    lanes: [Lane; MAX_CHANNELS as usize],
    primary: u8,
}

#[derive(Clone, Copy)]
enum Event<'a> {
    Start,
    Report(bool),
    Command(&'a [u8]),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(i32)]
enum Error {
    Unsupported = 1,
    Transport = 2,
}

struct Relay {
    count: u32,
    wire: Wire,
}

impl Relay {
    fn endpoints(&self) -> RangeInclusive<u8> {
        1..=self.count as u8
    }

    fn process(
        &self,
        state: &mut Bank,
        ep: u32,
        event: Event<'_>,
        mut send: impl FnMut(Frame<'_>) -> bool,
    ) -> Result<(), Error> {
        if !(2..=MAX_CHANNELS).contains(&self.count) {
            return Err(Error::Unsupported);
        }
        let mut emit = |endpoint, op| {
            if self.wire.transmit(endpoint, op, &mut send) {
                Ok(())
            } else {
                Err(Error::Transport)
            }
        };
        if let Event::Start = event {
            // Before Basic identification, a report from 2/3 may have occupied
            // the former single-device slot. Do not copy it to the first light.
            let prior = state.primary;
            if prior != 1 && prior != 0 {
                let old = std::mem::take(&mut state.lanes[0]);
                if self.endpoints().contains(&prior) {
                    let actual = &mut state.lanes[usize::from(prior - 1)];
                    if !actual.known {
                        *actual = old;
                    }
                }
            }
            state.primary = 1;
            emit(1, Write::Identify)?;
            for target in self.endpoints() {
                let lane = &mut state.lanes[usize::from(target - 1)];
                lane.pending = matches!(self.wire, Wire::Spinel);
                emit(target, Write::Read)?;
            }
            return Ok(());
        }
        if !(1..=self.count).contains(&ep) {
            return Err(Error::Unsupported);
        }
        let ep = ep as u8;
        match event {
            Event::Command(cmd) => {
                match cmd {
                    b"on" | b"turn_on" => emit(ep, Write::On)?,
                    b"off" | b"turn_off" => emit(ep, Write::Off)?,
                    b"toggle" => emit(ep, Write::Toggle)?,
                    b"refresh" => (),
                    _ => return Err(Error::Unsupported),
                }
                // Do not infer the result of a command or flip the UI on a
                // timeout. Especially do not retry an uncertain toggle.
                emit(ep, Write::Read)
            }
            Event::Report(value) => {
                state.primary = 1;
                let lane = &mut state.lanes[usize::from(ep - 1)];
                lane.known = true;
                lane.on = value;
                if std::mem::take(&mut lane.pending) && matches!(self.wire, Wire::Spinel) {
                    emit(ep, Write::Configure)?;
                }
                Ok(())
            }
            Event::Start => Err(Error::Unsupported),
        }
    }
}
