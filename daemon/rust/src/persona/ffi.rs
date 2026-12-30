use super::{DIALS, Profile, conversation, percent, profile_prompt, wake};
use std::ffi::c_char;

#[repr(C)]
#[derive(Copy, Clone)]
pub(super) struct Text {
    pub data: *const u8,
    pub len: usize,
}

impl Text {
    fn fixed(s: &'static str) -> Self {
        Self {
            data: s.as_ptr(),
            len: s.len(),
        }
    }

    /// # Safety
    /// The caller lends a readable span for the duration of this call.
    unsafe fn read(&self) -> &str {
        if self.len == 0 || self.len > 65536 || self.data.is_null() {
            return "";
        }
        let bytes = unsafe { std::slice::from_raw_parts(self.data, self.len) };
        std::str::from_utf8(bytes).unwrap_or_default()
    }
}

#[repr(C)]
pub(super) struct Dial {
    pub key: Text,
    pub label: Text,
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn os_persona_dial(index: usize) -> Dial {
    let (key, label) = DIALS.get(index).copied().unwrap_or_default();
    Dial {
        key: Text::fixed(key),
        label: Text::fixed(label),
    }
}

#[unsafe(no_mangle)]
pub(super) extern "C" fn os_persona_percent(value: f64) -> u8 {
    percent(value)
}

#[repr(C)]
pub(super) struct Prompt {
    pub body: Text,
    pub base: Text,
    pub assigned: Text,
    pub style: Text,
    pub memory: Text,
    pub traits: [i32; 3],
}

#[repr(C)]
pub(super) struct Levels {
    pub values: [u8; DIALS.len()],
}

#[repr(C)]
pub(super) struct Wake {
    pub name: [u8; 100],
    pub keyword: [u8; 100],
}

/// # Safety
/// All nonempty input spans must be valid and immutable during this call.
#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn os_persona_wake(
    base: Text,
    phrase: Text,
    keywords: Text,
    persona: Text,
    keep: bool,
    enabled: bool,
) -> Wake {
    let mut result = Wake {
        name: [0; 100],
        keyword: [0; 100],
    };
    let choice = unsafe {
        wake::select(
            base.read(),
            phrase.read(),
            keywords.read(),
            persona.read(),
            keep,
            enabled,
        )
    };
    if let Some(next) = choice {
        if next.name.len() < result.name.len() && next.keyword.len() < result.keyword.len() {
            result.name[..next.name.len()].copy_from_slice(next.name.as_bytes());
            result.keyword[..next.keyword.len()].copy_from_slice(next.keyword.as_bytes());
        }
    }
    result
}

// Two-pass length contract. The buffer belongs to std::string. Never copy
// a partial UTF-8 string or rely on a terminating byte in the input.
unsafe fn output(text: String, dest: *mut c_char, size: usize) -> usize {
    if !dest.is_null() && size >= text.len() && !text.is_empty() {
        unsafe { std::ptr::copy_nonoverlapping(text.as_ptr(), dest.cast(), text.len()) };
    }
    text.len()
}

/// # Safety
/// Input spans must be valid and immutable. A non-null buffer must be
/// writable for size bytes and disjoint from the borrowed inputs.
#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn os_persona_label(
    base: Text,
    stock_yandex: bool,
    keywords: Text,
    enabled: bool,
    dest: *mut c_char,
    size: usize,
) -> usize {
    let name = unsafe { wake::label(base.read(), stock_yandex, keywords.read(), enabled) };
    unsafe { output(name, dest, size) }
}

/// # Safety
/// Input spans must be valid and immutable. A non-null buffer must be
/// writable for size bytes and disjoint from the borrowed inputs.
#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn os_persona_prompt(
    input: Prompt,
    dest: *mut c_char,
    size: usize,
) -> usize {
    let p = unsafe {
        Profile {
            prompt: input.body.read(),
            base_name: input.base.read(),
            assigned: input.assigned.read(),
            style: input.style.read(),
            memory: input.memory.read(),
            traits: input.traits,
        }
    };
    unsafe { output(profile_prompt(p), dest, size) }
}

/// # Safety
/// Input spans must be valid and immutable. A non-null buffer must be
/// writable for size bytes and disjoint from the borrowed inputs.
#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn os_persona_conversation(
    id: Text,
    tone: Levels,
    dest: *mut c_char,
    size: usize,
) -> usize {
    let result = conversation(unsafe { id.read() }, tone.values.map(f64::from));
    unsafe { output(result, dest, size) }
}
