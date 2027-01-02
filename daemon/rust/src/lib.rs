//! Station logic without Android services or background threads. Audio processing
//! borrows caller-owned buffers. The optional KWS dictionary is owned by Rust.
#![deny(unsafe_op_in_unsafe_fn)]

mod accessibility;
mod audio_recovery;
mod catalog;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod child;
mod compressor;
#[cfg(any(test, target_os = "android"))]
mod display;
mod dns;
mod dsp_delivery;
mod dynamics;
mod eq16;
mod faces;
mod gate;
mod gemini;
mod ha;
#[cfg(any(test, target_os = "android"))]
mod hdmi;
mod iot;
mod limiter;
mod live;
mod matrix_output;
mod media;
#[cfg(any(
    test,
    all(feature = "midi-wake", target_os = "linux", target_arch = "aarch64")
))]
mod midi;
mod mixer_repair;
mod network;
#[cfg(any(test, target_os = "android"))]
mod one_install;
#[cfg(any(test, target_os = "android"))]
mod one_vqe;
mod onset;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod opengemini;
mod ota;
#[cfg(any(test, target_os = "android"))]
mod ota_process;
mod outputs;
mod pcm;
mod persona;
mod player;
mod playout;
mod plugin_host;
mod proxy;
mod recording;
mod remote_text;
mod resampler;
mod ring_output;
mod service;
mod setup;
mod song_request;
mod speech_gain;
mod startup_volume;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod stereo;
mod studio;
mod timing;
mod wake;
mod weather_visual;
mod wifi;
mod ws;
mod wyoming;
mod youtube;
mod zigbee;

/// One result in the borrowed input buffer. No Rust pointers escape the call.
/// Zero consumed means the iterator is exhausted.
#[repr(C)]
#[derive(Default)]
pub struct ScanRow {
    consumed: usize,
    ssid_offset: usize,
    ssid_len: usize,
    frequency: i32,
    rssi: i32,
    security: u32,
}

/// Read one access point. The caller advances by consumed bytes and sets
/// continued on subsequent calls for this scan (Android's table state).
///
/// # Safety
/// For a non-null input and nonzero size, data must point to a single
/// readable allocation of size bytes that stays immutable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wifi_next(
    data: *const u8,
    size: usize,
    format: u32,
    continued: u32,
) -> ScanRow {
    if data.is_null() || size == 0 || size > isize::MAX as usize {
        return ScanRow::default();
    }
    // SAFETY: size was checked and the caller lends these bytes synchronously.
    let bytes = unsafe { core::slice::from_raw_parts(data, size) };
    let Some(row) = wifi::next(bytes, format, continued != 0) else {
        return ScanRow::default();
    };
    ScanRow {
        consumed: row.consumed,
        ssid_offset: row.ssid.as_ptr() as usize - data as usize,
        ssid_len: row.ssid.len(),
        frequency: row.frequency,
        rssi: row.rssi,
        security: row.security as u32,
    }
}
