//! HDMI names in the TV menu and sysfs do not always use the same spelling.
//! Keep the driver token for writes. EDID, aliases and the current mode are
//! useful presentation data, never authority to switch to a new timing.
use serde_json::{Value, json};
use std::ffi::{CString, c_char};
use std::fs::{File, OpenOptions};
use std::io::{Read, Write};
use std::process::Command;
use std::sync::{LazyLock, Mutex};
mod preference;

const OUTPUT: &str = "/sys/class/display/mode";
const TX: &str = "/sys/class/amhdmitx/amhdmitx0";
const MAX_REQUEST: usize = 4096;
static SWITCH: LazyLock<Mutex<preference::State>> = LazyLock::new(|| {
    Mutex::new(preference::State::load(std::path::Path::new(
        preference::FILE,
    )))
});

#[derive(Default, Debug)]
struct Modes {
    connected: Option<bool>,
    current: String,
    preferred: String,
    available: Vec<String>,
    edid_4k: bool,
    edid_error: bool,
}

fn name_ok(s: &str) -> bool {
    (3..=31).contains(&s.len())
        && s.bytes().any(|b| b.is_ascii_digit())
        && s.bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'_' | b'-'))
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct Timing {
    width: u16,
    lines: u16,
    scan: char,
    hz: u16,
    chroma420: bool,
}
fn number(s: &str, min: usize, max: usize) -> Option<u16> {
    ((min..=max).contains(&s.len()) && s.as_bytes().iter().all(u8::is_ascii_digit))
        .then(|| s.parse().ok())
        .flatten()
        .filter(|n| *n > 0)
}
impl Timing {
    fn parse(name: &str) -> Option<Self> {
        if !name_ok(name) {
            return None;
        }
        let lower = name.to_ascii_lowercase();
        // The native menu has no frame rate in this entry. Do not invent one.
        if matches!(lower.as_str(), "4k2k-smpte" | "4k2k_smpte" | "4k2ksmpte") {
            return Some(Self {
                width: 4096,
                lines: 2160,
                scan: 'p',
                hz: 0,
                chroma420: false,
            });
        }
        let (spec, end) = lower.split_once("hz")?;
        let chroma420 = match end {
            "" => false,
            "420" | "-420" | "_420" => true,
            _ => return None,
        };
        let (width, lines, scan, rate) = if let Some(rest) = spec.strip_prefix("4k2k") {
            (3840, 2160, 'p', rest)
        } else if let Some(rest) = spec.strip_prefix("smpte") {
            (4096, 2160, 'p', rest)
        } else {
            let (width, size) = match spec.split_once('x') {
                Some((w, s)) => (number(w, 3, 4)?, s),
                None => (0, spec),
            };
            let pos = size.find(['p', 'i', '-', '_'])?;
            let lines = number(&size[..pos], 3, 4)?;
            let scan = if size.as_bytes()[pos] == b'i' {
                'i'
            } else {
                'p'
            };
            let width = if width == 0 && lines == 2160 {
                3840
            } else {
                width
            };
            (width, lines, scan, &size[pos + 1..])
        };
        let rate = rate.strip_prefix(['-', '_', 'p']).unwrap_or(rate);
        Some(Self {
            width,
            lines,
            scan,
            hz: number(rate, 2, 3)?,
            chroma420,
        })
    }
    fn uhd(self) -> bool {
        self.lines == 2160 && self.width >= 3840
    }
    fn label(self) -> String {
        let mut label = match (self.width, self.uhd()) {
            (4096, true) => String::from("4K DCI"),
            (3840, true) => String::from("4K UHD"),
            (0, _) => format!("{}{}", self.lines, self.scan),
            (w, _) => format!("{w} × {}", self.lines),
        };
        if self.hz != 0 {
            label.push_str(&format!(" · {} Гц", self.hz))
        }
        if self.chroma420 {
            label.push_str(" · 4:2:0")
        }
        label
    }
    fn order(self) -> (u16, u16, bool, bool) {
        (self.lines, self.hz, self.scan == 'p', !self.chroma420)
    }
}
fn label(name: &str) -> String {
    Timing::parse(name).map_or_else(|| name.to_owned(), Timing::label)
}

