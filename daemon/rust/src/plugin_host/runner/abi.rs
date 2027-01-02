use super::template::{self, Mode, Values};
use super::wol;
use sha2::{Digest, Sha256};
use std::ffi::c_void;

type Write = unsafe extern "C" fn(*mut c_void, *const u8, usize);
type Read = unsafe extern "C" fn(*mut c_void, bool, *const u8, usize, *mut usize) -> *const u8;

unsafe fn text<'a>(p: *const u8, n: usize) -> Option<&'a str> {
    if n == 0 {
        return Some("");
    }
    if n > template::LIMIT || p.is_null() {
        return None;
    }
    std::str::from_utf8(unsafe { std::slice::from_raw_parts(p, n) }).ok()
}

// The native map owns the result until the next call. The &mut borrow stops
// a second lookup while the current string is being used. No key enumeration.
struct Context {
    data: *mut c_void,
    read: Option<Read>,
}
impl Values for Context {
    fn lookup(&mut self, argument: bool, key: &str) -> Option<&str> {
        let mut len = 0;
        let p = unsafe { (self.read?)(self.data, argument, key.as_ptr(), key.len(), &mut len) };
        if p.is_null() {
            return None;
        }
        unsafe { text(p, len) }
    }
}

#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn os_runner_text(
    source: *const u8,
    n: usize,
    kind: i32,
    ctx: *mut c_void,
    read: Option<Read>,
    output: *mut c_void,
    sink: Option<Write>,
) -> bool {
    let (Some(s), Some(write)) = ((unsafe { text(source, n) }), sink) else {
        return false;
    };
    let rendered = match kind {
        3 => std::borrow::Cow::Owned(super::phrase(s)),
        _ => {
            let mode = match kind {
                1 => Mode::Url,
                2 => Mode::Json,
                _ => Mode::Plain,
            };
            let Some(v) = template::render(s, &mut Context { data: ctx, read }, mode) else {
                return false;
            };
            v
        }
    };
    unsafe { write(output, rendered.as_ptr(), rendered.len()) };
    true
}

#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn os_runner_flag(
    kind: u32,
    source: *const u8,
    n: usize,
    default_value: bool,
) -> bool {
    let Some(s) = (unsafe { text(source, n) }) else {
        return kind == 2;
    };
    match kind {
        0 => super::station_tool(s),
        1 => super::download(s),
        2 => super::local(s),
        3 => match s.trim_ascii().to_ascii_lowercase().as_str() {
            "1" | "true" | "on" | "yes" => true,
            "0" | "false" | "off" | "no" => false,
            _ => default_value,
        },
        _ => false,
    }
}

#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn os_runner_wol(
    mac: *const u8,
    m: usize,
    ip: *const u8,
    n: usize,
    port: i32,
    output: *mut c_void,
    sink: Option<Write>,
) -> bool {
    let result = match (unsafe { text(mac, m) }, unsafe { text(ip, n) }) {
        (None, _) => Err(wol::MAC_ERROR.to_owned()),
        (_, None) => Err(wol::IP_ERROR.to_owned()),
        (Some(mac), Some(ip)) => wol::send(mac, ip, port),
    };
    if let Err(message) = result {
        if let Some(write) = sink {
            unsafe { write(output, message.as_ptr(), message.len()) };
        }
        return false;
    }
    true
}

// Compatibility with the existing PluginManager digest helper. The caller
// provides 64 bytes. Package signatures and trusted pins are not changed.
#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn os_package_sha256(p: *const u8, n: usize, output: *mut u8) -> bool {
    if output.is_null() || n > isize::MAX as usize || (p.is_null() && n != 0) {
        return false;
    }
    let data = if n == 0 {
        &[][..]
    } else {
        unsafe { std::slice::from_raw_parts(p, n) }
    };
    let digest = Sha256::digest(data);
    let dst = unsafe { std::slice::from_raw_parts_mut(output, 64) };
    let hex = b"0123456789abcdef";
    for (byte, pair) in digest.iter().zip(dst.as_chunks_mut::<2>().0) {
        pair[0] = hex[usize::from(byte >> 4)];
        pair[1] = hex[usize::from(byte & 15)];
    }
    true
}
