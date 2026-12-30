//! Android TV overscan. No HDMI mode changes. Keep the exact original rect,
//! including asymmetric adjustments made outside OpenStation. The process
//! may disappear between the write and the user's confirmation.
use std::fs;
use std::io::{Read, Write};
use std::path::Path;
use std::process::Command;
use std::sync::{Condvar, Mutex};
use std::thread;
use std::time::{Duration, Instant};

const JOURNAL: &str = "/data/local/openstation/.display-trial";
const LIFETIME: Duration = Duration::from_secs(20);
const RETRY_DELAY: Duration = Duration::from_secs(3);
const UNAVAILABLE: u32 = 1;
const INVALID: u32 = 2;
const BUSY: u32 = 3;
const EXPIRED: u32 = 4;
const CHANGED: u32 = 5;
const FAILED: u32 = 6;
const RECOVERING: u32 = 7;

#[derive(Clone, Copy, PartialEq, Debug)]
struct Screen {
    width: i32,
    height: i32,
    margins: [i32; 4],
}

impl Screen {
    fn valid(self) -> bool {
        (320..=16384).contains(&self.width)
            && (240..=16384).contains(&self.height)
            && self
                .margins
                .into_iter()
                .zip([self.width, self.height, self.width, self.height])
                .all(|(m, side)| m >= -side / 5 && m <= side / 5)
    }

    fn from_dump(text: &str) -> Option<Self> {
        let mut primary = false;
        let mut dims = None;
        let mut insets = None;
        for line in text.lines().map(str::trim) {
            if let Some(id) = line.strip_prefix("Display: mDisplayId=") {
                if primary {
                    break;
                }
                primary = id.split_ascii_whitespace().next() == Some("0");
            } else if primary && line.starts_with("init=") {
                let current = line
                    .split_ascii_whitespace()
                    .find_map(|s| s.strip_prefix("cur="))?;
                let (w, h) = current.split_once('x')?;
                dims = Some((w.parse().ok()?, h.parse().ok()?));
            } else if primary {
                if let Some(v) = line.strip_prefix("mDisplayInfoOverscan=") {
                    let (a, b) = v.strip_prefix('[')?.strip_suffix(']')?.split_once("][")?;
                    let (l, t) = a.split_once(',')?;
                    let (r, b) = b.split_once(',')?;
                    insets = Some([
                        l.parse().ok()?,
                        t.parse().ok()?,
                        r.parse().ok()?,
                        b.parse().ok()?,
                    ]);
                }
            }
        }
        let (width, height) = dims?;
        let result = Screen {
            width,
            height,
            margins: insets?,
        };
        result.valid().then_some(result)
    }

    fn adjusted(mut self, permille: i32) -> Option<Self> {
        if !(0..=60).contains(&permille) || permille % 5 != 0 || !self.valid() {
            return None;
        }
        let x = (self.width * permille + 500) / 1000;
        let y = (self.height * permille + 500) / 1000;
        self.margins = [x, y, x, y];
        Some(self)
    }

    fn setting(self) -> i32 {
        (0..=60)
            .step_by(5)
            .find(|&p| self.adjusted(p) == Some(self))
            .unwrap_or(-1)
    }
}

#[derive(Clone, Copy, PartialEq, Debug)]
struct Change {
    original: Screen,
    permille: i32,
}
impl Change {
    fn encode(self) -> String {
        let Screen {
            width,
            height,
            margins: [l, t, r, b],
        } = self.original;
        format!("v1 {width} {height} {l} {t} {r} {b} {}\n", self.permille)
    }
    fn decode(text: &str) -> Option<Self> {
        let mut words = text.split_ascii_whitespace();
        if words.next()? != "v1" {
            return None;
        }
        let mut number = || words.next()?.parse::<i32>().ok();
        let original = Screen {
            width: number()?,
            height: number()?,
            margins: [number()?, number()?, number()?, number()?],
        };
        let permille = number()?;
        original.adjusted(permille)?;
        if words.next().is_some() {
            return None;
        }
        Some(Self { original, permille })
    }
}