fn edid_has_4k(text: &str) -> bool {
    text.lines()
        .skip_while(|line| !line.contains("VIC (native"))
        .skip(1)
        .take_while(|line| !line.contains("Audio"))
        .filter(|line| {
            line.bytes()
                .all(|b| b.is_ascii_whitespace() || b.is_ascii_digit())
        })
        .flat_map(str::split_ascii_whitespace)
        .any(|s| matches!(s.parse::<u16>(), Ok(93..=107 | 114..=120 | 218 | 219)))
}

trait Driver {
    fn read(&self, attr: &str) -> String;
    fn set(&self, name: &str) -> bool;
    fn set_color(&self, color: &str) -> bool {
        let _ = color;
        false
    }
}
struct Android;
impl Driver for Android {
    fn read(&self, attr: &str) -> String {
        let path = if attr == "current" {
            OUTPUT.into()
        } else {
            format!("{TX}/{attr}")
        };
        let mut result = String::new();
        if File::open(path)
            .and_then(|f| f.take(16384).read_to_string(&mut result))
            .is_err()
        {
            return String::new();
        }
        result.trim().to_owned()
    }
    fn set(&self, name: &str) -> bool {
        // Never create a missing node. Submit the full sysfs value in one write.
        let line = format!("{name}\n");
        OpenOptions::new()
            .write(true)
            .open(OUTPUT)
            .and_then(|mut f| f.write(line.as_bytes()))
            .is_ok_and(|n| n == line.len())
    }
    fn set_color(&self, color: &str) -> bool {
        let line = format!("{color}\n");
        OpenOptions::new()
            .write(true)
            .open(format!("{TX}/attr"))
            .and_then(|mut f| f.write(line.as_bytes()))
            .is_ok_and(|n| n == line.len())
    }
}
impl Modes {
    fn add(&mut self, caps: &str) {
        for line in caps.lines() {
            let name = line.trim().trim_end_matches('*').trim_end();
            if !name_ok(name) {
                continue;
            }
            if self.preferred.is_empty() && line.trim_end().ends_with('*') {
                self.preferred = name.into()
            }
            if !self.available.iter().any(|s| s == name) {
                self.available.push(name.into())
            }
        }
    }
    fn read(hw: &impl Driver) -> Self {
        let connected = match hw.read("hpd_state").as_str() {
            "1" => Some(true),
            "0" => Some(false),
            _ => None,
        };
        let mut modes = Self {
            connected,
            ..Self::default()
        };
        if connected == Some(false) {
            return modes;
        }
        let current = hw.read("current");
        if name_ok(&current) {
            modes.current = current
        }
        for source in ["disp_cap", "cea_cap", "vesa_cap"] {
            modes.add(&hw.read(source))
        }
        let preferred = hw.read("preferred_mode");
        if modes.available.contains(&preferred) {
            modes.preferred = preferred
        }
        modes.edid_error = matches!(hw.read("edid_parsing").as_str(), "fail" | "failed");
        modes.edid_4k = !modes.edid_error && edid_has_4k(&hw.read("edid"));
        modes
    }
    fn describe(&self) -> Value {
        let mut names: Vec<_> = self
            .available
            .iter()
            .map(|name| (name, Timing::parse(name)))
            .collect();
        names.sort_by_key(|(_, timing)| std::cmp::Reverse(timing.map(Timing::order)));
        let mut active = &self.current;
        if !self.available.contains(active) {
            active = Timing::parse(active)
                .and_then(|t| names.iter().find(|(_, v)| *v == Some(t)))
                .map_or(active, |(raw, _)| *raw);
        }
        let choices: Vec<_> = names
            .iter()
            .map(|(raw, t)| {
                json!({
                    "raw":raw, "label":label(raw), "height":t.map_or(0,|t|t.lines),
                    "hz":t.map_or(0,|t|t.hz),"uhd":t.is_some_and(Timing::uhd),
                })
            })
            .collect();
        let outside = !self.current.is_empty() && !self.available.contains(active);
        let mut out = json!({
            "ok":true,"modes":self.available,"current":self.current,"choices":choices,
            "selection":active,"currentLabel":label(&self.current),"currentOnly":outside,
        });
        if let Some(connected) = self.connected {
            out["connected"] = json!(connected)
        }
        if !self.preferred.is_empty() {
            out["preferred"] = json!(self.preferred)
        }
        if self.edid_error {
            out["edidError"] = json!(true)
        }
        if self.edid_4k {
            out["edid4k"] = json!(true)
        }
        if outside && Timing::parse(active).is_some_and(Timing::uhd) {
            out["modeHint"] = json!(
                "Сейчас работает 4K. Драйвер не предлагает этот режим для повторного выбора. Остальные варианты доступны в настройках ТВ."
            );
        } else if names.iter().any(|(_, t)| t.is_some_and(Timing::uhd))
            && !names
                .iter()
                .any(|(_, t)| t.is_some_and(|t| t.uhd() && t.hz > 0))
        {
            out["modeHint"] = json!("4K доступно. Телевизор не сообщил частоту этого режима.");
        }
        out
    }
}

