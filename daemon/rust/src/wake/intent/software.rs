//! The installed daemon, launcher, stock image and Android can all differ.
//! Never infer one version from another, even on a partially applied OTA.
use super::{Bytes, Output};
use std::sync::Mutex;
use std::time::{Duration, Instant};

const FIRMWARE: i32 = 0;
const LAUNCHER: i32 = 1;
const BASE: i32 = 2;
const ANDROID: i32 = 3;
const ALL: i32 = 4;

pub(super) fn question(s: &str) -> Option<i32> {
    if !s.contains("верси") && !s.contains("сборк") {
        return None;
    }
    let mut field = None;
    let mut version = false;
    let mut base = false;
    for word in s.split_whitespace() {
        let topic = match word {
            "версия" | "версию" | "версии" => {
                version = true;
                continue;
            }
            "базовой" | "заводской" | "стоковой" | "родной" | "исходной" =>
            {
                base = true;
                continue;
            }
            "прошивки"
            | "прошивка"
            | "openstation"
            | "опенстейшн"
            | "опенстейшен"
            | "опенстейшена"
            | "опенстейшна" => FIRMWARE,
            "лаунчера" | "лаунчер" | "оболочки" => LAUNCHER,
            "сборки" | "сборка" => BASE,
            "андроид" | "андроида" | "android" => ANDROID,
            "какая"
            | "какой"
            | "какую"
            | "номер"
            | "сейчас"
            | "текущая"
            | "текущую"
            | "у"
            | "тебя"
            | "нас"
            | "меня"
            | "твоя"
            | "твоей"
            | "станции"
            | "станцию"
            | "колонки"
            | "колонке"
            | "на"
            | "в"
            | "установлена"
            | "установленной"
            | "стоит"
            | "запущена"
            | "скажи"
            | "скажи,"
            | "назови"
            | "покажи" => continue,
            _ => return None,
        };
        if field.is_some_and(|prev| prev != topic) {
            return None;
        }
        field = Some(topic);
    }
    if !version && field != Some(BASE) {
        return None;
    }
    match (base, field.unwrap_or(FIRMWARE)) {
        (true, FIRMWARE | BASE) => Some(BASE),
        (true, _) => None,
        (false, value) => Some(value),
    }
}

fn valid(value: &str) -> bool {
    (1..=48).contains(&value.len())
        && value.as_bytes()[0].is_ascii_digit()
        && value
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'.' | b'-' | b'+' | b'_'))
}

#[derive(Default)]
struct Platform {
    build: String,
    release: String,
}

#[cfg(target_os = "android")]
fn platform() -> Platform {
    fn prop(key: &std::ffi::CStr) -> String {
        let mut buf = [0u8; 96];
        // SAFETY: this is a NUL-terminated property name and the buffer is at
        // least PROP_VALUE_MAX. Only immutable, public version fields are read.
        let len = unsafe { libc::__system_property_get(key.as_ptr(), buf.as_mut_ptr().cast()) };
        buf.get(..len as usize)
            .and_then(|b| std::str::from_utf8(b).ok())
            .filter(|s| valid(s))
            .unwrap_or_default()
            .to_owned()
    }
    Platform {
        build: prop(c"ro.build.version.incremental"),
        release: prop(c"ro.build.version.release"),
    }
}

#[cfg(not(target_os = "android"))]
fn platform() -> Platform {
    Platform::default()
}

#[derive(Default)]
struct Launcher {
    version: String,
    seen: Option<Instant>,
}

impl Launcher {
    fn note(&mut self, version: &str, now: Instant) {
        if valid(version) {
            if self.version != version {
                self.version.clear();
                self.version.push_str(version);
            }
            self.seen = Some(now);
        }
    }

    fn current(&self, now: Instant) -> &str {
        match self.seen {
            Some(t) if now.saturating_duration_since(t) < Duration::from_secs(10) => &self.version,
            _ => "",
        }
    }
}

static APK: Mutex<Launcher> = Mutex::new(Launcher {
    version: String::new(),
    seen: None,
});