#[repr(C)]
#[derive(Default, Debug)]
pub struct DisplayReply {
    ticket: u64,
    status: u32,
    permille: i32,
    width: i32,
    height: i32,
    seconds: u32,
}

impl DisplayReply {
    fn error(status: u32) -> Self {
        Self {
            status,
            ..Self::default()
        }
    }
    fn snapshot(s: Screen) -> Self {
        Self {
            width: s.width,
            height: s.height,
            permille: s.setting(),
            ..Self::default()
        }
    }
}

trait Backend {
    fn read(&self) -> Option<Screen>;
    fn write(&self, screen: Screen) -> bool;
    fn pending(&self) -> Result<Option<Change>, ()>;
    fn record(&self, change: Change) -> bool;
    fn clear(&self) -> bool;
}

struct Android<'a>(&'a Path);
impl Backend for Android<'_> {
    fn read(&self) -> Option<Screen> {
        let out = Command::new("/system/bin/timeout")
            .args(["4", "/system/bin/dumpsys", "window", "displays"])
            .output()
            .ok()?;
        if !out.status.success() {
            return None;
        }
        Screen::from_dump(std::str::from_utf8(&out.stdout).ok()?)
    }

    fn write(&self, screen: Screen) -> bool {
        if !screen.valid() {
            return false;
        }
        let [l, t, r, b] = screen.margins;
        let value = if screen.margins == [0; 4] {
            String::from("reset")
        } else {
            format!("{l},{t},{r},{b}")
        };
        // Android occasionally returns exit code 0 even for a rejected mode.
        Command::new("/system/bin/timeout")
            .args(["4", "/system/bin/wm", "overscan", &value])
            .output()
            .is_ok_and(|out| out.status.success())
            && self.read() == Some(screen)
    }

    fn pending(&self) -> Result<Option<Change>, ()> {
        let path = self.0;
        match fs::symlink_metadata(path) {
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
            Ok(meta) if meta.is_file() && meta.len() <= 150 => {
                let contents = fs::read_to_string(path).map_err(|_| ())?;
                Change::decode(&contents).map(Some).ok_or(())
            }
            _ => Err(()),
        }
    }

    fn record(&self, change: Change) -> bool {
        let temp = self.0.with_extension("new");
        let store = || -> std::io::Result<()> {
            let _ = fs::remove_file(&temp);
            let mut file = fs::OpenOptions::new()
                .create_new(true)
                .write(true)
                .open(&temp)?;
            file.write_all(change.encode().as_bytes())?;
            file.sync_all()?;
            fs::rename(&temp, self.0)?;
            Ok(())
        };
        store().is_ok()
    }
    fn clear(&self) -> bool {
        fs::remove_file(self.0).is_ok()
    }
}

#[derive(Clone, Copy)]
struct Trial {
    ticket: u64,
    deadline: Instant,
    change: Change,
}

#[derive(Default)]
struct Controller {
    live: Option<Trial>,
}

