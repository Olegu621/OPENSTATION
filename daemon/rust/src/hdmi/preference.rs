//! Remember a confirmed driver mode for the last TV, across daemon/OTA restarts.
//! The audio route and CEC policy are independent. No worker or timer of our own.
use super::{Driver, Modes, SWITCH, Timing, apply, color_token, inspect, name_ok, problem};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::path::Path;

pub(super) const FILE: &str = "/data/local/openstation/.hdmi-mode";

// Use the complete, checksummed base block. Never log the serial or accept
// an all-zero/fallback EDID. Extension blocks can vary during negotiation.
fn panel(hw: &impl Driver) -> Option<String> {
    if hw.read("hpd_state") != "1" || matches!(hw.read("edid_parsing").as_str(), "fail" | "failed")
    {
        return None;
    }
    let raw = hw.read("rawedid");
    let mut bytes = [0u8; 128];
    let block = raw.get(..256)?;
    if !block.is_ascii() {
        return None;
    }
    for (i, dst) in bytes.iter_mut().enumerate() {
        *dst = u8::from_str_radix(&block[2 * i..2 * i + 2], 16).ok()?;
    }
    if bytes[..8] != [0, 255, 255, 255, 255, 255, 255, 0]
        || bytes[8..10] == [0, 0]
        || bytes.iter().fold(0u8, |a, b| a.wrapping_add(*b)) != 0
    {
        return None;
    }
    Some(format!("{:x}", Sha256::digest(bytes)))
}

#[derive(Debug, PartialEq, Clone)]
struct Saved {
    panel: String,
    mode: String,
    color: Option<String>,
}

impl Saved {
    fn load(path: &Path) -> Option<Self> {
        let mut buf = Vec::new();
        File::open(path)
            .ok()?
            .take(513)
            .read_to_end(&mut buf)
            .ok()?;
        if buf.len() > 512 {
            return None;
        }
        let data: Value = serde_json::from_slice(&buf).ok()?;
        let panel = data["panel"].as_str()?;
        let mode = data["mode"].as_str()?;
        if panel.len() != 64 || !panel.bytes().all(|c| c.is_ascii_hexdigit()) || !name_ok(mode) {
            return None;
        }
        let color = match &data["color"] {
            Value::Null => None,
            c => Some(color_token(c.as_str()?)?),
        };
        Some(Self {
            panel: panel.into(),
            mode: mode.into(),
            color,
        })
    }

    fn store(&self, path: &Path) -> io::Result<()> {
        let temp = path.with_extension("new");
        let _ = fs::remove_file(&temp);
        let mut f = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(&temp)?;
        let data = json!({"panel":self.panel, "mode":self.mode, "color":self.color});
        f.write_all(data.to_string().as_bytes())?;
        f.sync_all()?;
        drop(f);
        fs::rename(&temp, path)
    }
}

pub(super) struct State {
    saved: Option<Saved>,
    // None until HPD goes high. Try once after the driver has settled.
    since: Option<u64>,
    done: bool,
    next_probe: u64,
}
impl State {
    pub(super) fn load(path: &Path) -> Self {
        Self {
            saved: Saved::load(path),
            since: None,
            done: false,
            next_probe: 0,
        }
    }

