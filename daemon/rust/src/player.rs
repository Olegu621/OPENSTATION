//! Decide what actually started and whether the launcher still needs to open it.
//! Do not treat a successful dispatch to a plugin as confirmation of playback.

mod resume;
mod start;
mod voice;

use std::ffi::{CString, c_char};

fn owned(text: String) -> *mut c_char {
    CString::new(text).map_or(std::ptr::null_mut(), CString::into_raw)
}

/// # Safety
/// All four views are borrowed for this call. Free the result with os_music_string_free.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_song_query(
    request: Bytes,
    query: Bytes,
    title: Bytes,
    artist: Bytes,
) -> *mut c_char {
    // SAFETY: the router owns all string storage until this function returns.
    let (request, query, title, artist) =
        unsafe { (request.text(), query.text(), title.text(), artist.text()) };
    let search = crate::song_request::prepare(request, query, title, artist);
    if search.is_empty() || search == query {
        std::ptr::null_mut()
    } else {
        owned(search)
    }
}

/// # Safety
/// Only accepts null or a string returned by one of the music functions once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_music_string_free(p: *mut c_char) {
    if !p.is_null() {
        // SAFETY: the C++ owner returns the original allocation once.
        drop(unsafe { CString::from_raw(p) });
    }
}

#[repr(C)]
pub struct Bytes {
    data: *const u8,
    size: usize,
}

impl Bytes {
    #[cfg(test)]
    fn of(text: &str) -> Self {
        Self {
            data: text.as_ptr(),
            size: text.len(),
        }
    }

    unsafe fn text(&self) -> &str {
        // SAFETY: inherited from the borrowed view.
        std::str::from_utf8(unsafe { self.read() }).unwrap_or("")
    }

    // SAFETY: see the borrowing contract of both entry points.
    unsafe fn read(&self) -> &[u8] {
        if self.size == 0 || self.size > isize::MAX as usize || self.data.is_null() {
            return &[];
        }
        // SAFETY: the C++ owner keeps this allocation alive through the call.
        unsafe { core::slice::from_raw_parts(self.data, self.size) }
    }
}

#[cfg(test)]
fn consume(p: *mut c_char) -> String {
    assert!(!p.is_null());
    // SAFETY: tests transfer a freshly returned string exactly once.
    unsafe {
        let value = std::ffi::CStr::from_ptr(p).to_str().unwrap().to_owned();
        os_music_string_free(p);
        value
    }
}

#[repr(C)]
pub struct Reply {
    tool: Bytes,
    request: Bytes,
    action: Bytes,
    service: Bytes,
    ok: u8,
    error: u8,
    buffering: u8,
    auth_required: u8,
    confirmed: u8,
    playing: u8,
    has_playing: u8,
    pending: u8,
    user_action: u8,
    bad_state: u8,
    opened: u8,
    open_ui: u8,
    has_action: u8,
}

fn yandex_source(source: &[u8]) -> bool {
    // "local" is the Music folder handled by the same Android player.
    matches!(
        source,
        b"yandex"
            | b"my_wave"
            | b"search"
            | b"search_single"
            | b"likes"
            | b"playlist"
            | b"track"
            | b"track_then_wave"
            | b"recent_then_wave"
            | b"podcast_episode"
            | b"podcast"
            | b"audiobook"
            | b"album"
            | b"artist"
            | b"chart"
            | b"playlist_of_the_day"
    )
}

/// # Safety
/// Non-empty views must point to a readable immutable allocation of size bytes
/// for the duration of this call. No NUL terminator is required.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_player_yandex_source(source: Bytes) -> u8 {
    // SAFETY: only borrowed during this call.
    u8::from(yandex_source(unsafe { source.read() }))
}

fn plugin(id: &[u8]) -> bool {
    let valid = |b: u8| b.is_ascii_lowercase() || b.is_ascii_digit();
    (2..=48).contains(&id.len())
        && valid(id[0])
        && id.iter().all(|&b| valid(b) || matches!(b, b'_' | b'-'))
}

const NONE: u8 = 0;
const RADIO: u8 = 1;
const YANDEX: u8 = 2;
const SERVICE: u8 = 3;

fn started(r: &Reply, tool: &[u8], request: &[u8], action: &[u8], service: &[u8]) -> u8 {
    if r.ok == 0 || r.error != 0 || r.buffering != 0 || r.auth_required != 0 {
        return NONE;
    }
    if tool == b"radio_control" && action == b"play" && r.playing != 0 {
        return RADIO;
    }
    if r.confirmed == 0 {
        return NONE;
    }
    if tool == b"ym_play_exact" {
        return YANDEX;
    }
    if tool != b"music_control"
        || !matches!(request, b"play_query" | b"play_my_wave" | b"play_liked")
    {
        return NONE;
    }
    match service {
        b"yandex" => YANDEX,
        b"radio" => RADIO,
        b"spotify" | b"soundcloud" | b"qobuz" | b"tidal" | b"navidrome" => SERVICE,
        _ if service.strip_prefix(b"plugin:").is_some_and(plugin)
            && r.pending == 0
            && r.user_action == 0
            && r.bad_state == 0
            && (r.has_playing == 0 || r.playing != 0) =>
        {
            SERVICE
        }
        _ => NONE,
    }
}

/// # Safety
/// The caller lends an initialized, aligned Reply with all non-empty views
/// readable and immutable through this call. No pointers are returned.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_player_choice(reply: *const Reply, for_ui: u8) -> u8 {
    // SAFETY: non-null pointers are valid under the contract above.
    let Some(r) = (unsafe { reply.as_ref() }) else {
        return NONE;
    };
    if for_ui != 0 && r.opened != 0 {
        return NONE;
    }
    // SAFETY: all four strings remain owned by the command dispatcher.
    let (tool, request, action, service) = unsafe {
        (
            r.tool.read(),
            r.request.read(),
            r.action.read(),
            r.service.read(),
        )
    };
    let choice = started(r, tool, request, action, service);
    if for_ui == 0 || r.open_ui == 0 {
        return choice;
    }
    // Only some Android commands actually forward openUi. Prefer the
    // resolved action, which can differ from the request (e.g. play_liked).
    let resolved = if r.has_action != 0 { action } else { request };
    match choice {
        RADIO => NONE,
        YANDEX
            if tool == b"ym_play_exact" || matches!(resolved, b"play_my_wave" | b"play_query") =>
        {
            NONE
        }
        _ => choice,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn exact_source() {
        assert!(yandex_source(b"my_wave"));
        assert!(yandex_source(b"playlist_of_the_day"));
        assert!(!yandex_source(b"local"));
        assert!(!yandex_source(b"track\0radio"));
    }
    #[test]
    fn plugin_ids() {
        assert!(plugin(b"4a-b_0"));
        assert!(plugin(&[b'a'; 48]));
        assert!(!plugin(&[b'a'; 49]));
        for invalid in [
            b"".as_slice(),
            b"x",
            b"_p",
            b"a.B",
            b"aZ",
            b"a\0b",
            b"a\xff",
        ] {
            assert!(!plugin(invalid));
        }
    }
}