impl Controller {
    // Refuse to overwrite a setting made by a different utility while the
    // confirmation was on screen. Never apply old pixels to another mode.
    fn finish(&mut self, device: &impl Backend, change: Change, keep: bool) -> DisplayReply {
        let Some(current) = device.read() else {
            return DisplayReply::error(RECOVERING);
        };
        let expected = change.original.adjusted(change.permille);
        let matching = Some(current) == expected;
        if !keep && matching && current != change.original && !device.write(change.original) {
            return DisplayReply::error(RECOVERING);
        }
        if !device.clear() {
            return DisplayReply::error(RECOVERING);
        }
        self.live = None;
        if !matching && (keep || current != change.original) {
            return DisplayReply::error(CHANGED);
        }
        DisplayReply::snapshot(if keep { current } else { change.original })
    }
    fn recover(&mut self, device: &impl Backend) -> DisplayReply {
        match device.pending() {
            Ok(Some(change)) => self.finish(device, change, false),
            Ok(None) => DisplayReply::default(),
            Err(()) => DisplayReply::error(FAILED),
        }
    }
    fn dispatch(
        &mut self,
        device: &impl Backend,
        op: u32,
        value: i32,
        ticket: u64,
        now: Instant,
    ) -> DisplayReply {
        if let Some(active) = self.live {
            if now >= active.deadline {
                let result = self.finish(device, active.change, false);
                if result.status == RECOVERING {
                    return result;
                }
                if op == 2 || op == 3 {
                    return DisplayReply::error(EXPIRED);
                }
            } else if op == 2 || op == 3 {
                if ticket == 0 || active.ticket != ticket {
                    return DisplayReply::error(EXPIRED);
                }
                return self.finish(device, active.change, op == 2);
            } else {
                return DisplayReply::error(BUSY);
            }
        }
        if op == 2 || op == 3 {
            return DisplayReply::error(EXPIRED);
        }
        if op > 3 {
            return DisplayReply::error(INVALID);
        }
        let pending = self.recover(device);
        if pending.status != 0 {
            return pending;
        }
        let Some(current) = device.read() else {
            return DisplayReply::error(UNAVAILABLE);
        };
        if op == 0 {
            return DisplayReply::snapshot(current);
        }
        let Some(target) = current.adjusted(value) else {
            return DisplayReply::error(INVALID);
        };
        if ticket == 0 {
            return DisplayReply::error(FAILED);
        }
        if target == current {
            return DisplayReply::snapshot(current);
        }
        let change = Change {
            original: current,
            permille: value,
        };
        if !device.record(change) {
            return DisplayReply::error(FAILED);
        }
        if !device.write(target) {
            let reset = self.finish(device, change, false);
            if reset.status == RECOVERING {
                return reset;
            }
            return DisplayReply::error(FAILED);
        }
        self.live = Some(Trial {
            ticket,
            deadline: Instant::now() + LIFETIME,
            change,
        });
        DisplayReply {
            ticket,
            seconds: LIFETIME.as_secs() as u32,
            ..DisplayReply::snapshot(target)
        }
    }
}

static STATE: Mutex<Controller> = Mutex::new(Controller { live: None });
static WAKE: Condvar = Condvar::new();
fn platform() -> Android<'static> {
    Android(Path::new(JOURNAL))
}

fn watch(ticket: u64) {
    for _ in 0..12 {
        let Ok(mut state) = STATE.lock() else {
            return;
        };
        let result = if ticket == 0 {
            if state.live.is_some() {
                return;
            }
            state.recover(&platform())
        } else {
            loop {
                let Some(trial) = state.live else {
                    return;
                };
                if trial.ticket != ticket {
                    return;
                }
                let wait = trial.deadline.saturating_duration_since(Instant::now());
                if wait.is_zero() {
                    break state.finish(&platform(), trial.change, false);
                }
                let Ok((guard, _)) = WAKE.wait_timeout(state, wait) else {
                    return;
                };
                state = guard;
            }
        };
        if result.status != RECOVERING {
            return;
        }
        drop(state);
        thread::sleep(RETRY_DELAY);
    }
}
fn start_timer(ticket: u64) -> bool {
    thread::Builder::new()
        .name("os-display".into())
        .spawn(move || watch(ticket))
        .is_ok()
}
fn new_ticket() -> u64 {
    let mut bytes = [0u8; 8];
    if fs::File::open("/dev/urandom")
        .and_then(|mut f| f.read_exact(&mut bytes))
        .is_err()
    {
        return 0;
    }
    // Stay exactly representable in JSON numbers, including JS clients.
    u64::from_ne_bytes(bytes) & ((1u64 << 52) - 1)
}

/// Only startup checks the file. No timer or Android service call while idle.
#[unsafe(no_mangle)]
pub extern "C" fn os_display_recover() {
    if Path::new(JOURNAL).exists() {
        start_timer(0);
    }
}