    pub(super) fn command(&mut self, hw: &impl Driver, path: &Path, body: &[u8]) -> (u32, Value) {
        let Ok(data) = serde_json::from_slice::<Value>(body) else {
            return problem(400, "invalid display request");
        };
        if data == json!({"forgetMode":true}) {
            if fs::remove_file(path).is_err_and(|e| e.kind() != io::ErrorKind::NotFound) {
                return problem(500, "could not clear HDMI preference");
            }
            self.saved = None;
            self.since = None;
            return (200, json!({"ok":true,"saved":false}));
        }
        let before = panel(hw);
        let (code, mut out) = if data == json!({"rememberCurrent":true}) {
            let caps = Modes::read(hw);
            if before.is_none()
                || caps.edid_error
                || !caps.available.contains(&caps.current)
                || hw.read("current") != caps.current
            {
                return problem(409, "cannot confirm current HDMI mode");
            }
            // Pin a mode selected in Android without renegotiating the link.
            (
                200,
                json!({"ok":true,"mode":caps.current,"appliedNow":true}),
            )
        } else {
            apply(hw, body)
        };
        if code != 200 {
            return (code, out);
        }
        // Never undo a manual operation when a pending restore timer fires.
        self.done = true;
        if out["appliedNow"] != true || out["colorAppliedNow"] == false {
            return (code, out);
        }
        out["saved"] = json!(false);
        if let Some(id) = before {
            let mode = out["mode"].as_str().unwrap_or_default();
            if name_ok(mode) && panel(hw).as_ref() == Some(&id) {
                let saved = Saved {
                    panel: id,
                    mode: mode.into(),
                    color: out["color"].as_str().and_then(color_token),
                };
                if self.saved.as_ref() == Some(&saved) || saved.store(path).is_ok() {
                    self.saved = Some(saved);
                    out["saved"] = json!(true);
                }
            }
        }
        (code, out)
    }

    pub(super) fn tick(&mut self, hw: &impl Driver, now: u64, hpd: i32) {
        let Some(saved) = self.saved.as_ref() else {
            return;
        };
        let connected = match hpd {
            1 => true,
            0 => false,
            _ => match hw.read("hpd_state").as_str() {
                "1" => true,
                "0" => false,
                _ => return,
            },
        };
        if !connected {
            self.since = None;
            self.done = false;
            self.next_probe = 0;
            return;
        }
        if self.done {
            return;
        }
        let elapsed = now.saturating_sub(*self.since.get_or_insert(now));
        if elapsed < 5000 || now < self.next_probe {
            return;
        }
        self.next_probe = now.saturating_add(2500);
        // Wait for late EDID/HDCP without continuously enforcing a preference
        // over native TV settings. Even a failed write is attempted only once.
        if elapsed >= 30000 {
            self.done = true;
        }
        if hw.read("ready") == "0" {
            return;
        }
        let Some(id) = panel(hw) else {
            return;
        };
        if id != saved.panel {
            self.done = true;
            return;
        }
        let caps = Modes::read(hw);
        if caps.connected != Some(true)
            || caps.edid_error
            || caps.current.is_empty()
            || !caps.available.contains(&saved.mode)
        {
            return;
        }
        let same = saved.mode == caps.current
            || Timing::parse(&saved.mode).is_some_and(|t| Some(t) == Timing::parse(&caps.current));
        let color = saved.color.as_ref().filter(|c| {
            color_token(&hw.read("attr")).as_ref() != Some(*c)
                && hw
                    .read("dc_cap")
                    .lines()
                    .filter_map(color_token)
                    .any(|s| s == c.as_str())
        });
        self.done = true;
        if (same && color.is_none()) || panel(hw).as_ref() != Some(&id) {
            return;
        }
        let request = json!({"mode":saved.mode,"color":color});
        let _ = apply(hw, request.to_string().as_bytes());
    }
}

pub(super) fn request(hw: &impl Driver, body: &[u8]) -> (u32, Value) {
    match SWITCH.try_lock() {
        Ok(mut state) => state.command(hw, Path::new(FILE), body),
        Err(_) => problem(409, "display busy"),
    }
}

pub(super) fn status(hw: &impl Driver) -> Value {
    let mut out = inspect(hw);
    if out["connected"] == true
        && out["edidError"] != true
        && let Some(id) = panel(hw)
    {
        out["canRememberMode"] = json!(true);
        if let Ok(state) = SWITCH.try_lock()
            && let Some(saved) = &state.saved
            && saved.panel == id
        {
            out["savedMode"] = json!(saved.mode);
            out["savedLabel"] = json!(super::label(&saved.mode));
        }
    }
    out
}

#[unsafe(no_mangle)]
pub extern "C" fn os_hdmi_poll(now_ms: u64, hpd: i32) {
    if let Ok(mut state) = SWITCH.try_lock() {
        state.tick(&super::Android, now_ms, hpd);
    }
}
