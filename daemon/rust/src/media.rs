//! Android media-source decisions and confirmation windows. Adapted from
//! iblinowski's Station One report and playback cases in OPENSTATION#72.
//! No cloud request, ADB or shell runs here. .tv_package is source identity,
//! while a catalog track id is metadata and may change under either player.
use std::ffi::{CStr, CString, c_char, c_void};
use std::time::{Duration, Instant};

const MAX_JSON: usize = 8192;
const STARTUP: u32 = 65_000;
const SWITCH: u32 = 15_000;
const FOCUS: Duration = Duration::from_millis(1500);

fn spotify(name: &str) -> bool {
    name.eq_ignore_ascii_case("spotify") || matches!(name, "Спотифай" | "спотифай" | "СПОТИФАЙ")
}

fn starts(action: &str) -> bool {
    matches!(action, "play_query" | "play_liked")
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Plan {
    verify_ms: u32,
    poll_ms: u32,
    voice_ms: u32,
    release: bool,
}
fn plan(service: &str, action: &str, prior: &str, tv: bool) -> Plan {
    let release = tv && spotify(service) && starts(action);
    let (verify_ms, poll_ms) = match (release, prior) {
        (true, "playing" | "paused") => (SWITCH, 400),
        (true, _) => (STARTUP, 900),
        (false, _) => (5000, 150),
    };
    Plan {
        verify_ms,
        poll_ms,
        voice_ms: if release { STARTUP + 20_000 } else { 10_000 },
        release,
    }
}

#[repr(i32)]
#[derive(Debug, PartialEq, Eq)]
enum Dispatch {
    Rejected,
    Sent,
    Uncertain,
}

fn dispatch(output: &[u8], timed_out: bool) -> Dispatch {
    const PREFIX: &[u8] = b"MEDIA_JSON:";
    let valid = output.len() <= MAX_JSON
        && output
            .split(|&v| v == b'\n')
            .rev()
            .find_map(|line| line.strip_prefix(PREFIX))
            .and_then(|line| serde_json::from_slice::<serde_json::Value>(line).ok())
            .and_then(|msg| msg.get("ok").and_then(|v| v.as_bool()))
            == Some(true);
    match (valid, timed_out) {
        (true, _) => Dispatch::Sent,
        (false, true) => Dispatch::Uncertain,
        _ => Dispatch::Rejected,
    }
}

fn prefix(one: bool, dex: &CStr, mut push: impl FnMut(&CStr)) -> bool {
    let path = dex.to_bytes();
    if path.is_empty() || path.len() > 4096 {
        return false;
    }
    let mut cp = b"CLASSPATH=".to_vec();
    cp.extend_from_slice(path);
    let Ok(cp) = CString::new(cp) else {
        return false;
    };
    if one {
        // Android 6 env has no -u. Never interpolate an SSID, credential or
        // media argument into this constant program. "$@" preserves boundaries.
        for value in [
            c"/system/bin/sh",
            c"-c",
            c"unset LD_LIBRARY_PATH; exec \"$@\"",
            c"openstation-env",
            c"/system/bin/env",
        ] {
            push(value)
        }
    } else {
        for value in [c"/system/bin/env", c"-u", c"LD_LIBRARY_PATH"] {
            push(value)
        }
    }
    for value in [
        c"ANDROID_DATA=/data",
        c"ANDROID_ROOT=/system",
        cp.as_c_str(),
        c"/system/bin/app_process",
        c"/system/bin",
        c"FocusHelper",
    ] {
        push(value)
    }
    true
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct Focus {
    one: bool,
    ducked: bool,
    live_tv: bool,
    configured_tv: bool,
    playing_before: bool,
    transport: bool,
    cancelled: bool,
}
impl Focus {
    fn release(self, service: &str, action: &str, selected: &str) -> bool {
        if !self.one || !self.ducked || self.cancelled || (!service.is_empty() && !spotify(service))
        {
            return false;
        }
        if starts(action) {
            (self.live_tv || self.configured_tv) && (!service.is_empty() || spotify(selected))
        } else {
            self.live_tv && self.transport
        }
    }
    fn prepare(
        self,
        service: &str,
        action: &str,
        selected: &str,
        mut notify: impl FnMut(u8) -> bool,
    ) {
        if !self.release(service, action, selected)
            || !notify(0)
            || !self.playing_before
            || starts(action)
        {
            return;
        }
        let until = Instant::now() + FOCUS;
        // One can take a moment to return audio focus. Check Android itself
        // instead of trusting the pre-duck state. Limit expensive binder
        // snapshots to four. Never send play, including on timeout.
        for delay in [120, 240, 420, 600] {
            std::thread::sleep(Duration::from_millis(delay));
            if Instant::now() >= until || notify(1) {
                break;
            }
        }
    }
}

#[repr(C)]
pub struct Text {
    data: *const u8,
    size: usize,
}

impl Text {
    /// # Safety
    /// Caller supplies a readable slice for the current synchronous call.
    unsafe fn get(&self) -> &str {
        if self.size == 0 {
            return "";
        }
        if self.data.is_null() || self.size > 256 {
            return "\0";
        }
        // SAFETY: length bounded and borrowed from the caller.
        let s = unsafe { std::slice::from_raw_parts(self.data, self.size) };
        std::str::from_utf8(s).unwrap_or("\0")
    }
}

/// # Safety
/// All length-delimited strings must remain readable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_media_plan(service: Text, action: Text, prior: Text, tv: bool) -> Plan {
    // SAFETY: all three strings are borrowed from the caller.
    unsafe { plan(service.get(), action.get(), prior.get(), tv) }
}

type Push = unsafe extern "C" fn(*mut c_void, *const c_char);
type Notify = unsafe extern "C" fn(*mut c_void, u8) -> bool;

/// # Safety
/// dex is a valid NUL-terminated string. push copies the argument into ctx.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_focus_prefix(
    one: bool,
    dex: *const c_char,
    ctx: *mut c_void,
    push: Option<Push>,
) -> bool {
    let Some(push) = push else { return false };
    if ctx.is_null() || dex.is_null() {
        return false;
    }
    // SAFETY: arguments are valid only until the callback returns.
    unsafe { prefix(one, CStr::from_ptr(dex), |s| push(ctx, s.as_ptr())) }
}

