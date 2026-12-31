//! Battery of Xiaomi/Aqara sensors. They leave the percentage to the hub and
//! tell a voltage only: in mV in their private list, in steps of 0.1 V in ZCL.
use super::abi::bytes;

const DAY_MS: i64 = 24 * 3600 * 1000;
const POWER: u16 = 0x0001;
const PRIVATE: u16 = 0xfcc0;

/// Discharge curve of a 3 V lithium coin cell, the points of "3V_2100" in
/// zigbee2mqtt. A cell stays near 2.9 V most of its life, 2.1 V is empty.
const CURVE: [(u32, u32); 5] = [(2100, 0), (2440, 6), (2740, 18), (2900, 42), (3000, 100)];

fn coin_cell(mv: u32) -> u32 {
    let mv = mv.clamp(CURVE[0].0, CURVE[CURVE.len() - 1].0);
    for pair in CURVE.windows(2) {
        let ((x0, y0), (x1, y1)) = (pair[0], pair[1]);
        if mv <= x1 {
            // Round to the nearest percent.
            return y0 + ((mv - x0) * (y1 - y0) * 2 + (x1 - x0)) / (2 * (x1 - x0));
        }
    }
    100
}

fn is_lumi(model: &[u8]) -> bool {
    model.starts_with(b"lumi.")
}

/// T1 sensors (lumi.*.agl02) work well below 2.85 V and round to 0.1 V, so
/// they need the curve. Other models keep the CR2032 scale of 2850-3000 mV.
fn percent(model: &[u8], mv: u32) -> i32 {
    let pct = if is_lumi(model) && model.ends_with(b".agl02") {
        coin_cell(mv)
    } else {
        // Integer rounding for 1.5 mV per percent.
        ((mv.clamp(2850, 3000) - 2850) * 2 + 1) / 3
    };
    pct as i32
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Reading {
    /// Estimated charge, -1 when the device counts it itself.
    percent: i32,
    accept: bool,
    /// In mV, worth more than a later value rounded to 0.1 V.
    exact: bool,
}

const REJECTED: Reading = Reading {
    percent: -1,
    accept: false,
    exact: false,
};

/// `exact_age_ms` is negative until the private list has told the voltage.
fn reading(
    model: &[u8],
    sleepy: bool,
    cluster: u16,
    mv: u32,
    exact_age_ms: i64,
    has_percent: bool,
) -> Reading {
    let exact = cluster != POWER;
    let lumi = sleepy && is_lumi(model);
    if !exact && lumi && ((0..DAY_MS).contains(&exact_age_ms) || !(2000..=3700).contains(&mv)) {
        return REJECTED;
    }
    let estimate = !has_percent && (exact || lumi);
    Reading {
        percent: if estimate { percent(model, mv) } else { -1 },
        accept: true,
        exact,
    }
}

/// # Safety
/// model points to len readable bytes for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_zb_battery_reading(
    model: *const u8,
    len: usize,
    sleepy: bool,
    cluster: u16,
    mv: u32,
    exact_age_ms: i64,
    has_percent: bool,
) -> Reading {
    // SAFETY: the device owns the bounded model string for this call.
    let model = unsafe { bytes(model, len) };
    reading(model, sleepy, cluster, mv, exact_age_ms, has_percent)
}

const IDLE: u8 = 0;
const ASK: u8 = 1;
const MOVE_BACK: u8 = 2;
const CANCEL: u8 = 3;

#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq)]
pub struct Schedule {
    due_ms: i64,
    /// Requests since the last answer.
    attempts: u32,
    action: u8,
}

/// Called for every frame of an awake sensor. Without an answer it never gives
/// up: once a minute at most, after ten requests once in 30 minutes. An answer
/// is good for a day. `waiting` counts our requests a poll has not taken yet.
#[unsafe(no_mangle)]
pub extern "C" fn os_zb_battery_schedule(
    mut s: Schedule,
    now_ms: i64,
    answered: bool,
    waiting: u32,
) -> Schedule {
    s.action = IDLE;
    if answered {
        s.attempts = 0;
        s.due_ms = now_ms.saturating_add(DAY_MS);
    }
    if now_ms >= s.due_ms {
        s.attempts = s.attempts.saturating_add(1);
        let pause = if s.attempts <= 10 { 60_000 } else { 1_800_000 };
        s.due_ms = now_ms.saturating_add(pause);
        s.action = ASK;
    } else if waiting == 2 {
        // Put both behind the ACK for this frame, the sensor may not poll long
        // enough for it otherwise. If one of the two is already sent, leave the
        // other alone, or it would never have its turn.
        s.action = if s.attempts == 0 { CANCEL } else { MOVE_BACK };
    }
    s
}

/// # Safety
/// model points to len readable bytes for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_zb_lumi(model: *const u8, len: usize) -> bool {
    // SAFETY: the device owns the bounded model string for this call.
    is_lumi(unsafe { bytes(model, len) })
}

/// Newer Aqara devices leave out some reports unless the coordinator has
/// Aqara's manufacturer code. zigbee-herdsman does the same for these prefixes.
#[unsafe(no_mangle)]
pub extern "C" fn os_zb_coordinator_code(ieee: u64) -> u16 {
    match ieee >> 40 {
        0x54_ef44 | 0x04_cf8c => 0x115f,
        _ => 0,
    }
}

/// First attribute of a report or a read response with Aqara's private data or
/// battery state, None for other frames.
fn raw_attribute(cluster: u16, zcl: &[u8]) -> Option<u16> {
    let control = *zcl.first()?;
    if control & 3 != 0 {
        return None;
    }
    let private = control & 4 != 0;
    let off = if private { 5 } else { 3 };
    if !matches!(zcl.get(off - 1)?, 0x01 | 0x0a) {
        return None;
    }
    let attr = u16::from_le_bytes(zcl.get(off..off + 2)?.try_into().ok()?);
    let wanted = private || matches!(cluster, PRIVATE | POWER) || matches!(attr, 0xf7 | 0xff00..);
    wanted.then_some(attr)
}

/// # Safety
/// zcl points to len readable bytes for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_zb_lumi_raw(cluster: u16, zcl: *const u8, len: usize) -> i32 {
    // SAFETY: the caller owns the frame. Its header is all we look at.
    let head = unsafe { bytes(zcl, len.min(8)) };
    raw_attribute(cluster, head).map_or(-1, i32::from)
}

#[cfg(test)]
mod tests;
