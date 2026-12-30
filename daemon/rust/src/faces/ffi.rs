use super::{AREA, CLOCK, Frame, HEIGHT, NAMES, WIDTH, id, render};
use std::ffi::{CStr, c_char};

/// # Safety
/// When len > 0, name must be readable for len bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_face_id(name: *const u8, len: usize) -> i32 {
    if name.is_null() || len == 0 || len > 32 {
        return -1;
    }
    id(unsafe { std::slice::from_raw_parts(name, len) }).map_or(-1, |i| i as i32)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_face_name(index: i32) -> *const c_char {
    NAMES.get(index as usize).unwrap_or(&NAMES[0]).0.as_ptr()
}

/// # Safety
/// Each non-null argument points to a NUL-terminated string, borrowed for
/// this call only. This chooses a local screen mode, never the ring mode.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_face_clock(
    in_face_mode: bool,
    configured: *const c_char,
    persona: *const c_char,
) -> bool {
    if !in_face_mode || configured.is_null() {
        return false;
    }
    let style = unsafe { CStr::from_ptr(configured) };
    if style == c"auto" {
        !persona.is_null() && unsafe { CStr::from_ptr(persona) } == NAMES[CLOCK].0
    } else {
        style == NAMES[CLOCK].0
    }
}

#[repr(C)]
pub struct Scene {
    pub voice: i32,
    pub alert: bool,
}

/// # Safety
/// Non-null strings are NUL-terminated and valid for this call.
/// Clock-only hides assistant faces, including transient persona cues.
/// Timers, calls, pairing codes and the firmware updater remain independent.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_face_scene(
    selected: *const c_char,
    voice: i32,
    alert: bool,
    kind: *const c_char,
) -> Scene {
    let hidden = !selected.is_null() && unsafe { CStr::from_ptr(selected) } == NAMES[CLOCK].0;
    let face_cue = if alert && !kind.is_null() {
        let kind = unsafe { CStr::from_ptr(kind) }.to_bytes();
        kind == b"face_none" || (hidden && kind.starts_with(b"face_"))
    } else {
        false
    };
    Scene {
        voice: if hidden { 0 } else { voice },
        alert: alert && !face_cue,
    }
}

/// # Safety
/// Output is an exclusive buffer of width * height packed RGB triples.
/// Android's C++ adapter verifies the layout. No borrowed pointers escape.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_face_render(
    style: i32,
    input: Frame,
    width: i32,
    height: i32,
    out: *mut u8,
) -> bool {
    if out.is_null() || !(1..=128).contains(&width) || !(1..=128).contains(&height) {
        return false;
    }
    let Some(pixels) = render(style as usize, input) else {
        return false;
    };
    let (w, h) = (width as usize, height as usize);
    if w == WIDTH && h == HEIGHT {
        unsafe {
            std::ptr::copy_nonoverlapping(pixels.as_ptr().cast::<u8>(), out, AREA * 3);
        }
    } else {
        let dest = unsafe { std::slice::from_raw_parts_mut(out.cast::<[u8; 3]>(), w * h) };
        for y in 0..h {
            for x in 0..w {
                dest[y * w + x] = pixels[(y * HEIGHT / h) * WIDTH + x * WIDTH / w];
            }
        }
    }
    true
}
