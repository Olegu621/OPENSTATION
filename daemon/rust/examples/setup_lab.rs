//! Local first-run fixture. Run with cargo run --example setup_lab -- 38085 --fail-once.
//! Binds loopback only, never contacts an AP, a speaker, an account or a release server.
//! A separate child process starts for each simulated boot. Only the production
//! checkpoint and fixture hardware flags survive. No user request body is logged.
#[path = "../src/setup/mod.rs"]
mod setup;

use serde_json::{Value, json};
use std::ffi::{CStr, CString, c_char, c_void};
use std::io::{self, Read, Write};
use std::net::{Ipv4Addr, TcpListener, TcpStream};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Duration, Instant};

type Apply =
    unsafe extern "C" fn(*mut c_void, u32, *const c_char, *const c_char, *const c_char) -> bool;
unsafe extern "C" {
    fn os_setup_due(now: u64) -> bool;
    fn os_setup_call(
        path: *const c_char,
        facts: *const c_char,
        action: *const u8,
        len: usize,
        now: u64,
        ctx: *mut c_void,
        apply: Option<Apply>,
        code: *mut u32,
    ) -> *mut c_char;
    fn os_setup_release(p: *mut c_char);
}

struct Lab {
    folder: CString,
    f: Value,
    view: Value,
    retries: u32,
    checks: u32,
    latest: bool,
    interrupt: bool,
    installing: Option<u64>,
    started: Instant,
    reboot: bool,
    stop: bool,
    auth: u8,
    paired_at: Option<u64>,
}
impl Lab {
    fn new(port: u16, root: &Path, second: bool, args: &[String]) -> Self {
        let has = |s: &str| args.iter().any(|a| a == s);
        let mut f = json!({
            "hasRemote":true,"ip":"","port":port,"connected":has("--paired"),
            "age":1,"tvInput":true,"panelAccess":!has("--mobile"), "completed":has("--done"),
            "ota":{"installedVersion":"2.0.47","installedBuildTime":"a",
                   "releaseTrack":"stable","installedTrack":"stable","state":"idle"}
        });
        if second || has("--online") {
            f["ip"] = json!("192.168.10.31");
        }
        if second {
            f["confirmed"] = json!(true);
            f["ota"]["installedVersion"] = json!("2.0.48");
            f["ota"]["installedBuildTime"] = json!("b");
        }
        Self {
            folder: CString::new(root.to_str().unwrap()).unwrap(),
            f,
            view: Value::Null,
            retries: if has("--fail-once") && !second { 1 } else { 0 },
            checks: 0,
            latest: has("--latest") || second,
            interrupt: has("--interrupt") && !second,
            installing: None,
            started: Instant::now(),
            reboot: false,
            stop: false,
            auth: 0,
            paired_at: None,
        }
    }
    fn now(&self) -> u64 {
        self.started.elapsed().as_millis() as u64
    }
    fn update(&mut self, now: u64) {
        if self.paired_at.is_some_and(|t| t <= now) {
            self.f["connected"] = json!(true);
            self.paired_at = None;
        }
        if let Some(t) = self.installing {
            let age = now.saturating_sub(t);
            let ota = &mut self.f["ota"];
            ota["state"] = json!(match age {
                0..=3499 => "downloading",
                3500..=4499 => "verifying",
                4500..=5699 => "installing",
                _ => "restarting",
            });
            ota["progressPct"] = json!((age / 55).min(100));
            if age >= 7000 && self.interrupt {
                self.installing = None;
                ota["awaitingBoot"] = json!(true);
                ota["canResumeBoot"] = json!(true);
                ota["state"] = json!("error");
                ota["busy"] = json!(false);
            } else if age >= 7000 {
                self.reboot = true;
            }
        }
    }
    fn poll(&mut self) {
        let now = self.now();
        self.update(now);
        // SAFETY: pure atomic load.
        if unsafe { os_setup_due(now) } {
            self.call(now, true, &[]);
        }
    }
    fn call(&mut self, now: u64, tick: bool, body: &[u8]) -> (u32, Value) {
        unsafe extern "C" fn capture(
            p: *mut c_void,
            op: u32,
            _track: *const c_char,
            _version: *const c_char,
            _build: *const c_char,
        ) -> bool {
            // SAFETY: the callback is synchronous and owns the exclusive effect slot.
            unsafe {
                *p.cast::<u32>() = op;
            }
            true
        }
        self.f["tick"] = json!(tick);
        let facts = CString::new(self.f.to_string()).unwrap();
        let mut code = 0;
        let mut op = 0u32;
        // SAFETY: all buffers and the effect slot outlive the call. The JSON is
        // copied before the unique result pointer is released.
        let v: Value = unsafe {
            let ptr = os_setup_call(
                self.folder.as_ptr(),
                facts.as_ptr(),
                body.as_ptr(),
                body.len(),
                now,
                std::ptr::addr_of_mut!(op).cast(),
                Some(capture),
                &mut code,
            );
            if ptr.is_null() {
                return (400, json!({"ok":false}));
            }
            let value = serde_json::from_slice(CStr::from_ptr(ptr).to_bytes()).unwrap();
            os_setup_release(ptr);
            value
        };
        let o = &mut self.f["ota"];
        match op {
            2 => {
                self.checks += 1;
                if self.retries > 0 {
                    self.retries -= 1;
                    o["state"] = json!("error");
                } else if self.latest {
                    o["state"] = json!("up_to_date");
                    o["latestVersion"] = o["installedVersion"].clone();
                } else {
                    o["latestVersion"] = json!("2.0.48");
                    o["latestBuildTime"] = json!("b");
                    o["updateAvailable"] = json!(true);
                    o["state"] = json!("available");
                    o["changelog"] = json!(
                        "Пульт подключается быстрее. В настройках теперь можно сменить сеть Wi-Fi и выбрать плеер для музыки."
                    );
                }
            }
            3 => {
                self.installing = Some(now);
                o["busy"] = json!(true);
            }
            5 => self.f["completed"] = json!(true),
            6 if self.interrupt && o["canResumeBoot"] == true => self.reboot = true,
            _ => {}
        }
        if self.view["stage"] != v["stage"] || op != 0 || code != 200 {
            println!(
                "{now:>7} stage={} revision={} effect={op} checks={} http={code}",
                v["stage"], v["revision"], self.checks
            );
        }
        self.view = v.clone();
        (code, v)
    }
    fn api(&mut self, method: &str, url: &str, body: &[u8]) -> (u32, Value) {
        let now = self.now();
        let data: Value = serde_json::from_slice(body).unwrap_or_default();
        let online = self.f["ip"].as_str().is_some_and(|ip| !ip.is_empty());
        match (method, url) {
            ("GET", "/api/setup/state") => return self.call(now, false, &[]),
            ("POST", "/api/setup/action") => return self.call(now, false, body),
            ("POST", "/api/setup/music") => {
                return setup::abi::serve_music(body, now, |url, params| {
                    self.api("POST", url, params.to_string().as_bytes()).1
                });
            }
            ("GET", "/api/status") => {
                return (
                    200,
                    json!({"ok":true,"setupSchema":1,"setupManual":self.view["manual"],"config":{"setupCompleted":self.f["completed"]},
               "firmwareVersion":self.f["ota"]["installedVersion"],"network":{"ip":self.f["ip"],"connected":online},
               "assistant":{"state":"idle"},"ota":self.f["ota"],"music":{},"audio":{},"remote":{} }),
                );
            }
            ("GET", "/api/wifi/scan") => {
                return (
                    200,
                    json!({"ok":true,"networks":[
                   {"ssid":"Студия","security":"WPA2","signalPct":93,"connected":online},
                   {"ssid":"OpenStation Guest","security":"OPEN","open":true,"signalPct":87},
                   {"ssid":"Квартира 28","security":"WPA2","signalPct":67},
                   {"ssid":"Длинное название сети для теста","security":"WPA2","signalPct":51},
                   {"ssid":"Дом","security":"WPA2","signalPct":31},
                   {"ssid":"Studio 2.4","security":"WPA2","signalPct":21}]}),
                );
            }
            ("POST", "/api/wifi/connect") => {
                if data["ssid"] != "OpenStation Guest" && data["password"] != "12345678" {
                    return (200, json!({"ok":false,"error":"bad_password"}));
                }
                self.f["ip"] = json!("192.168.10.31");
            }
            ("POST", "/api/remote/pair") => self.paired_at = Some(now + 1850),
            ("POST", "/api/config") => {
                if !data["assistant"].is_object() {
                    return (400, json!({"ok":false}));
                }
                self.f["credentials"] = json!({"enabled":true,"mode":"gemini","gemini":true});
            }
            ("POST", "/api/music/provider") => {
                self.f["player"] = json!("radio");
                self.f["pinned"] = json!(true);
            }
            ("POST", "/api/music/yandex/oauth/start") => {
                self.auth = 0;
                return (
                    200,
                    json!({"ok":true,"device_code":"test-only","user_code":"TEST-1234","interval":3,"expires_in":120}),
                );
            }
            ("POST", "/api/music/yandex/oauth/poll") => {
                self.auth += 1;
                if self.auth < 3 {
                    return (200, json!({"status":"pending"}));
                }
                self.f["yandex"] = json!(true);
                return (200, json!({"ok":true,"status":"authorized"}));
            }
            ("POST", "/lab/stop") => self.stop = true,
            ("POST", "/lab/offline") => self.f["ip"] = json!(""),
            ("POST", "/lab/online") => self.f["ip"] = json!("192.168.10.31"),
            _ => return (404, json!({"ok":false})),
        }
        (200, json!({"ok":true}))
    }
}