/// op 0 = inspect, 1 = preview, 2 = keep, 3 = undo.
#[unsafe(no_mangle)]
pub extern "C" fn os_display_request(op: u32, permille: i32, ticket: u64) -> DisplayReply {
    let Ok(mut state) = STATE.lock() else {
        return DisplayReply::error(FAILED);
    };
    let id = if op == 1 { new_ticket() } else { ticket };
    let result = state.dispatch(&platform(), op, permille, id, Instant::now());
    if result.ticket != 0 && !start_timer(result.ticket) {
        if let Some(trial) = state.live {
            state.finish(&platform(), trial.change, false);
        }
        return DisplayReply::error(FAILED);
    }
    if result.status == RECOVERING && state.live.is_none() {
        start_timer(0);
    }
    WAKE.notify_all();
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    const TV: Screen = Screen {
        width: 1920,
        height: 1080,
        margins: [11, 17, 29, 25],
    };

    #[derive(Default)]
    struct Mock {
        screen: Cell<Option<Screen>>,
        journal: Cell<Option<Change>>,
        read_only: Cell<bool>,
        error_after_write: Cell<bool>,
        writes: Cell<usize>,
    }
    impl Backend for Mock {
        fn read(&self) -> Option<Screen> {
            self.screen.get()
        }
        fn write(&self, v: Screen) -> bool {
            self.writes.set(self.writes.get() + 1);
            self.screen.set(Some(v));
            !self.error_after_write.replace(false)
        }
        fn pending(&self) -> Result<Option<Change>, ()> {
            Ok(self.journal.get())
        }
        fn record(&self, c: Change) -> bool {
            if self.read_only.get() {
                return false;
            }
            self.journal.set(Some(c));
            true
        }
        fn clear(&self) -> bool {
            self.journal.set(None);
            true
        }
    }
    fn tv() -> Mock {
        let d = Mock::default();
        d.screen.set(Some(TV));
        d
    }
    #[test]
    fn only_primary_valid_window_info() {
        let dump = "Display: mDisplayId=9\n init=420x360 cur=420x360\n mDisplayInfoOverscan=[0,0][0,0]\n Display: mDisplayId=0\n    init=1920x1080 320dpi cur=1920x1080 app=1840x960\n mDisplayInfoOverscan=[11,17][29,25]\n Display: mDisplayId=3\n mDisplayInfoOverscan=[44,44][44,44]";
        assert_eq!(Screen::from_dump(dump), Some(TV));
        assert_eq!(
            Screen::from_dump(&dump.replace("mDisplayId=0", "mDisplayId=1")),
            None
        );
        assert_eq!(Screen::from_dump(&dump.replace("cur=1920", "cur=0")), None);
        assert_eq!(
            Screen::from_dump(&dump.replace("cur=1920", "cur=99999999999")),
            None
        );
        assert_eq!(
            Screen::from_dump(&dump.replace("[11,17]", "[-2000,11]")),
            None
        );
        assert_eq!(
            Screen::from_dump(&dump.replace("mDisplayInfoOverscan", "mOverscan")),
            None
        );
        assert_eq!(Screen::from_dump("Can't find service: window"), None);
    }
    #[test]
    fn resolution_roundtrip_includes_small_screens() {
        for (width, height) in [
            (640, 480),
            (720, 576),
            (1280, 720),
            (1366, 768),
            (1920, 1080),
            (3840, 2160),
            (7680, 4320),
        ] {
            let original = Screen {
                width,
                height,
                ..TV
            };
            for permille in 0..=60 {
                let target = original.adjusted(permille);
                assert_eq!(target.is_some(), permille % 5 == 0);
                if let Some(t) = target {
                    assert_eq!(t.setting(), permille);
                    let c = Change { original, permille };
                    assert_eq!(Change::decode(&c.encode()), Some(c));
                }
            }
        }
        assert_eq!(TV.adjusted(30).unwrap().margins, [58, 32, 58, 32]);
        assert_eq!(TV.setting(), -1);
        for bad in [
            "",
            "v2 1920 1080 0 0 0 0 10",
            "v1 1 1 0 0 0 0 10",
            "v1 1920 1080 0 0 0 0 999",
            "v1 1920 1080 0 0 0 0 10 extra",
            "v1 1920 1080 -2147483648 0 0 0 30",
        ] {
            assert!(Change::decode(bad).is_none());
        }
    }
    #[test]
    fn old_or_expired_ticket_never_commits() {
        let (d, mut c) = (tv(), Controller::default());
        let now = Instant::now();
        for v in [-10, 1, 65, 1000, i32::MAX] {
            assert_eq!(c.dispatch(&d, 1, v, 8, now).status, INVALID);
        }
        assert_eq!(d.writes.get(), 0);
        let preview = c.dispatch(&d, 1, 30, 8, now);
        assert_eq!(
            (preview.status, preview.seconds, preview.ticket),
            (0, 20, 8)
        );
        assert_eq!(c.dispatch(&d, 1, 20, 9, now).status, BUSY);
        assert_eq!(c.dispatch(&d, 2, 0, 9, now).status, EXPIRED);
        assert_eq!(d.screen.get(), TV.adjusted(30));
        let late = c.live.unwrap().deadline;
        assert_eq!(c.dispatch(&d, 2, 0, 8, late).status, EXPIRED);
        assert_eq!(d.screen.get(), Some(TV));
        assert!(d.journal.get().is_none());
        assert_eq!(d.writes.get(), 2);
    }
    #[test]
    fn rollback_after_restart_and_interrupted_write() {
        let (d, mut c) = (tv(), Controller::default());
        let now = Instant::now();
        d.read_only.set(true);
        assert_eq!(c.dispatch(&d, 1, 15, 7, now).status, FAILED);
        assert_eq!(d.writes.get(), 0);
        d.read_only.set(false);
        d.error_after_write.set(true);
        assert_eq!(c.dispatch(&d, 1, 15, 7, now).status, FAILED);
        assert_eq!(d.screen.get(), Some(TV));
        assert!(d.journal.get().is_none());
        assert_eq!(c.dispatch(&d, 1, 60, 8, now).status, 0);
        let mut reboot = Controller::default();
        d.screen.set(None);
        assert_eq!(reboot.recover(&d).status, RECOVERING);
        assert!(d.journal.get().is_some());
        d.screen.set(TV.adjusted(60));
        assert_eq!(reboot.recover(&d).status, 0);
        assert_eq!(d.screen.get(), Some(TV));
        assert!(d.journal.get().is_none());
    }
    #[test]
    fn cancel_restores_asymmetry_and_keep_commits_without_rewrite() {
        let (d, mut c) = (tv(), Controller::default());
        let now = Instant::now();
        assert_eq!(c.dispatch(&d, 1, 20, 11, now).ticket, 11);
        assert_eq!(c.dispatch(&d, 3, 0, 11, now).status, 0);
        assert_eq!(d.screen.get(), Some(TV));
        assert_eq!(c.dispatch(&d, 1, 30, 12, now).ticket, 12);
        assert_eq!(c.dispatch(&d, 2, 0, 12, now).permille, 30);
        assert_eq!(c.dispatch(&d, 1, 30, 13, now).ticket, 0);
        assert_eq!(d.writes.get(), 3);
        assert!(d.journal.get().is_none());
        assert_eq!(c.dispatch(&d, 1, 0, 14, now).ticket, 14);
        assert_eq!(d.screen.get(), TV.adjusted(0));
        d.screen.set(TV.adjusted(15));
        assert_eq!(c.dispatch(&d, 3, 0, 14, now).status, CHANGED);
        assert_eq!(d.screen.get(), TV.adjusted(15));
        assert!(d.journal.get().is_none());
    }
}
