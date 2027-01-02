//! Scan results are byte strings, not necessarily UTF-8. The network module
//! decodes SSIDs and merges observations across bands.

/// Older Max boot images disable power saving once after Android starts.
/// Restore it once for the verified radio, leaving subsequent changes
/// (e.g. Android high-performance Wi-Fi locks) to the system.
fn intel_radio(driver: &std::path::Path) -> bool {
    driver.file_name().is_some_and(|name| name == "iwlwifi")
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wifi_power_save_supported(max_station: bool) -> bool {
    max_station
        && std::fs::read_link("/sys/class/net/wlan0/device/driver")
            .is_ok_and(|driver| intel_radio(&driver))
}

#[unsafe(no_mangle)]
pub extern "C" fn os_wifi_restore_pending(force_off: bool, synced: bool, restored: bool) -> bool {
    synced && !force_off && !restored
}

#[test]
fn restore_is_scoped_to_the_verified_driver_and_respects_overrides() {
    assert!(intel_radio("../../bus/pci/drivers/iwlwifi".as_ref()));
    assert!(!intel_radio("otheriwlwifi".as_ref()));
    assert!(!intel_radio("".as_ref()));
    assert!(!os_wifi_power_save_supported(false));
    assert!(!os_wifi_restore_pending(false, false, false));
    assert!(os_wifi_restore_pending(false, true, false));
    assert!(!os_wifi_restore_pending(false, true, true));
    assert!(!os_wifi_restore_pending(true, true, false));
}

#[derive(Clone, Copy, PartialEq, Debug)]
#[repr(u32)]
pub enum Security {
    Open,
    Wep,
    Wpa,
    Wpa2,
    Wpa3,
    Mixed,
    Eap,
}

#[derive(Default)]
struct Caps {
    eap: bool,
    sae: bool,
    psk: bool,
    rsn: bool,
    wpa: bool,
    wep: bool,
}

impl Caps {
    fn add(&mut self, text: &[u8]) {
        let has = |s: &[u8]| text.windows(s.len()).any(|w| w.eq_ignore_ascii_case(s));
        self.eap |= has(b"EAP") || has(b"802.1X");
        self.sae |= has(b"SAE") || has(b"WPA3");
        self.psk |= has(b"PSK");
        self.rsn |= has(b"WPA2") || has(b"RSN");
        self.wpa |= has(b"WPA");
        self.wep |= has(b"WEP");
    }

    fn security(&self) -> Security {
        if self.eap {
            Security::Eap
        } else if self.sae && self.psk {
            Security::Mixed
        } else if self.sae {
            Security::Wpa3
        } else if self.rsn {
            Security::Wpa2
        } else if self.wpa {
            Security::Wpa
        } else if self.wep {
            Security::Wep
        } else {
            Security::Open
        }
    }
}

pub struct Row<'a> {
    pub consumed: usize,
    pub ssid: &'a [u8],
    pub frequency: i32,
    pub rssi: i32,
    pub security: Security,
}

fn contains(bytes: &[u8], needle: &[u8]) -> bool {
    bytes.windows(needle.len()).any(|w| w == needle)
}

fn space(b: u8) -> bool {
    b == b' ' || (9..=13).contains(&b)
}

fn trim(mut s: &[u8]) -> &[u8] {
    while s.first().is_some_and(|&b| space(b)) {
        s = &s[1..];
    }
    while s.last().is_some_and(|&b| space(b)) {
        s = &s[..s.len() - 1];
    }
    s
}

// Numeric prefixes as printed by wpa_cli and iw. iw emits hundredths of
// dBm; round halves away from zero without floating point or libc locales.
fn number(s: &[u8], round: bool) -> i32 {
    let (neg, digits) = match trim(s) {
        [b'-', tail @ ..] => (true, tail),
        [b'+', tail @ ..] => (false, tail),
        other => (false, other),
    };
    let mut result = 0i32;
    for (i, &d) in digits.iter().enumerate() {
        if d.is_ascii_digit() {
            result = result
                .saturating_mul(10)
                .saturating_add(i32::from(d - b'0'));
        } else {
            if round && d == b'.' && matches!(digits.get(i + 1), Some(b'5'..=b'9')) {
                result = result.saturating_add(1);
            }
            break;
        }
    }
    if neg { -result } else { result }
}

fn field<'a>(tail: &mut &'a [u8]) -> &'a [u8] {
    let s = trim(tail);
    let n = s.iter().position(|&b| space(b)).unwrap_or(s.len());
    *tail = &s[n..];
    &s[..n]
}

fn bssid(line: &[u8]) -> bool {
    line.len() >= 17 && line[2] == b':' && line[5] == b':'
}

