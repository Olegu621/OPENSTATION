//! OTA policies operate on borrowed bytes. By construction there is no UTF-8 conversion
//! of paths and no temporary Version/Vec allocation when comparing manifests.
use std::cmp::Ordering;
use std::ffi::c_long;

#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod branding;

#[cfg(any(target_os = "android", target_os = "linux"))]
mod handoff;
#[cfg(any(test, target_os = "android", target_os = "linux"))]
mod report;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod staging;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod status;

#[repr(C)]
pub struct View {
    data: *const u8,
    size: usize,
}

impl View {
    // All FFI arguments are borrowed std::strings represented by their byte ranges.
    // The returned slice is tied to the argument, never stored or passed back by address.
    pub(crate) fn get(&self) -> &[u8] {
        if self.size == 0 || self.size > isize::MAX as usize || self.data.is_null() {
            return &[];
        }
        // SAFETY: private fields. Callers must uphold the ABI contract in ota_rust.hpp.
        unsafe { std::slice::from_raw_parts(self.data, self.size) }
    }
}

#[repr(C)]
#[derive(Default, Debug, PartialEq, Eq)]
pub struct Span {
    start: usize,
    size: usize,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_dns_hint(error: View) -> *const std::ffi::c_char {
    if error.get().starts_with(b"DNS failed:") {
        c"Станция не смогла найти сервер обновлений. Проверьте интернет и DNS на самой станции. Bluetooth соединяет пульт со станцией, но не даёт ей интернет.".as_ptr()
    } else {
        std::ptr::null()
    }
}

fn span(source: &[u8], part: &[u8]) -> Span {
    if part.is_empty() {
        return Span::default();
    }
    Span {
        start: (part.as_ptr() as usize) - (source.as_ptr() as usize),
        size: part.len(),
    }
}

fn trim(mut s: &[u8]) -> &[u8] {
    while matches!(s.first(), Some(b' ' | b'\r' | b'\n' | b'\t')) {
        s = &s[1..];
    }
    while matches!(s.last(), Some(b' ' | b'\r' | b'\n' | b'\t')) {
        s = &s[..s.len() - 1];
    }
    s
}

fn normalize(input: &[u8]) -> &[u8] {
    let v = trim(input);
    if matches!(v.first(), Some(b'v' | b'V')) {
        trim(&v[1..])
    } else {
        v
    }
}

// Numeric fields saturate as in the original updater. Empty components are
// skipped, absent trailing components count as zero. Build metadata is ignored.
fn numeric(s: &[u8]) -> u64 {
    s.iter().fold(0u64, |n, &d| {
        n.saturating_mul(10).saturating_add((d - b'0') as u64)
    })
}

fn version_fields(mut input: &[u8]) -> (&[u8], &[u8]) {
    while matches!(input.first(), Some(b'v' | b'V')) {
        input = &input[1..];
    }
    let len = input
        .iter()
        .take_while(|&&d| d == b'.' || d.is_ascii_digit())
        .count();
    let pre = input[len..]
        .strip_prefix(b"-")
        .and_then(|v| v.split(|&d| d == b'+').next())
        .unwrap_or_default();
    (&input[..len], pre)
}

fn components(v: &[u8]) -> impl Iterator<Item = &[u8]> {
    v.split(|&d| d == b'.').filter(|v| !v.is_empty())
}

fn compare(a: &[u8], b: &[u8]) -> Ordering {
    let (a, pa) = version_fields(a);
    let (b, pb) = version_fields(b);
    let mut left = components(a).map(numeric);
    let mut right = components(b).map(numeric);
    loop {
        let (x, y) = (left.next(), right.next());
        if x.is_none() && y.is_none() {
            break;
        }
        let order = x.unwrap_or_default().cmp(&y.unwrap_or_default());
        if order != Ordering::Equal {
            return order;
        }
    }
    let mut left = components(pa).peekable();
    let mut right = components(pb).peekable();
    let released = left.peek().is_none().cmp(&right.peek().is_none());
    if released != Ordering::Equal {
        return released;
    }
    loop {
        let (x, y) = (left.next(), right.next());
        let (Some(x), Some(y)) = (x, y) else {
            return x.cmp(&y);
        };
        let order = match (
            x.iter().all(u8::is_ascii_digit),
            y.iter().all(u8::is_ascii_digit),
        ) {
            (true, true) => numeric(x).cmp(&numeric(y)),
            (true, false) => Ordering::Less,
            (false, true) => Ordering::Greater,
            (false, false) => x.cmp(y),
        };
        if order != Ordering::Equal {
            return order;
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_compare(a: View, b: View) -> i32 {
    compare(a.get(), b.get()) as i32
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_version(input: View) -> Span {
    let s = input.get();
    span(s, normalize(s))
}

#[repr(C)]
#[derive(Default)]
pub struct Marker {
    pid: c_long,
    version: Span,
}

fn marker(raw: &[u8]) -> Option<Marker> {
    let s = trim(raw);
    let s = s.strip_prefix(b"+").unwrap_or(s);
    let n = s.iter().take_while(|d| d.is_ascii_digit()).count();
    if n == 0 || !matches!(s.get(n), None | Some(b' ' | b'\t')) || raw.contains(&0) {
        return None;
    }
    let pid = c_long::try_from(numeric(&s[..n])).ok()?;
    if pid == 0 {
        return None;
    }
    let version = trim(&s[n..])
        .split(|c| c.is_ascii_whitespace())
        .next()
        .unwrap_or_default();
    Some(Marker {
        pid,
        version: span(raw, normalize(version)),
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_marker(input: View) -> Marker {
    marker(input.get()).unwrap_or_default()
}

#[repr(C)]
pub struct Message {
    text: Span,
    clipped: u32,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_error(input: View, limit: usize) -> Message {
    let raw = input.get();
    let mut text = trim(raw);
    let clipped = limit > 0 && text.len() > limit;
    if clipped {
        let mut cut = limit;
        while cut > 0 && text[cut] & 0xC0 == 0x80 {
            cut -= 1;
        }
        text = trim(&text[..cut]);
    }
    Message {
        text: span(raw, text),
        clipped: (clipped && !text.is_empty()) as u32,
    }
}

const MIB: u64 = 1024 * 1024;

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_required(
    downloads: u64,
    backup: u64,
    launcher: u64,
    ime: u64,
    legacy: u32,
) -> u64 {
    // Old Android needs a second staging file but only one installer runs at a time.
    let staging = if legacy != 0 { launcher.max(ime) } else { 0 };
    [backup, launcher, ime, staging, 16 * MIB]
        .into_iter()
        .fold(downloads, u64::saturating_add)
        .max(40 * MIB)
}

#[repr(C)]
pub struct Progress {
    percent: i32,
    megabytes: i64,
    total_megabytes: i64,
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_progress(size: i64, received: usize, start: i32, end: i32) -> Progress {
    if size <= 0 {
        return Progress {
            percent: start,
            megabytes: 0,
            total_megabytes: 0,
        };
    }
    let total = size as u64;
    let bytes = (received as u64).min(total);
    let total_mb = total.div_ceil(MIB);
    let mb = if bytes == total {
        total_mb
    } else {
        bytes / MIB
    };
    let percent = start as i128 + (end as i128 - start as i128) * bytes as i128 / total as i128;
    Progress {
        percent: percent as i32,
        megabytes: mb as i64,
        total_megabytes: total_mb as i64,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_repair(known: u32, installed: u32, actual: View, expected: View) -> u32 {
    let (a, e) = (actual.get(), expected.get());
    (known != 0 && !e.is_empty() && (installed == 0 || !a.is_empty() && a != e)) as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_changed(missing: u32, tracked: View, remote: View, order: i32) -> u32 {
    let (t, r) = (tracked.get(), remote.get());
    (!r.is_empty() && (missing != 0 || if t.is_empty() { order > 0 } else { t != r })) as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_base_apk(input: View) -> Span {
    let raw = input.get();
    let mut first = None;
    for line in raw.split(|&d| d == b'\n') {
        let line = line.strip_suffix(b"\r").unwrap_or(line);
        if !line.starts_with(b"package:/") || line.contains(&0) {
            continue;
        }
        let path = &line[b"package:".len()..];
        if path.ends_with(b"/base.apk") {
            return span(raw, path);
        }
        first.get_or_insert(path);
    }
    first.map_or_else(Span::default, |file| span(raw, file))
}

fn has_ime(list: &[u8], wanted: &[u8]) -> bool {
    let wanted = trim(wanted);
    !wanted.is_empty()
        && list
            .split(|&d| matches!(d, b':' | b'\n' | b'\r'))
            .any(|entry| trim(entry.split(|&d| d == b';').next().unwrap_or_default()) == wanted)
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_has_ime(list: View, wanted: View) -> u32 {
    has_ime(list.get(), wanted.get()) as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_select_ime(current: View, registry: View, own: View) -> u32 {
    let (cur, all) = (trim(current.get()), registry.get());
    (cur != own.get()
        && (cur.is_empty()
            || cur == b"null"
            || cur.starts_with(b"ru.yandex.androidkeyboard")
            || !all.is_empty() && !has_ime(all, cur))) as u32
}

fn valid(track: &[u8]) -> bool {
    matches!(track, b"stable" | b"beta")
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_track(track: View) -> u32 {
    valid(track.get()) as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_accepts(
    selected: View,
    declared: View,
    channel: View,
    device: View,
) -> u32 {
    let (selected, channel) = (selected.get(), channel.get());
    (valid(selected)
        && selected == declared.get()
        && (channel == device.get() || selected == b"stable" && channel.is_empty())) as u32
}

fn utc(value: &[u8]) -> bool {
    const FORMAT: &[u8] = b"0000-00-00T00:00:00Z";
    value.len() == FORMAT.len()
        && value.iter().zip(FORMAT).all(|(&v, &f)| {
            if f == b'0' {
                v.is_ascii_digit()
            } else {
                v == f
            }
        })
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_older(order: i32, remote: View, installed: View) -> u32 {
    if order != 0 {
        return (order < 0) as u32;
    }
    let (a, b) = (remote.get(), installed.get());
    (utc(a) && utc(b) && a < b) as u32
}

#[unsafe(no_mangle)]
pub extern "C" fn os_ota_request(
    selected: View,
    latest: View,
    built: View,
    requested: View,
    version: View,
    time: View,
) -> u32 {
    let track = requested.get();
    let version = version.get();
    if track.is_empty() {
        return (selected.get() == b"stable" && version.is_empty() && time.get().is_empty()) as u32;
    }
    (valid(track)
        && track == selected.get()
        && !version.is_empty()
        && version == latest.get()
        && time.get() == built.get()) as u32
}

#[cfg(test)]
mod tests {
    use super::*;
    fn view(s: &'static [u8]) -> View {
        View {
            data: s.as_ptr(),
            size: s.len(),
        }
    }

    #[test]
    fn release_precedence_with_legacy_padding_and_overflow() {
        let series: &[&[u8]] = &[
            b"0",
            b"v1.0-alpha",
            b"1-alpha.1",
            b"1-alpha.beta",
            b"1-beta",
            b"1-beta.2",
            b"1-beta.11",
            b"1-rc.1",
            b"1.0.0",
            b"V1..0.0.3",
            b"2.0.45",
            b"2.0.46",
            b"18446744073709551614",
            b"9999999999999999999999999999999",
        ];
        for (i, &a) in series.iter().enumerate() {
            for (j, &b) in series.iter().enumerate() {
                assert_eq!(compare(a, b), i.cmp(&j));
            }
        }
        assert_eq!(compare(b"v2.00.046+time", b"2.0.46.0"), Ordering::Equal);
        assert_eq!(
            compare(b"2-beta.0001+rebuild", b"2-beta.1"),
            Ordering::Equal
        );
        assert_eq!(
            compare(b"1.999999999999999999999999", b"1.18446744073709551615"),
            Ordering::Equal
        );
    }

    #[test]
    fn filters_incomplete_readiness_and_clips_at_utf8_boundaries() {
        assert!(marker(b"1844674407370955161900 v2").is_none());
        assert!(marker(b"42\0 v2").is_none());
        let v = b" \t123\tV2.0.46 ignored\r\n";
        let result = marker(v).unwrap();
        assert_eq!(result.pid, 123);
        assert_eq!(&v[result.version.start..][..result.version.size], b"2.0.46");
        let text = "  Станция не готова.  ";
        for n in 0..text.len() {
            let message = os_ota_error(view(text.as_bytes()), n);
            let clipped = &text[message.text.start..][..message.text.size];
            assert!(n == 0 || clipped.len() <= n);
        }
    }

    #[test]
    fn storage_accounts_for_only_the_larger_temp_copy_and_never_wraps() {
        assert_eq!(os_ota_required(0, 0, 0, 0, 1), 40 * MIB);
        assert_eq!(
            os_ota_required(40 * MIB, 2 * MIB, 32 * MIB, MIB, 0),
            91 * MIB
        );
        assert_eq!(
            os_ota_required(40 * MIB, 2 * MIB, MIB, 32 * MIB, 1),
            123 * MIB
        );
        assert_eq!(os_ota_required(u64::MAX - 100, 512, 2, 111, 1), u64::MAX);
        assert_eq!(os_ota_progress(1, usize::MAX, 0, 100).percent, 100);
        assert_eq!(os_ota_progress(i64::MAX, 128, 100, 0).percent, 100);
        assert_eq!(os_ota_progress(19, 5, 20, 80).percent, 35);
    }

    #[test]
    fn same_release_max_bridge_offers_full_launcher_exactly_once() {
        let version = || view(b"2.0.55");
        let stamp = || view(b"2027-01-02T01:11:54Z");
        let bridge = || view(b"compact-apk");
        let full = || view(b"full-apk");
        let order = os_ota_compare(version(), version());
        assert_eq!(os_ota_older(order, stamp(), stamp()), 0);
        assert_eq!(os_ota_changed(0, bridge(), full(), order), 1);
        assert_eq!(os_ota_changed(0, full(), full(), order), 0);
    }

    #[test]
    fn no_cross_device_release_and_no_stale_beta() {
        let stable = || view(b"stable");
        assert_eq!(
            os_ota_accepts(stable(), stable(), view(b"one"), view(b"max")),
            0
        );
        assert_eq!(
            os_ota_accepts(stable(), stable(), view(b""), view(b"midi")),
            1
        );
        assert_eq!(
            os_ota_accepts(view(b"beta"), view(b"beta"), view(b""), view(b"one")),
            0
        );
        assert_eq!(
            os_ota_older(
                0,
                view(b"2026-12-27T23:59:59Z"),
                view(b"2026-12-28T00:00:00Z")
            ),
            1
        );
        assert_eq!(
            os_ota_older(
                0,
                view(b"2026-12-27 23:59:59Z"),
                view(b"2026-12-28T00:00:00Z")
            ),
            0
        );
    }

    #[test]
    fn installed_path_cannot_be_truncated_by_a_nul() {
        let s = view(b"package:/a\0/trick/base.apk\r\npackage:/b/base.apk\r\n");
        assert_eq!(os_ota_base_apk(s).size, b"/b/base.apk".len());
        assert!(has_ime(b"foo:x.y/.MyIme;1;2:other", b"x.y/.MyIme"));
        assert!(!has_ime(b"foo:x.y/.MyIme;1;2:other", b"x.y/.My"));
    }
}