// A mode readback confirms a timing only. On Max the transmitter can
// retain the preceding TV's colour format after a display change.
fn color_token(raw: &str) -> Option<String> {
    let (space, depth) = raw.trim().split_once(',')?;
    let space = space.trim().to_ascii_lowercase();
    let depth = depth.trim().to_ascii_lowercase();
    if matches!(space.as_str(), "rgb" | "444" | "422" | "420")
        && matches!(depth.as_str(), "8bit" | "10bit" | "12bit" | "16bit")
    {
        Some(format!("{space},{depth}"))
    } else {
        None
    }
}

fn supported_colors(hw: &impl Driver) -> Vec<String> {
    let mut supported = Vec::new();
    for token in hw.read("dc_cap").lines().filter_map(color_token) {
        if !supported.contains(&token) {
            supported.push(token);
        }
    }
    supported
}

fn inspect(hw: &impl Driver) -> Value {
    let modes = Modes::read(hw);
    let mut out = modes.describe();
    if modes.connected != Some(true) {
        return out;
    }
    let color = color_token(&hw.read("attr"));
    let supported = supported_colors(hw);
    // Discard the mixed snapshot if the output changed during discovery.
    // Never use colour capabilities to grant a mode or write a sysfs node.
    if hw.read("hpd_state") != "1" || hw.read("current") != modes.current {
        return Modes::read(hw).describe();
    }
    if !supported.is_empty() {
        out["colorFormats"] = json!(supported);
    }
    if let Some(color) = color {
        if color.starts_with("420,")
            && Timing::parse(&modes.current).is_some_and(|t| t.lines <= 1080 && !t.chroma420)
        {
            let suggestion = if !modes.edid_error && supported.iter().any(|c| c == "rgb,8bit") {
                "Если цвета искажены, проверьте, можно ли выбрать RGB 8 бит в настройках экрана."
            } else {
                "Если цвета искажены, проверьте формат цвета в настройках экрана."
            };
            out["modeHint"] = json!(format!(
                "Станция передаёт цвет в формате 4:2:0. {suggestion}"
            ));
        }
        out["color"] = json!(color);
    }
    out
}