fn table_row(line: &[u8], android: bool, consumed: usize) -> Option<Row<'_>> {
    let (freq, signal, flags, ssid) = if android {
        let mut tail = line;
        field(&mut tail); // BSSID
        let frequency = field(&mut tail);
        let signal = field(&mut tail);
        let caps = field(&mut tail);
        let remaining = trim(tail);
        let first = field(&mut tail);
        // Some Android builds omit the age column. A lone numeric SSID is valid.
        let has_age = !tail.is_empty()
            && first
                .iter()
                .all(|&b| b.is_ascii_digit() || matches!(b, b'.' | b'-'));
        (
            frequency,
            signal,
            caps,
            if has_age { trim(tail) } else { remaining },
        )
    } else {
        let mut fields = line.splitn(5, |&b| b == b'\t');
        fields.next()?;
        (
            fields.next()?,
            fields.next()?,
            fields.next()?,
            fields.next()?,
        )
    };
    let frequency = number(freq, false);
    let rssi = number(signal, false);
    if ssid.is_empty()
        || (android && (!(2000..=7000).contains(&frequency) || !(-120..=0).contains(&rssi)))
    {
        return None;
    }
    let mut caps = Caps::default();
    caps.add(flags);
    Some(Row {
        consumed,
        ssid,
        frequency,
        rssi,
        security: caps.security(),
    })
}

fn iw(bytes: &[u8]) -> Option<Row<'_>> {
    let mut inside = false;
    let mut ssid = &bytes[..0];
    let mut frequency = 2412;
    let mut rssi = -85;
    let mut caps = Caps::default();
    let mut consumed = 0;
    for line in bytes.split_inclusive(|&b| b == b'\n') {
        if line.starts_with(b"BSS ") {
            if !ssid.is_empty() {
                break;
            }
            inside = true;
            frequency = 2412;
            rssi = -85;
            caps = Caps::default();
        } else if inside {
            let t = trim(line);
            if let Some(s) = t.strip_prefix(b"SSID:") {
                ssid = trim(s);
            } else if let Some(s) = t.strip_prefix(b"freq:") {
                frequency = number(s, false);
            } else if let Some(s) = t.strip_prefix(b"signal:") {
                rssi = number(s, true);
            } else if t.starts_with(b"capability:") && contains(t, b"Privacy") {
                caps.wep = true;
            } else if t.starts_with(b"RSN:") {
                caps.rsn = true;
            } else if t.starts_with(b"WPA:") {
                caps.wpa = true;
            } else if contains(t, b"Authentication suites:") {
                caps.add(t);
            }
        }
        consumed += line.len();
    }
    (!ssid.is_empty()).then_some(Row {
        consumed,
        ssid,
        frequency,
        rssi,
        security: caps.security(),
    })
}

pub fn next(bytes: &[u8], format: u32, mut in_table: bool) -> Option<Row<'_>> {
    let android = match format {
        0 => false,
        1 => return iw(bytes),
        2 => true,
        _ => return None,
    };
    let mut consumed = 0;
    for raw in bytes.split_inclusive(|&b| b == b'\n') {
        consumed += raw.len();
        let line = raw.strip_suffix(b"\n").unwrap_or(raw);
        let mut line = line.strip_suffix(b"\r").unwrap_or(line);
        if android {
            if contains(line, b"Latest scan results:") {
                in_table = true;
                continue;
            }
            if !in_table {
                continue;
            }
            line = trim(line);
            if line.starts_with(b"BSSID") {
                continue;
            }
            if !bssid(line) {
                if !line.contains(&b':') || line.ends_with(b":") {
                    in_table = false;
                }
                continue;
            }
        } else if !bssid(line) {
            continue;
        }
        if let Some(row) = table_row(line, android, consumed) {
            return Some(row);
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn bytes_and_tabs() {
        let data = b"00:00:00:00:00:00\t2437\t-64\t[RSN][SAE][PSK]\t\xffA\tB\r\n";
        let row = next(data, 0, false).unwrap();
        assert_eq!(row.ssid, b"\xffA\tB");
        assert_eq!(row.security, Security::Mixed);
        assert_eq!(row.consumed, data.len());
    }
    #[test]
    fn iw_boundary() {
        let data = b"BSS one\nsignal: -52.50 dBm\nSSID: first\nBSS two\nSSID: second";
        let row = next(data, 1, false).unwrap();
        assert_eq!(row.rssi, -53);
        let second = next(&data[row.consumed..], 1, true).unwrap();
        assert_eq!((second.ssid, second.rssi), (&b"second"[..], -85));
    }
    #[test]
    fn tables() {
        let data = b"Latest scan results:\n00:00:00:00:00:00 5200 -40 [WPA2] 2.0 123\n\n00:00:00:00:00:01 2437 -60 [ESS] ignored";
        let row = next(data, 2, false).unwrap();
        assert_eq!(row.ssid, b"123");
        assert!(next(&data[row.consumed..], 2, true).is_none());
    }
    #[test]
    fn arbitrary_prefixes_are_bounded() {
        let data = b"\xff\nLatest scan results:\n00:00:00:00:00:00 2437 -120 [ESS] x\nBSS test\nSSID: abc\n00:00:00:00:00:00\t2412\t-42\t[WEP]\tXYZ\n";
        for format in 0..=3 {
            for n in 0..=data.len() {
                let mut tail = &data[..n];
                while let Some(row) = next(tail, format, tail.len() != n) {
                    assert!(row.consumed > 0 && row.consumed <= tail.len());
                    let start = row.ssid.as_ptr() as usize - tail.as_ptr() as usize;
                    assert!(start + row.ssid.len() <= row.consumed);
                    tail = &tail[row.consumed..];
                }
            }
        }
    }
}
