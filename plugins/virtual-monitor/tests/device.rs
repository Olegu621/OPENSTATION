//! Device-only integration test, using private fixtures. It never binds to
//! an external address or modifies the user's plugin data. Explicitly run
//! only on a test display that may be captured. No frames persisted.
#![cfg(target_os = "android")]
// Link the station crate and call its production ABI, including the same URL
// policy and process supervision that are compiled into openstationd.
use openstation_core as _;
use openstation_virtual_monitor::{Profile, avc};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::ffi::{CStr, CString, c_char, c_void};
use std::fs;
use std::net::{Ipv4Addr, TcpListener, TcpStream};
use std::os::fd::AsRawFd;
use std::os::unix::fs::{DirBuilderExt, PermissionsExt};
use std::path::PathBuf;
use std::thread;
use std::time::{Duration, Instant};
use tungstenite::{Message, WebSocket, protocol::Role};

unsafe extern "C" {
    fn os_host_root(path: *const c_char);
    fn os_host_event(event: u32, id: *const c_char, manifest: *const c_char, enabled: bool);
    fn os_host_call(
        input: *const u8,
        len: usize,
        ctx: *mut c_void,
        display: unsafe extern "C" fn(*mut c_void, *const c_char, u32),
        status: *mut i32,
    ) -> *mut c_char;
    fn os_host_release(s: *mut c_char);
    fn os_host_render_ms() -> u64;
    fn os_host_stream(fd: i32, bytes: *const u8, len: usize);
    fn os_host_shutdown();
}
const ID: &str = "virtual-monitor";
const DAEMON: &str = "virtual-monitord";
unsafe extern "C" fn screen(ctx: *mut c_void, text: *const c_char, _: u32) {
    // SAFETY: this test calls the ABI synchronously with a live local String.
    unsafe {
        *ctx.cast::<String>() = CStr::from_ptr(text).to_string_lossy().to_string();
    }
}
fn request(mut data: Value) -> (Value, String) {
    data["id"] = json!(ID);
    let bytes = data.to_string();
    let mut display = String::new();
    let mut status = 0;
    let v = unsafe {
        let ptr = os_host_call(
            bytes.as_ptr(),
            bytes.len(),
            std::ptr::addr_of_mut!(display).cast(),
            screen,
            &mut status,
        );
        assert!(!ptr.is_null());
        let reply: Value = serde_json::from_slice(CStr::from_ptr(ptr).to_bytes()).unwrap();
        os_host_release(ptr);
        reply
    };
    assert_eq!(status, 200, "{}", v["error"]);
    (v, display)
}
fn call(token: &Value, route: &str, args: Value) -> Value {
    let v = request(json!({"op":"request","route":route,"token":token,"params":args})).0;
    assert_eq!(v["result"]["ok"], true, "{}", v["result"]["error"]);
    v["result"].clone()
}
struct TestArea(PathBuf);
impl TestArea {
    fn new() -> Self {
        assert_eq!(unsafe { libc::getuid() }, 0);
        let exe = std::env::current_exe().unwrap();
        let base = exe.parent().unwrap();
        let dir = base.join(format!("vm-test-{}", std::process::id()));
        fs::DirBuilder::new().mode(0o700).create(&dir).unwrap();
        let area = Self(dir);
        for sub in ["installed", "trusted", "installed/virtual-monitor"] {
            fs::DirBuilder::new()
                .mode(0o700)
                .create(area.0.join(sub))
                .unwrap();
        }
        let file = area.0.join("installed/virtual-monitor").join(DAEMON);
        fs::copy(base.join(DAEMON), &file).expect("virtual-monitord must be present");
        fs::set_permissions(&file, fs::Permissions::from_mode(0o644)).unwrap();
        let hash = format!("{:x}", Sha256::digest(fs::read(file).unwrap()));
        let pin = area.0.join("trusted/virtual-monitor.sha256");
        fs::write(&pin, &hash).unwrap();
        fs::set_permissions(&pin, fs::Permissions::from_mode(0o600)).unwrap();
        let mut spec: Value =
            serde_json::from_str(include_str!("../plugin.template.json")).unwrap();
        spec["files"] = json!([{"path":DAEMON,"sha256":hash}]);
        let manifest = CString::new(spec.to_string()).unwrap();
        let dir = CString::new(area.0.to_str().unwrap()).unwrap();
        unsafe {
            os_host_root(dir.as_ptr());
            os_host_event(1, c"virtual-monitor".as_ptr(), manifest.as_ptr(), true);
        }
        area
    }
}
impl Drop for TestArea {
    fn drop(&mut self) {
        unsafe {
            os_host_shutdown();
        }
        for file in [
            "installed/virtual-monitor/virtual-monitord",
            "trusted/virtual-monitor.sha256",
        ] {
            let _ = fs::remove_file(self.0.join(file));
        }
        for path in ["installed/virtual-monitor", "installed", "trusted", ""] {
            let _ = fs::remove_dir(self.0.join(path));
        }
    }
}
fn video(token: &Value, profile: Profile, duration: Duration) {
    let lease = request(json!({"op":"begin","token":token})).0["lease"].clone();
    assert!(unsafe { os_host_render_ms() } > 0);
    let listen = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    let sock = TcpStream::connect(listen.local_addr().unwrap()).unwrap();
    let (server, _) = listen.accept().unwrap();
    sock.set_read_timeout(Some(Duration::from_secs(8))).unwrap();
    sock.set_write_timeout(Some(Duration::from_secs(1)))
        .unwrap();
    let worker = thread::spawn(move || unsafe {
        os_host_stream(server.as_raw_fd(), std::ptr::null(), 0);
    });
    let mut ws = WebSocket::from_raw_socket(sock, Role::Client, None);
    let begin = Instant::now();
    ws.send(Message::Text(json!({"id":ID,"token":token,"lease":lease,"route":"video","params":{"profile":profile.id}}).to_string())).unwrap();
    let mut codec = String::new();
    let mut n = 0;
    let mut last = 0;
    let mut first = 0;
    let mut size = 0;
    let mut stats = 0;
    let mut last_beat = Instant::now();
    let mut session = 0;
    let mut key_due = false;
    let mut gap = 0;
    while begin.elapsed() < duration + Duration::from_secs(6) {
        if last_beat.elapsed() > Duration::from_secs(3) {
            request(json!({"op":"heartbeat","token":token,"lease":lease}));
            last_beat = Instant::now();
        }
        match ws.read().unwrap() {
            Message::Text(s) => {
                let meta: Value = serde_json::from_str(&s).unwrap();
                match meta["type"].as_str() {
                    Some("config") => {
                        codec = meta["codec"].as_str().unwrap().to_string();
                        assert_eq!(meta["width"], profile.width);
                        assert_eq!(meta["height"], profile.height);
                    }
                    Some("session") => {
                        assert_eq!(meta["profile"], profile.id);
                        session += 1;
                        assert_eq!(meta["session"], session);
                        key_due = true;
                        codec.clear();
                    }
                    Some("stats") => stats += 1,
                    _ => panic!("stream error {}", meta["code"]),
                }
            }
            Message::Binary(bytes) => {
                let ts = avc::timestamp(&bytes).unwrap();
                assert!(ts > last);
                if n > 0 {
                    gap = gap.max(ts - last);
                }
                last = ts;
                let data = &bytes[avc::HEADER..];
                if key_due {
                    key_due = false;
                    if n == 0 {
                        first = begin.elapsed().as_millis();
                    }
                    assert_eq!(bytes[0], 1);
                    let nals = avc::nals(data).collect::<Vec<_>>();
                    assert_eq!(avc::codec_name(avc::codec(nals[0]).unwrap()), codec);
                    assert_eq!(nals[1][0] & 31, 8);
                    assert_eq!(nals[2][0] & 31, 5);
                    assert_eq!(call(token, "status", Value::Null)["streaming"], true);
                }
                n += 1;
                size += data.len();
                if begin.elapsed() >= duration && stats > 0 && n > 3 {
                    break;
                }
            }
            _ => panic!("unexpected control frame"),
        }
    }
    assert!(n > 1 && stats > 0);
    if duration.as_secs() > 173 {
        assert!(session >= 2 && !key_due);
    }
    println!("sessions={session} max_gap_us={gap}");
    let at = Instant::now();
    drop(ws);
    worker.join().unwrap();
    assert_eq!(unsafe { os_host_render_ms() }, 0);
    while call(token, "status", Value::Null)["streaming"] == true {
        assert!(
            at.elapsed() < Duration::from_secs(3),
            "encoder not released"
        );
        thread::sleep(Duration::from_millis(15));
    }
    println!(
        "{} {codec} frames={n} bytes={size} first={first}ms duration={}ms released={}ms",
        profile.id,
        at.duration_since(begin).as_millis(),
        at.elapsed().as_millis()
    );
}
#[test]
#[ignore = "explicit device display test; requires sibling release binary on Max"]
fn monitor_device() {
    let area = TestArea::new();
    let (ticket, msg) = request(json!({"op":"pair"}));
    let token = request(
        json!({"op":"claim","ticket":ticket["ticket"],"pin":msg.strip_prefix("PIN ").unwrap()}),
    )
    .0["token"]
        .clone();
    let status = call(&token, "status", Value::Null);
    assert_eq!(status["streaming"], false);
    assert_eq!(status["profiles"].as_array().unwrap().len(), 4);
    let initial = call(&token, "system", json!({"full":true}));
    for p in Profile::ALL {
        video(&token, p, Duration::from_millis(3200));
    }
    let next = call(&token, "system", json!({"full":true}));
    for k in ["cpu", "network", "temperature", "storage", "processes"] {
        println!(
            "{k} count={}",
            next[k].as_array().map(Vec::len).unwrap_or_default()
        );
    }
    assert!(next["memory"]["total"].as_u64().unwrap() > 1024);
    if !initial["cpu"].as_array().unwrap().is_empty() {
        assert!(next["cpu"][0]["percent"].is_number());
    }
    request(json!({"op":"close","token":token}));
    drop(area);
}

#[test]
#[ignore = "explicit 177s continuous device test across the recorder time limit"]
fn monitor_long_session() {
    let area = TestArea::new();
    let (ticket, msg) = request(json!({"op":"pair"}));
    let token = request(
        json!({"op":"claim","ticket":ticket["ticket"],"pin":msg.strip_prefix("PIN ").unwrap()}),
    )
    .0["token"]
        .clone();
    video(&token, Profile::ALL[1], Duration::from_secs(177));
    request(json!({"op":"close","token":token}));
    drop(area);
}