fn problem(code: u32, reason: &str) -> (u32, Value) {
    (code, json!({"ok":false,"error":reason}))
}
fn apply(hw: &impl Driver, body: &[u8]) -> (u32, Value) {
    let Ok(data) = serde_json::from_slice::<Value>(body) else {
        return problem(400, "missing mode");
    };
    let req_color = match data.get("color") {
        None | Some(Value::Null) => None,
        Some(v) => {
            let Some(raw) = v.as_str().map(str::trim) else {
                return problem(400, "invalid color format");
            };
            if raw.is_empty() {
                None
            } else {
                let Some(tok) = color_token(raw) else {
                    return problem(400, "invalid color format");
                };
                Some(tok)
            }
        }
    };
    let req_mode = match data.get("mode") {
        None | Some(Value::Null) => None,
        Some(v) => {
            let Some(s) = v.as_str().map(str::trim) else {
                return problem(400, "missing mode");
            };
            if s.is_empty() { None } else { Some(s) }
        }
    };
    if req_mode.is_none() && req_color.is_none() {
        return problem(400, "missing mode");
    }
    let caps = Modes::read(hw);
    if hw.read("hpd_state") == "0" {
        return problem(400, "mode not available on connected display");
    }
    let name = match req_mode {
        Some(s) if name_ok(s) => s.to_owned(),
        Some(_) => return problem(400, "missing mode"),
        None if name_ok(&caps.current) => caps.current.clone(),
        None => return problem(400, "missing mode"),
    };
    let mode_ok =
        caps.available.iter().any(|s| s == &name) || (req_color.is_some() && name == caps.current);
    if !mode_ok {
        return problem(400, "mode not available on connected display");
    }
    let prev_color = color_token(&hw.read("attr"));
    if let Some(ref color) = req_color {
        let supported = supported_colors(hw);
        if !supported.contains(color) || caps.connected != Some(true) || hw.read("hpd_state") != "1"
        {
            return problem(400, "color format not available on connected display");
        }
        if prev_color.as_deref() != Some(color.as_str()) && !hw.set_color(color) {
            return problem(500, "color write failed");
        }
    }
    // Re-apply the timing after changing attr so Amlogic amhdmitx renegotiates output.
    if (caps.current != name || req_color.is_some()) && !hw.set(&name) {
        if let (Some(color), Some(prev)) = (&req_color, &prev_color)
            && prev != color
        {
            let _ = hw.set_color(prev);
        }
        return problem(500, "write failed");
    }
    let active = hw.read("current");
    let applied =
        active == name || Timing::parse(&name).is_some_and(|t| Some(t) == Timing::parse(&active));
    let active_color = color_token(&hw.read("attr"));
    let mut out = json!({
        "ok": true,
        "mode": name,
        "activeMode": active,
        "activeLabel": label(&active),
        "appliedNow": applied,
        "rebootHint": !applied,
    });
    if let Some(color) = req_color {
        let color_applied = active_color.as_deref() == Some(color.as_str());
        out["color"] = json!(color);
        out["colorAppliedNow"] = json!(color_applied);
    }
    if let Some(c) = active_color {
        out["activeColor"] = json!(c);
    }
    (200, out)
}

fn show_native_settings() -> (u32, Value) {
    let Ok(_lock) = SWITCH.try_lock() else {
        return problem(409, "display busy");
    };
    // An explicit, local user action. No component or intent is taken from HTTP.
    let output = Command::new("/system/bin/timeout")
        .args([
            "5",
            "/system/bin/am",
            "start",
            "--user",
            "current",
            "-a",
            "com.yandex.tv.settings.ACTION_DISPLAY",
            "-p",
            "com.yandex.tv.settings",
        ])
        .output();
    if output.is_ok_and(|o| {
        o.status.success()
            && [o.stdout, o.stderr].iter().all(|s| {
                let msg = String::from_utf8_lossy(s);
                !msg.contains("Error") && !msg.contains("Exception")
            })
    }) {
        return (200, json!({"ok":true}));
    }
    problem(
        503,
        "Системные настройки экрана недоступны на этой прошивке.",
    )
}

/// # Safety
/// Caller lends len readable bytes (or null for empty requests) and a writable
/// status slot. The result belongs to os_hdmi_release.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_hdmi_request(
    op: u32,
    buf: *const u8,
    len: usize,
    status: *mut u32,
) -> *mut c_char {
    if status.is_null() {
        return std::ptr::null_mut();
    }
    let (code, body) = match op {
        0 => (200, preference::status(&Android)),
        1 if !buf.is_null() && (1..=MAX_REQUEST).contains(&len) => {
            // SAFETY: bounded by MAX_REQUEST, borrowed only during apply.
            preference::request(&Android, unsafe { std::slice::from_raw_parts(buf, len) })
        }
        2 => show_native_settings(),
        _ => problem(400, "invalid display request"),
    };
    // SAFETY: non-null output slot is owned by the caller.
    unsafe { *status = code };
    CString::new(body.to_string()).map_or(std::ptr::null_mut(), CString::into_raw)
}