/// # Safety
/// The version buffer from the local mix heartbeat must be readable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_note_launcher(version: Bytes) {
    // SAFETY: the decoder owns the heartbeat until the call returns.
    if let Ok(version) = std::str::from_utf8(unsafe { version.read() }) {
        APK.lock()
            .unwrap_or_else(|e| e.into_inner())
            .note(version, Instant::now());
    }
}

fn write(out: &mut Output<'_>, field: i32, fw: &str, launcher: &str, os: &Platform) {
    for (id, name, value) in [
        (FIRMWARE, "Прошивка OpenStation", fw),
        (LAUNCHER, "Лаунчер", launcher),
        (BASE, "Базовая сборка", os.build.as_str()),
        (ANDROID, "Android", os.release.as_str()),
    ] {
        if (field == ALL || field == id) && valid(value) {
            if out.required > 0 {
                out.push(b" ");
            }
            out.push(name.as_bytes());
            out.push(b" ");
            out.push(value.as_bytes());
            out.push(b".");
        }
    }
    if out.required == 0 {
        out.push("Не удалось определить установленную версию.".as_bytes());
    }
}

/// # Safety
/// Caller lends immutable firmware bytes and a separate writable buffer of
/// capacity bytes. The function returns the full number of bytes required.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_software_version(
    firmware: Bytes,
    field: i32,
    out: *mut u8,
    capacity: usize,
) -> usize {
    static OS: std::sync::OnceLock<Platform> = std::sync::OnceLock::new();
    // SAFETY: borrowed, disjoint buffers as documented above.
    let (src, mut dst) = unsafe { (firmware.read(), Output::new(out, capacity)) };
    let fw = std::str::from_utf8(src).unwrap_or_default();
    let os = OS.get_or_init(platform);
    let apk = APK.lock().unwrap_or_else(|e| e.into_inner());
    write(&mut dst, field, fw, apk.current(Instant::now()), os);
    dst.required
}

#[cfg(test)]
mod tests {
    use super::super::{Kind, local};
    use super::*;

    #[test]
    fn spoken_queries_pick_the_requested_version() {
        for (q, field) in [
            ("алиса, какая версия прошивки сейчас установлена?", FIRMWARE),
            ("скажи, какая у тебя версия", FIRMWARE),
            ("назови версию openstation", FIRMWARE),
            ("версия прошивки", FIRMWARE),
            ("какая версия лаунчера?", LAUNCHER),
            ("номер сборки", BASE),
            ("какая версия стоковой прошивки", BASE),
            ("какая версия андроида на станции?", ANDROID),
        ] {
            let r = local::parse(q, "алиса");
            assert_eq!((r.kind, r.value), (Kind::Software, field), "{q}");
        }
        for q in [
            "версия песни",
            "какая последняя версия прошивки",
            "не называй версию",
            "версия прошивки и выключи свет",
            "какая версия андроида лаунчера",
            "какие версии поддерживает станция",
        ] {
            assert_eq!(question(q), None, "{q}");
        }
    }

    #[test]
    fn unequal_versions_and_disconnected_apk() {
        let t = Instant::now();
        let mut apk = Launcher::default();
        apk.note("2.0.49", t);
        apk.note("9\nother", t + Duration::from_secs(8));
        let os = Platform {
            build: "5000000921".into(),
            release: "9".into(),
        };
        let render = |field, secs| {
            let mut buf = [0u8; 512];
            // SAFETY: exclusive writable buffer, valid for the call to write.
            let mut dst = unsafe { Output::new(buf.as_mut_ptr(), buf.len()) };
            write(
                &mut dst,
                field,
                "2.0.50",
                apk.current(t + Duration::from_secs(secs)),
                &os,
            );
            String::from_utf8(buf[..dst.required].to_vec()).unwrap()
        };
        assert_eq!(
            render(ALL, 9),
            "Прошивка OpenStation 2.0.50. Лаунчер 2.0.49. Базовая сборка 5000000921. Android 9."
        );
        assert_eq!(render(FIRMWARE, 10), "Прошивка OpenStation 2.0.50.");
        assert!(!render(ALL, 10).contains("Лаунчер"));
        assert!(render(LAUNCHER, 10).starts_with("Не удалось"));
    }
}
