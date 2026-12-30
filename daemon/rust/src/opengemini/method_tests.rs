use super::*;
use std::{
    ffi::CString,
    fs,
    os::unix::fs::{MetadataExt, symlink},
    sync::atomic::AtomicU64,
};

struct Station(PathBuf);
impl Station {
    fn new() -> Self {
        static NEXT: AtomicU64 = AtomicU64::new(0);
        let path = std::env::temp_dir().join(format!(
            "os-gemini-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Relaxed)
        ));
        fs::create_dir(&path).unwrap();
        Self(path)
    }

    fn boot(&self) -> Policy {
        let mut p = Policy::default();
        p.configure(true, false);
        p.initialize(&self.0);
        p
    }
}
impl Drop for Station {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

#[test]
fn request_requires_one_known_method() {
    assert_eq!(
        Method::parse(br#"{"method":"opengemini"}"#),
        Some(Method::OpenGemini)
    );
    assert_eq!(
        Method::parse(br#"{ "method" : "legacy" }"#),
        Some(Method::Legacy)
    );
    assert_eq!(
        Method::parse(br#"{"method":"direct"}"#),
        Some(Method::Direct)
    );
    for bad in [
        "",
        "{}",
        "null",
        r#"["direct"]"#,
        r#"{"method":false}"#,
        r#"{"method":"DIRECT"}"#,
        r#"{"method":"smart-auto"}"#,
        r#"{"method":"direct","extra":false}"#,
        r#"{"method":"legacy","method":"direct"}"#,
        r#"{"method":"direct"}{}"#,
        "{\"method\":\"direct\"}\0",
    ] {
        // SAFETY: the request is valid for this synchronous call.
        assert_eq!(
            unsafe { os_gemini_method_set(bad.as_ptr().cast(), bad.len()) },
            400,
            "{bad}"
        );
    }
    assert_eq!(Method::parse(&[b' '; method::LIMIT + 1]), None);
}

#[test]
fn switching_revokes_approval_and_ignores_late_checks_even_after_reenable() {
    let dir = Station::new();
    let mut p = dir.boot();
    assert_eq!(p.method, Method::OpenGemini);
    let original = p.generation;
    p.record(original, false, wire::OK, "");
    assert_eq!(p.admission(false), Some(original));
    assert!(p.primary(false));
    p.session.last_route = 1;
    p.session.last_probe = now();
    p.session.successes = 3;
    p.pause(900);
    let epoch = p.epoch;
    p.apply(Method::Legacy);
    assert_ne!(p.epoch, epoch);
    assert_eq!(p.admission(false), None);
    assert!(!p.enabled(false));
    assert!(!p.direct(false));
    assert!(!p.session.recheck);
    let report = p.status(false);
    assert_eq!(report["method"], "legacy");
    assert_eq!(report["state"], "disabled");
    assert_eq!(report["lastRoute"], "none");
    assert_eq!(report["successes"], 0);
    assert_eq!(report["retryIn"], 0);
    assert!(report["probeAge"].is_null());
    let epoch = p.epoch;
    p.apply(Method::Direct);
    assert_ne!(p.epoch, epoch);
    assert!(p.direct(false));
    assert!(!p.enabled(false));
    let epoch = p.epoch;
    p.apply(Method::Direct);
    assert_eq!(p.epoch, epoch);
    p.apply(Method::OpenGemini);
    assert_ne!(p.epoch, epoch);
    p.record(original, false, wire::OK, "");
    assert_eq!(p.admission(false), None);
    assert_eq!(p.status(false)["state"], "checking");
    let current = p.generation;
    p.record(current, false, wire::OK, "");
    p.record(original, false, wire::REVOKED, "");
    assert_eq!(p.admission(false), Some(current));
    assert_ne!(current, original);
}

#[test]
fn failed_write_or_manual_route_preserves_selection_and_access() {
    let dir = Station::new();
    let mut p = dir.boot();
    let generation = p.generation;
    p.record(generation, false, wire::OK, "");
    let epoch = p.epoch;
    let slot = Mutex::new(p);
    let set = |method, tunnel| commit_method(&slot, &dir.0, method, tunnel);
    assert_eq!(set(Method::OpenGemini, false), 200);
    let blocked = dir.0.join(".gemini_method.tmp");
    fs::create_dir(&blocked).unwrap();
    assert_eq!(set(Method::Direct, false), 500);
    fs::remove_dir(&blocked).unwrap();
    assert_eq!(set(Method::Legacy, true), 409);
    {
        let mut p = slot.lock().unwrap();
        assert_eq!(p.admission(false), Some(generation));
        assert_eq!(p.epoch, epoch);
        assert_eq!(p.status(true)["override"], true);
        assert_eq!(p.admission(true), None);
        p.configure(false, true);
        assert_eq!(p.status(false)["override"], true);
    }
    assert_eq!(set(Method::Direct, false), 409);
    assert_eq!(dir.boot().method, Method::OpenGemini);
    slot.lock().unwrap().configure(true, false);
    assert_eq!(set(Method::Direct, false), 200);
    assert!(dir.boot().direct(false));
    let mut p = slot.lock().unwrap();
    assert!(!p.direct(true));
    p.configure(false, true);
    assert!(!p.direct(false));
}

#[test]
fn settings_are_private_and_replaced_atomically_without_following_links() {
    let dir = Station::new();
    let file = dir.0.join("gemini_method.json");
    Method::Legacy.save(&dir.0).unwrap();
    let original = fs::File::open(&file).unwrap();
    let metadata = original.metadata().unwrap();
    assert_eq!(metadata.mode() & 0o777, 0o600);
    assert_eq!(dir.boot().method, Method::Legacy);
    Method::Direct.save(&dir.0).unwrap();
    assert_ne!(metadata.ino(), file.metadata().unwrap().ino());
    fs::write(&file, b"{").unwrap();
    assert!(!dir.boot().enabled(false));
    fs::remove_file(&file).unwrap();
    let target = dir.0.join("other");
    fs::write(&target, b"unchanged").unwrap();
    symlink(&target, &file).unwrap();
    assert!(Method::load(&dir.0).is_err());
    assert!(Method::OpenGemini.save(&dir.0).is_err());
    assert_eq!(fs::read(target).unwrap(), b"unchanged");
}

#[test]
fn startup_markers_keep_opengemini_off() {
    let dir = Station::new();
    for name in ["opengemini.off", "kyonix.off"] {
        let marker = dir.0.join(name);
        fs::write(&marker, []).unwrap();
        let p = dir.boot();
        assert!(!p.enabled(false));
        assert_eq!(p.status(false)["state"], "disabled");
        fs::remove_file(marker).unwrap();
    }
}

// Only this test initializes the process-global bootstrap. No worker or
// network should be involved, even when config is supplied before init.
#[test]
fn startup_loads_once_before_spawning_a_worker() {
    extern "C" fn unused_probe(_: bool) -> i32 {
        -2
    }
    let dir = Station::new();
    Method::Legacy.save(&dir.0).unwrap();
    let path = CString::new(dir.0.as_os_str().as_encoded_bytes()).unwrap();
    // SAFETY: inputs live through the synchronous calls and the probe is static.
    unsafe {
        os_gemini_config(
            true,
            true,
            c"gemini".as_ptr(),
            c"live".as_ptr(),
            c"smart-auto".as_ptr(),
        );
        os_gemini_init(
            path.as_ptr(),
            c"max".as_ptr(),
            c"v1".as_ptr(),
            Some(unused_probe),
        );
        Method::Direct.save(&dir.0).unwrap();
        os_gemini_init(
            path.as_ptr(),
            c"max".as_ptr(),
            c"v1".as_ptr(),
            Some(unused_probe),
        );
        let mut data = [0u8; 1024];
        let len = os_gemini_status(data.as_mut_ptr().cast(), data.len());
        let status: serde_json::Value = serde_json::from_slice(&data[..len]).unwrap();
        assert_eq!(status["ok"], true);
        assert_eq!(status["method"], "legacy");
        assert_eq!(status["state"], "disabled");
        assert!(!WORKER.load(Relaxed));
        assert!(!dir.0.join(".opengemini-v1.der").exists());
    }
}