/// # Safety
/// Free exactly once with the pointer returned by os_hdmi_request.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_hdmi_release(value: *mut c_char) {
    if !value.is_null() {
        // SAFETY: result was allocated by CString::into_raw.
        drop(unsafe { CString::from_raw(value) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::{Cell, RefCell};
    static TEST_APPLY_MU: Mutex<()> = Mutex::new(());
    #[derive(Default)]
    struct Sink<'a> {
        caps: &'a str,
        raw: String,
        edid: &'a str,
        color: &'a str,
        color_state: RefCell<String>,
        colors: &'a str,
        current: RefCell<String>,
        writes: RefCell<Vec<String>>,
        color_writes: RefCell<Vec<String>>,
        plugged: Cell<Option<bool>>,
        lose_signal: bool,
        refuse: bool,
        refuse_timing: bool,
    }
    impl Driver for Sink<'_> {
        fn read(&self, attr: &str) -> String {
            match attr {
                "disp_cap" => self.caps.into(),
                "rawedid" => self.raw.clone(),
                "attr" => {
                    let st = self.color_state.borrow();
                    if st.is_empty() {
                        self.color.into()
                    } else {
                        st.clone()
                    }
                }
                "dc_cap" => self.colors.into(),
                "current" => self.current.borrow().clone(),
                "hpd_state" => match self.plugged.get() {
                    Some(true) => "1",
                    Some(false) => "0",
                    None => "",
                }
                .into(),
                "edid" => {
                    if self.lose_signal {
                        self.plugged.set(Some(false))
                    }
                    self.edid.into()
                }
                _ => String::new(),
            }
        }
        fn set(&self, name: &str) -> bool {
            self.writes.borrow_mut().push(name.into());
            if self.refuse_timing {
                return false;
            }
            if !self.refuse {
                self.current.replace(name.into());
            }
            !self.refuse
        }
        fn set_color(&self, color: &str) -> bool {
            self.color_writes.borrow_mut().push(color.into());
            if !self.refuse {
                self.color_state.replace(color.into());
            }
            !self.refuse
        }
    }

    fn test_panel(id: u8) -> Sink<'static> {
        let mut bytes = [0u8; 128];
        bytes[..9].copy_from_slice(&[0, 255, 255, 255, 255, 255, 255, 0, id]);
        bytes[127] = 6u8.wrapping_sub(id);
        Sink {
            caps: "1080p60hz*\n1080i50hz\n1080i60hz",
            raw: bytes.iter().map(|b| format!("{b:02x}")).collect(),
            current: RefCell::new("1080p60hz".into()),
            plugged: Cell::new(Some(true)),
            ..Sink::default()
        }
    }

    fn temp_mode(test: &str) -> std::path::PathBuf {
        let file = std::env::temp_dir().join(format!("os-hdmi-{}-{test}", std::process::id()));
        let _ = std::fs::remove_file(&file);
        file
    }

    #[test]
    fn interlaced_choice_survives_reload_then_respects_native_changes() {
        let file = temp_mode("interlaced");
        let s = test_panel(1);
        let mut state = preference::State::load(&file);
        let (_, reply) = state.command(&s, &file, br#"{"mode":"1080i50hz"}"#);
        assert_eq!(reply["saved"], true);
        let mut restarted = preference::State::load(&file);
        s.current.replace("1080p60hz".into());
        restarted.tick(&s, 100, 1);
        restarted.tick(&s, 5099, 1);
        assert_eq!(s.read("current"), "1080p60hz");
        restarted.tick(&s, 5100, 1);
        assert_eq!(s.read("current"), "1080i50hz");
        s.current.replace("1080i60hz".into());
        restarted.tick(&s, 12000, 1);
        assert_eq!(s.read("current"), "1080i60hz");
        restarted.tick(&s, 13000, 0);
        restarted.tick(&s, 15000, -1);
        restarted.tick(&s, 20100, -1);
        assert_eq!(&*s.writes.borrow(), &["1080i50hz"; 3]);
        assert_eq!(
            restarted.command(&s, &file, br#"{"forgetMode":true}"#).0,
            200
        );
        assert!(!file.exists());
        let mut reset = preference::State::load(&file);
        s.current.replace("1080p60hz".into());
        reset.tick(&s, 0, 1);
        reset.tick(&s, 10000, 1);
        assert_eq!(s.read("current"), "1080p60hz");
    }

    #[test]
    fn pin_without_writes_and_never_switch_unknown_or_unsupported_tv() {
        let file = temp_mode("pin");
        let s = test_panel(2);
        s.current.replace("1080i60hz".into());
        let mut state = preference::State::load(&file);
        assert_eq!(
            state.command(&s, &file, br#"{"rememberCurrent":true}"#).1["saved"],
            true
        );
        assert!(s.writes.borrow().is_empty());
        for case in 0..5 {
            let mut other = test_panel(2);
            match case {
                0 => other = test_panel(3),
                1 => other.raw.truncate(255),
                2 => other.raw.replace_range(30..32, "ff"),
                3 => other.caps = "1080p60hz\n1080i50hz",
                _ => other.lose_signal = true,
            }
            let mut restarted = preference::State::load(&file);
            for t in [0, 6000, 31000, 60000] {
                restarted.tick(&other, t, 1);
            }
            assert!(other.writes.borrow().is_empty(), "case {case}");
        }
        let mut late = test_panel(2);
        let mut restarted = preference::State::load(&file);
        late.caps = "";
        restarted.tick(&late, 0, 1);
        restarted.tick(&late, 5200, 1);
        assert!(late.writes.borrow().is_empty());
        late.caps = "1080i60hz";
        late.refuse = true;
        restarted.tick(&late, 9000, 1);
        restarted.tick(&late, 18000, 1);
        assert_eq!(late.writes.borrow().len(), 1);
        std::fs::remove_file(file).unwrap();
    }

    #[test]
    fn reject_bad_modes_unconfirmed_writes_and_broken_files() {
        let file = temp_mode("invalid");
        let mut s = test_panel(4);
        let mut state = preference::State::load(&file);
        assert_eq!(state.command(&s, &file, br#"{"mode":"2160p60hz"}"#).0, 400);
        s.refuse = true;
        assert_ne!(
            state.command(&s, &file, br#"{"mode":"1080i60hz"}"#).1["saved"],
            true
        );
        assert!(!file.exists());
        std::fs::write(&file, b"{invalid").unwrap();
        let mut state = preference::State::load(&file);
        state.tick(&s, 0, 1);
        state.tick(&s, 10000, 1);
        assert_eq!(s.writes.borrow().len(), 1);
        std::fs::remove_file(file).unwrap();
    }

    #[test]
    fn monitor_inherits_tv_color_without_authorizing_new_modes_or_writes() {
        let mut sink = Sink {
            caps: "1080p60hz\n2160p60hz",
            plugged: Cell::new(Some(true)),
            current: RefCell::new("1080p60hz".into()),
            color: "420,12bit\r\n",
            colors: "420,12bit\nRGB, 8bit\nrgb,8bit\n444,10bit\nunknown\n2160p50hz",
            ..Sink::default()
        };
        let status = inspect(&sink);
        assert_eq!(status["color"], "420,12bit");
        assert_eq!(
            status["colorFormats"],
            json!(["420,12bit", "rgb,8bit", "444,10bit"])
        );
        assert_eq!(status["modes"], json!(["1080p60hz", "2160p60hz"]));
        assert!(status["modeHint"].as_str().unwrap().contains("RGB 8"));
        sink.colors = "420,12bit";
        assert!(!inspect(&sink)["modeHint"].as_str().unwrap().contains("RGB"));
        sink.current.replace("2160p60hz".into());
        assert!(inspect(&sink).get("modeHint").is_none());
        sink.current.replace("1080p60hz".into());
        sink.color = "rgb,8bit";
        assert!(inspect(&sink).get("modeHint").is_none());
        assert!(sink.writes.borrow().is_empty());
    }

    #[test]
    fn disconnected_or_malformed_color_does_not_create_options() {
        let mut sink = Sink {
            plugged: Cell::new(Some(true)),
            current: RefCell::new("1080p60hz".into()),
            color: "420,12bit\nrgb,8bit",
            colors: "rgb,8bitjunk\n444,8bit,more\nRGB\n420,7bit",
            ..Sink::default()
        };
        let status = inspect(&sink);
        assert!(status.get("color").is_none() && status.get("colorFormats").is_none());
        sink.color = "420,12bit";
        sink.colors = "rgb,8bit";
        sink.lose_signal = true;
        let status = inspect(&sink);
        assert_eq!(status["connected"], false);
        assert!(status.get("color").is_none() && status.get("colorFormats").is_none());
        assert!(status.get("modeHint").is_none());
        assert!(sink.writes.borrow().is_empty());
    }

    #[test]
    fn native_menu_names_and_order() {
        let sink = Sink {
            caps: "1080i60hz\n1080p60hz\n4k2k-24hz\n4k2k-25hz\n4k2k-30hz\n4k2k-50hz\n4k2k-60hz *\r\n4k2k-smpte\n4k2k-60hz",
            current: RefCell::new("2160p60hz".into()),
            ..Sink::default()
        };
        let result = Modes::read(&sink).describe();
        assert_eq!(result["preferred"], "4k2k-60hz");
        assert_eq!(result["current"], "2160p60hz");
        assert_eq!(result["selection"], "4k2k-60hz");
        assert_eq!(result["currentOnly"], false);
        let options = result["choices"].as_array().unwrap();
        assert_eq!(options.len(), 8);
        for (i, hz) in [60, 50, 30, 25, 24].iter().enumerate() {
            assert_eq!(options[i]["label"], format!("4K UHD · {hz} Гц"));
            assert_eq!(options[i]["hz"], *hz);
            assert_eq!(options[i]["uhd"], true);
        }
        assert_eq!(options[5]["label"], "4K DCI");
        assert_eq!(options[6]["raw"], "1080p60hz");
        assert!(sink.writes.borrow().is_empty());
    }
    #[test]
    fn non_advertised_timing_is_read_only() {
        let sink = Sink {
            caps: "1080p60hz",
            edid: "VIC (native 16):\n16 31 97\nAudio",
            current: RefCell::new("4k2k-60hz".into()),
            ..Sink::default()
        };
        let out = Modes::read(&sink).describe();
        assert_eq!(out["edid4k"], true);
        assert_eq!(out["currentOnly"], true);
        assert_eq!(out["currentLabel"], "4K UHD · 60 Гц");
        assert_eq!(out["modes"], json!(["1080p60hz"]));
        assert!(out["modeHint"].as_str().unwrap().contains("4K"));
        assert!(!edid_has_4k("97\nVIC (native 16):\n16 31\nAudio\n97"));
        assert!(sink.writes.borrow().is_empty());
    }
    #[test]
    fn chroma_scan_and_driver_suffix_remain_distinct() {
        for raw in [
            "4K2K-60Hz",
            "4k2k60hz",
            "3840x2160p60hz",
            "2160p60hz",
            "2160p-60hz",
        ] {
            assert_eq!(label(raw), "4K UHD · 60 Гц");
        }
        assert_eq!(label("smpte24hz"), "4K DCI · 24 Гц");
        assert_eq!(label("4096x2160p50hz"), "4K DCI · 50 Гц");
        assert_eq!(label("4k2k-60hz420"), "4K UHD · 60 Гц · 4:2:0");
        assert_eq!(label("1080i50hz"), "1080i · 50 Гц");
        assert_eq!(label("1280x720p60hz"), "1280 × 720 · 60 Гц");
        let s = Sink {
            caps: "2160p60hz420",
            current: RefCell::new("4k2k-60hz".into()),
            ..Sink::default()
        };
        assert_eq!(Modes::read(&s).describe()["currentOnly"], true);
        assert_eq!(label("unknown9"), "unknown9");
        let s = Sink {
            caps: "4k2k-smpte",
            ..Sink::default()
        };
        assert!(
            !Modes::read(&s).describe()["modeHint"]
                .as_str()
                .unwrap()
                .contains("0 Гц")
        );
    }
    #[test]
    fn caps_and_hotplug_are_authoritative() {
        let _guard = TEST_APPLY_MU.lock().unwrap_or_else(|e| e.into_inner());
        let mut s = Sink {
            caps: "1080p60hz\nnull edid\n../bad\n2160p60hz420\n4k2k-50hz",
            ..Sink::default()
        };
        let send = |s: &Sink, raw: &str| apply(s, json!({"mode":raw}).to_string().as_bytes());
        assert_eq!(
            Modes::read(&s).available,
            ["1080p60hz", "2160p60hz420", "4k2k-50hz"]
        );
        for name in [
            "2160p50hz",
            "2160p60hz",
            "4k2k-60hz",
            "1080p60hz\n720p50hz",
            "../bad",
            "null edid",
            "",
        ] {
            assert_eq!(send(&s, name).0, 400);
        }
        assert_eq!(apply(&s, b"{").0, 400);
        s.plugged.set(Some(false));
        assert!(Modes::read(&s).available.is_empty());
        assert_eq!(send(&s, "1080p60hz").0, 400);
        s.plugged.set(Some(true));
        s.lose_signal = true;
        assert_eq!(send(&s, "1080p60hz").0, 400);
        assert!(s.writes.borrow().is_empty());
        s.plugged.set(Some(true));
        s.lose_signal = false;
        assert_eq!(send(&s, "4k2k-50hz").1["appliedNow"], true);
        assert_eq!(send(&s, "4k2k-50hz").0, 200);
        assert_eq!(send(&s, "2160p60hz420").0, 200);
        assert_eq!(&*s.writes.borrow(), &["4k2k-50hz", "2160p60hz420"]);
        s.refuse = true;
        assert_eq!(send(&s, "1080p60hz").0, 500);
        assert_eq!(s.read("current"), "2160p60hz420");
    }

    #[test]
    fn color_format_switch_validates_dc_cap_and_reapplies_mode() {
        let _guard = TEST_APPLY_MU.lock().unwrap_or_else(|e| e.into_inner());
        let s = Sink {
            caps: "1080p60hz\n2160p60hz",
            colors: "420,12bit\nrgb,8bit\n444,8bit",
            color_state: RefCell::new("420,12bit".into()),
            current: RefCell::new("1080p60hz".into()),
            plugged: Cell::new(Some(true)),
            ..Sink::default()
        };
        assert_eq!(
            apply(&s, json!({"color":"444,12bit"}).to_string().as_bytes()).0,
            400
        );
        assert_eq!(
            apply(&s, json!({"color":"../bad"}).to_string().as_bytes()).0,
            400
        );
        assert!(s.color_writes.borrow().is_empty());
        let (code, body) = apply(&s, json!({"color":"rgb,8bit"}).to_string().as_bytes());
        assert_eq!(code, 200);
        assert_eq!(body["color"], "rgb,8bit");
        assert_eq!(body["colorAppliedNow"], true);
        assert_eq!(&*s.color_writes.borrow(), &["rgb,8bit"]);
        assert_eq!(&*s.writes.borrow(), &["1080p60hz"]);
        let (code2, body2) = apply(
            &s,
            json!({"mode":"2160p60hz","color":"444,8bit"})
                .to_string()
                .as_bytes(),
        );
        assert_eq!(code2, 200);
        assert_eq!(body2["appliedNow"], true);
        assert_eq!(body2["colorAppliedNow"], true);
        assert_eq!(&*s.color_writes.borrow(), &["rgb,8bit", "444,8bit"]);
        assert_eq!(&*s.writes.borrow(), &["1080p60hz", "2160p60hz"]);
        s.plugged.set(Some(false));
        assert_eq!(
            apply(&s, json!({"color":"rgb,8bit"}).to_string().as_bytes()).0,
            400
        );
    }

    #[test]
    fn rollback_color_when_timing_fails_and_ignore_stale_caps_without_hpd() {
        let _guard = TEST_APPLY_MU.lock().unwrap_or_else(|e| e.into_inner());
        let s = Sink {
            caps: "1080p60hz",
            colors: "420,12bit\nrgb,8bit",
            color: "420,12bit",
            current: RefCell::new("1080p60hz".into()),
            refuse_timing: true,
            ..Sink::default()
        };
        let request = br#"{"color":"rgb,8bit"}"#;
        assert_eq!(apply(&s, request).0, 400);
        assert!(s.color_writes.borrow().is_empty());
        s.plugged.set(Some(true));
        assert_eq!(apply(&s, request).0, 500);
        assert_eq!(&*s.color_writes.borrow(), &["rgb,8bit", "420,12bit"]);
        assert_eq!(s.read("attr"), "420,12bit");
    }

    #[test]
    fn ffi_rejects_malformed_requests_without_io() {
        let mut status = 0;
        for (op, len) in [(1, 0), (1, MAX_REQUEST + 1), (3, 0)] {
            // SAFETY: null is valid for inputs rejected before any buffer read.
            let p = unsafe { os_hdmi_request(op, std::ptr::null(), len, &mut status) };
            assert_eq!(status, 400);
            assert!(!p.is_null());
            // SAFETY: returned pointer has a single owner.
            unsafe { os_hdmi_release(p) }
        }
    }
}