fn serve(mut s: TcpStream, lab: &mut Lab) -> io::Result<()> {
    s.set_read_timeout(Some(Duration::from_millis(1000)))?;
    s.set_write_timeout(Some(Duration::from_secs(3)))?;
    let mut line = Vec::new();
    let mut buf = [0; 4096];
    let start = loop {
        let n = s.read(&mut buf)?;
        if n == 0 || line.len() > 32768 {
            return Ok(());
        }
        line.extend_from_slice(&buf[..n]);
        if let Some(i) = line.windows(4).position(|w| w == b"\r\n\r\n") {
            break i + 4;
        }
    };
    let header = String::from_utf8_lossy(&line[..start]).into_owned();
    let mut words = header.split_whitespace();
    let method = words.next().unwrap_or("");
    let url = words.next().unwrap_or("").split('?').next().unwrap_or("");
    let size = header
        .lines()
        .filter_map(|l| l.split_once(':'))
        .find_map(|(k, v)| {
            k.eq_ignore_ascii_case("content-length")
                .then(|| v.trim().parse::<usize>().ok())
                .flatten()
        })
        .unwrap_or_default();
    if size > 65536 {
        return Ok(());
    }
    if line.len() < start + size {
        let end = line.len();
        line.resize(start + size, 0);
        s.read_exact(&mut line[end..])?;
    }
    let body = &line[start..start + size];
    let assets = std::env::var_os("OS_LAB_WEB")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../web_ui"));
    let path = url.strip_prefix('/').unwrap_or("");
    let (status, mime, out) = if method == "GET"
        && !url.starts_with("/api/")
        && path
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"._-/".contains(&b))
        && !path.contains("..")
        && !path.starts_with('/')
    {
        let name = if path.is_empty() { "index.html" } else { path };
        let mime = match name.rsplit('.').next().unwrap_or("") {
            "html" => "text/html; charset=utf-8",
            "css" => "text/css",
            "js" | "mjs" => "application/javascript",
            "wasm" => "application/wasm",
            "png" => "image/png",
            "mp4" => "video/mp4",
            "svg" => "image/svg+xml",
            "webp" => "image/webp",
            "woff2" => "font/woff2",
            _ => "application/octet-stream",
        };
        match std::fs::read(assets.join(name)) {
            Ok(data) => (200, mime, data),
            Err(_) => (404, mime, Vec::new()),
        }
    } else {
        let (status, v) = lab.api(method, url, body);
        (
            status,
            "application/json; charset=utf-8",
            v.to_string().into_bytes(),
        )
    };
    write!(
        s,
        "HTTP/1.1 {status} Lab\r\nConnection: close\r\nContent-Length: {}\r\nContent-Type: {mime}\r\nCache-Control: no-store\r\n\r\n",
        out.len()
    )?;
    s.write_all(&out)
}
fn main() -> io::Result<()> {
    let args: Vec<_> = std::env::args().skip(1).collect();
    let port = args
        .first()
        .and_then(|v| v.parse::<u16>().ok())
        .unwrap_or(38085);
    let Ok(root) = std::env::var("OS_LAB_BOOT") else {
        let root = std::env::temp_dir().join(format!("os-setup-lab-{}-{port}", std::process::id()));
        std::fs::create_dir(&root)?;
        let result = (|| -> io::Result<()> {
            for boot in 0..=1 {
                let status = Command::new(std::env::current_exe()?)
                    .args(&args)
                    .env("OS_LAB_BOOT", &root)
                    .env("OS_LAB_INDEX", boot.to_string())
                    .status()?;
                if status.success() {
                    return Ok(());
                }
                if status.code() != Some(20) {
                    return Err(io::Error::other("fixture stopped"));
                }
                std::thread::sleep(Duration::from_millis(1550));
            }
            Err(io::Error::other("unexpected second reboot"))
        })();
        let _ = std::fs::remove_file(root.join("setup-v1.json"));
        let _ = std::fs::remove_dir(&root);
        return result;
    };
    let second = std::env::var("OS_LAB_INDEX").is_ok_and(|v| v == "1");
    let mut lab = Lab::new(port, Path::new(&root), second, &args);
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, port))?;
    listener.set_nonblocking(true)?;
    println!(
        "Lab http://127.0.0.1:{port} PID {} resumed={second}",
        std::process::id()
    );
    while !lab.stop && lab.now() < 3_600_000 {
        lab.poll();
        if lab.reboot {
            std::process::exit(20);
        }
        match listener.accept() {
            Ok((s, _)) => {
                s.set_nonblocking(false)?;
                let _ = serve(s, &mut lab);
            }
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => {
                std::thread::sleep(Duration::from_millis(8))
            }
            Err(e) => return Err(e),
        }
    }
    Ok(())
}