/// # Safety
/// data is readable for size bytes. No data or pointers are retained.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_focus_dispatch(data: *const u8, size: usize, timed_out: bool) -> i32 {
    let out = if !data.is_null() && size <= MAX_JSON {
        // SAFETY: checked bounded input, no mutation.
        unsafe { std::slice::from_raw_parts(data, size) }
    } else {
        &[]
    };
    dispatch(out, timed_out) as i32
}

/// # Safety
/// All borrowed strings and the callback context remain live throughout this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_focus_prepare(
    flags: Focus,
    service: Text,
    action: Text,
    selected: Text,
    ctx: *mut c_void,
    notify: Option<Notify>,
) {
    let Some(notify) = notify else { return };
    if ctx.is_null() {
        return;
    }
    // SAFETY: synchronous callback and borrowed inputs as documented.
    unsafe {
        flags.prepare(service.get(), action.get(), selected.get(), |event| {
            notify(ctx, event)
        })
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_spotify_source(
    active: bool,
    package: bool,
    prefer_tv: bool,
    receiver: bool,
) -> u32 {
    if active && package {
        2
    } else if prefer_tv && !(active && receiver) {
        1
    } else {
        0
    }
}

#[repr(C)]
pub struct Sample {
    valid: bool,
    has_id: bool,
    same_id: bool,
    has_positions: bool,
    previous_ms: i64,
    now_ms: i64,
}

fn confirms(action: &str, before: &str, now: &str, s: Sample) -> bool {
    if !s.valid {
        return false;
    }
    match action {
        "next" | "prev" | "dislike" => {
            now == "playing"
                && s.has_id
                && (!s.same_id
                    || (action == "prev"
                        && s.has_positions
                        && s.previous_ms >= 2500
                        && s.now_ms >= 0
                        && s.previous_ms.saturating_sub(s.now_ms) > 2000))
        }
        "pause" | "stop" => matches!(now, "paused" | "idle"),
        "play_pause" => now != before && matches!(now, "playing" | "paused"),
        "play" => now == "playing",
        "play_my_wave" | "play_query" | "play_liked" => {
            now == "playing" && (before != "playing" || !s.same_id)
        }
        _ => false,
    }
}

/// # Safety
/// Caller provides readable strings throughout this synchronous call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_media_confirm(
    action: Text,
    before: Text,
    now: Text,
    sample: Sample,
) -> bool {
    // SAFETY: bounded strings from the single observation.
    unsafe { confirms(action.get(), before.get(), now.get(), sample) }
}

const UNLOCK: i32 = 0;
const ABORTED: i32 = 1;
const SAMPLE: i32 = 2;
const REPLACED: i32 = 3;

fn verify(
    p: Plan,
    mut event: impl FnMut(i32) -> bool,
    mut clock: impl FnMut() -> u32,
    mut pause: impl FnMut(u32),
) -> i32 {
    if p.release {
        event(UNLOCK);
    }
    let start = clock();
    let mut next = 0;
    loop {
        if event(ABORTED) {
            return if p.release { -1 } else { 0 };
        }
        if p.release && event(REPLACED) {
            return -1;
        }
        let elapsed = clock().saturating_sub(start);
        if elapsed >= p.verify_ms {
            return 0;
        }
        if elapsed >= next {
            let yes = event(SAMPLE);
            if p.release && (event(ABORTED) || event(REPLACED)) {
                return -1;
            }
            if yes {
                return 1;
            }
            next = clock().saturating_sub(start).saturating_add(p.poll_ms);
        } else {
            // A newer operation shouldn't wait out a 900 ms poll interval.
            pause((next - elapsed).min(p.verify_ms - elapsed).min(75));
        }
    }
}

type Event = unsafe extern "C" fn(*mut c_void, i32) -> bool;
/// # Safety
/// The caller controls the lock, service, and atomic command generation.
/// The callback must stay valid and must not unwind through this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_media_verify(p: Plan, ctx: *mut c_void, event: Option<Event>) -> i32 {
    let Some(event) = event else { return 0 };
    if ctx.is_null() || p.poll_ms == 0 || p.verify_ms > STARTUP {
        return 0;
    }
    let start = Instant::now();
    verify(
        p,
        // SAFETY: synchronous, mutually exclusive callbacks to the owner.
        |op| unsafe { event(ctx, op) },
        || start.elapsed().as_millis().min(u128::from(u32::MAX)) as u32,
        |delay| std::thread::sleep(Duration::from_millis(delay.into())),
    )
}

/// # Safety
/// Device event name is borrowed for this call only.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_spotify_accept_receiver(android: bool, event: Text) -> bool {
    // SAFETY: same lifetime as this call.
    !android || matches!(unsafe { event.get() }, "started" | "playing")
}

/// # Safety
/// All strings are length delimited. Empty artists are valid if one
/// side has yet to publish artist metadata.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_spotify_matches(
    title: Text,
    candidate: Text,
    artist: Text,
    author: Text,
) -> bool {
    // SAFETY: the four strings cannot escape this function.
    let (a, b, c, d) = unsafe { (title.get(), candidate.get(), artist.get(), author.get()) };
    !a.is_empty()
        && !a.contains('\0')
        && a.eq_ignore_ascii_case(b)
        && (c.is_empty() || d.is_empty() || (!c.contains('\0') && c.eq_ignore_ascii_case(d)))
}

// The cloud supplies catalog metadata, never a playback clock for a TV
// session. An Android seek or pause is authoritative even when the title
// and catalog ID stay the same.
#[unsafe(no_mangle)]
pub extern "C" fn os_spotify_clock(
    android: bool,
    from_tv: bool,
    changed: bool,
    timestamp: i64,
    now: i64,
) -> bool {
    android == from_tv
        && (!from_tv
            || changed
            || timestamp <= 0
            || now < timestamp
            || now.saturating_sub(timestamp) > 10_000)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;
    fn text(s: &str) -> Text {
        Text {
            data: s.as_ptr(),
            size: s.len(),
        }
    }
    #[test]
    fn one_does_not_depend_on_env_u_and_arguments_remain_separate() {
        let path = c"/data/local/One WiFi/focus.dex";
        for one in [true, false] {
            let mut values = Vec::new();
            assert!(prefix(one, path, |x| values.push(x.to_owned())));
            assert_eq!(values.len(), if one { 11 } else { 9 });
            assert_eq!(
                values[values.len() - 4].as_c_str(),
                c"CLASSPATH=/data/local/One WiFi/focus.dex"
            );
            assert_eq!(values.last().unwrap().as_c_str(), c"FocusHelper");
            assert_eq!(values.iter().any(|s| s.as_c_str() == c"-u"), !one);
            if one {
                assert_eq!(values[0].as_c_str(), c"/system/bin/sh");
                assert_eq!(values[2].as_c_str(), c"unset LD_LIBRARY_PATH; exec \"$@\"");
                assert_eq!(values[4].as_c_str(), c"/system/bin/env");
            }
        }
        assert!(!prefix(true, c"", |_| panic!("empty command")));
    }

    #[test]
    fn timeout_does_not_repeat_a_possibly_delivered_next() {
        let ok = b"ignored\r\nMEDIA_JSON:{\"ok\":true}\r\n";
        for timeout in [true, false] {
            assert_eq!(dispatch(ok, timeout), Dispatch::Sent);
            for bad in [
                b"MEDIA_JSON:{\"ok\":false}".as_slice(),
                b"",
                b"MEDIA_JSON:bad",
                b"MEDIA_JSON:{\"ok\":1}",
            ] {
                assert_eq!(
                    dispatch(bad, timeout),
                    if timeout {
                        Dispatch::Uncertain
                    } else {
                        Dispatch::Rejected
                    }
                );
            }
        }
        assert_eq!(dispatch(&[b' '; MAX_JSON + 1], true), Dispatch::Uncertain);
    }

    #[test]
    fn android_identity_is_independent_of_enriched_catalog_id() {
        for chosen in [true, false] {
            assert_eq!(os_spotify_source(true, true, chosen, true), 2);
            assert_eq!(os_spotify_source(true, false, chosen, true), 0);
            assert_eq!(
                os_spotify_source(false, false, chosen, false),
                u32::from(chosen)
            );
        }
        for event in [
            "started",
            "playing",
            "paused",
            "stopped",
            "disconnected",
            "changed",
        ] {
            // SAFETY: all string slices outlive the call.
            assert_eq!(
                unsafe { os_spotify_accept_receiver(true, text(event)) },
                matches!(event, "started" | "playing")
            );
            assert!(unsafe { os_spotify_accept_receiver(false, text(event)) });
        }
    }

    #[test]
    fn other_artist_or_old_title_cannot_replace_the_local_track() {
        let eq = |a: &str, b: &str, c: &str, d: &str| {
            // SAFETY: all strings live until this invocation returns.
            unsafe { os_spotify_matches(text(a), text(b), text(c), text(d)) }
        };
        assert!(!eq("Song", "New track", "A", "A"));
        assert!(!eq("Song", "Song", "A", "B"));
        assert!(eq("Song", "song", "A", "a"));
        assert!(eq("Song", "Song", "A", ""));
        assert!(!eq("", "", "", ""));
        assert!(!eq(&"a".repeat(300), &"a".repeat(300), "", ""));
    }

    #[test]
    fn startup_budget_only_for_catalog_intents() {
        for (service, tv) in [
            ("Спотифай", true),
            ("spotify", true),
            ("Spotify", true),
            ("yandex", true),
            ("spotify", false),
        ] {
            for action in ["play_query", "play_liked", "next", "pause", "play"] {
                let p = plan(service, action, "idle", tv);
                let is_intent =
                    tv && service != "yandex" && matches!(action, "play_query" | "play_liked");
                assert_eq!(p.release, is_intent);
                assert_eq!(p.verify_ms, if is_intent { 65_000 } else { 5000 });
                assert_eq!(p.voice_ms, if is_intent { 85_000 } else { 10_000 });
                if is_intent {
                    for prior in ["paused", "playing"] {
                        assert_eq!(plan(service, action, prior, tv).verify_ms, 15_000);
                    }
                }
            }
        }
        assert_eq!(std::mem::size_of::<Plan>(), 16);
        assert_eq!(std::mem::size_of::<Focus>(), 7);
    }

    #[test]
    fn slow_tv_start_and_pause_from_remote_are_bounded() {
        for (ready, cancel, expected) in [
            (52_000, u32::MAX, 1),
            (u32::MAX, 250, -1),
            (70_000, u32::MAX, 0),
        ] {
            let time = Cell::new(0);
            let mut probes = 0;
            let mut unlocked = false;
            let answer = verify(
                plan("spotify", "play_query", "idle", true),
                |op| match op {
                    UNLOCK => {
                        assert!(!unlocked);
                        unlocked = true;
                        true
                    }
                    ABORTED => false,
                    REPLACED => time.get() >= cancel,
                    SAMPLE => {
                        assert!(unlocked);
                        probes += 1;
                        time.get() >= ready
                    }
                    _ => unreachable!(),
                },
                || time.get(),
                |ms| time.set(time.get() + ms),
            );
            assert_eq!(answer, expected);
            assert!(unlocked && probes <= 73);
            assert!(time.get() <= 65_000 && time.get() <= cancel.saturating_add(75));
        }
    }

    #[test]
    fn replacement_during_the_probe_wins_even_over_success() {
        let mut newer = false;
        let result = verify(
            plan("spotify", "play_liked", "paused", true),
            |op| match op {
                SAMPLE => {
                    newer = true;
                    true
                }
                REPLACED => newer,
                _ => false,
            },
            || 0,
            |_| panic!("late command not cancelled"),
        );
        assert_eq!(result, -1);
    }

    #[test]
    fn paused_does_not_resume_and_other_services_keep_focus() {
        let mut f = Focus {
            one: true,
            ducked: true,
            live_tv: true,
            transport: true,
            ..Default::default()
        };
        let mut ops = Vec::new();
        f.prepare("", "next", "yandex", |op| {
            ops.push(op);
            true
        });
        assert_eq!(ops, [0]);
        f.playing_before = true;
        assert!(!f.release("radio", "pause", "spotify"));
        assert!(!f.release("", "play_liked", "yandex"));
        assert!(f.release("", "play_query", "spotify"));
        f.cancelled = true;
        assert!(!f.release("spotify", "next", "spotify"));
        f.cancelled = false;
        f.one = false;
        assert!(!f.release("spotify", "next", "spotify"));
    }

    #[test]
    fn stale_cover_refresh_never_rewinds_the_tv_clock() {
        assert!(!os_spotify_clock(true, false, true, 1000, 20_000));
        assert!(os_spotify_clock(true, true, true, 1000, 1100));
        assert!(!os_spotify_clock(true, true, false, 1000, 1100));
        assert!(os_spotify_clock(true, true, false, 1000, 12000));
        assert!(os_spotify_clock(false, false, false, 1000, 1100));
        assert!(!os_spotify_clock(false, true, true, 1000, 5000));
    }
    #[test]
    fn verify_transport_and_track_changes() {
        let s = || Sample {
            valid: true,
            has_id: true,
            same_id: true,
            has_positions: true,
            previous_ms: 3100,
            now_ms: 100,
        };
        assert!(confirms("prev", "playing", "playing", s()));
        assert!(!confirms("next", "playing", "playing", s()));
        assert!(!confirms("play_query", "playing", "playing", s()));
        assert!(confirms("pause", "playing", "paused", s()));
        assert!(!confirms("pause", "playing", "playing", s()));
        assert!(confirms(
            "next",
            "playing",
            "playing",
            Sample {
                same_id: false,
                ..s()
            }
        ));
        assert!(!confirms(
            "play",
            "idle",
            "playing",
            Sample {
                valid: false,
                ..s()
            }
        ));
        assert!(!confirms(
            "prev",
            "playing",
            "playing",
            Sample { now_ms: -1, ..s() }
        ));
        assert!(confirms("play_pause", "paused", "playing", s()));
        assert!(!confirms("seek", "playing", "playing", s()));
    }
}
