use super::*;
use std::fs;
use std::sync::atomic::{AtomicU64, Ordering};

struct Rig {
    root: PathBuf,
    ctl: Controller,
    f: Value,
    now: u64,
}

impl Drop for Rig {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.root);
    }
}

impl Rig {
    fn new() -> Self {
        static ID: AtomicU64 = AtomicU64::new(0);
        let root = std::env::temp_dir().join(format!(
            "os-setup-{}-{}",
            std::process::id(),
            ID.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir(&root).unwrap();
        let ctl = Controller::new(root.join("setup.json"));
        let f = json!({"hasRemote":true,"online":true,"panelAccess":true,"ip":"192.168.10.3","port":8080,
            "otaReady":true,"ota":{"installedVersion":"1.0","installedBuildTime":"a",
                "releaseTrack":"stable","installedTrack":"stable","state":"idle"}});
        Self {
            root,
            ctl,
            f,
            now: 5000,
        }
    }
    fn reboot(&mut self) {
        self.ctl = Controller::new(self.ctl.file.clone());
        self.now = 200;
    }
    fn view(&mut self) -> Value {
        self.ctl.call(&self.f, None, self.now)["view"].clone()
    }
    fn request(&self, op: &str) -> Value {
        json!({"revision":self.ctl.flow.saved.revision,"client":"mobile","op":op})
    }
    fn act(&mut self, op: &str) -> Value {
        let a = self.request(op);
        self.ctl.call(&self.f, Some(&a), self.now)
    }
    fn ok(&mut self, op: &str, stage: &str) {
        let r = self.act(op);
        assert!(flag(&r["view"], "ok"), "{r}");
        assert_eq!(r["view"]["stage"], stage);
    }
    fn tick(&mut self, ms: u64) -> Value {
        self.now += ms;
        let mut f = self.f.clone();
        f["tick"] = json!(true);
        self.ctl.call(&f, None, self.now)
    }
    fn intro(&mut self) {
        assert_eq!(self.act("present")["effect"], "welcome");
        self.tick(motion::WELCOME_MS);
    }
    fn network(&mut self) {
        self.intro();
        self.ok("phone", "network");
    }
    fn check(&mut self) {
        self.network();
        self.ok("network", "update");
        assert_eq!(self.tick(1)["effect"], "check");
    }
    fn available(&mut self) {
        self.f["ota"]["latestVersion"] = json!("1.1");
        self.f["ota"]["latestBuildTime"] = json!("b");
        self.f["ota"]["state"] = json!("available");
        self.f["ota"]["updateAvailable"] = json!(true);
        self.f["ota"]["changelog"] = json!("Звук и управление");
    }
    fn install(&mut self) {
        self.check();
        self.available();
        let r = self.tick(10);
        assert_eq!(r["effect"], "install");
        assert_eq!(r["install"]["version"], "1.1");
        assert_eq!(r["install"]["track"], "stable");
        assert_eq!(r["install"]["build"], "b");
    }
    fn boot(&mut self) {
        self.install();
        self.reboot();
        self.f["ota"] = json!({"state":"idle","installedVersion":"1.1","installedTrack":"stable","installedBuildTime":"b"});
        self.f["confirmed"] = json!(true);
    }
}

#[test]
fn first_paint_owns_clock_for_all_views() {
    let mut r = Rig::new();
    assert_eq!(r.tick(90_000)["view"]["stage"], "welcome");
    assert_eq!(r.act("present")["effect"], "welcome");
    r.tick(1970);
    assert_eq!(r.act("present")["effect"], "");
    assert_eq!(r.view()["elapsedMs"], 1970);
    assert_eq!(r.tick(3829)["view"]["stage"], "welcome");
    assert_eq!(r.tick(1)["view"]["stage"], "remote");
    r.f["paired"] = json!(true);
    assert_eq!(r.tick(100)["view"]["stage"], "network");
}

#[test]
fn already_paired_and_no_remote_models() {
    for k in ["paired", "hasRemote"] {
        let mut r = Rig::new();
        r.f[k] = json!(k == "paired");
        r.intro();
        assert_eq!(r.view()["stage"], "network");
    }
}

#[test]
fn portable_without_tv_lan_drop_and_rejoin() {
    let mut r = Rig::new();
    r.network();
    r.f["online"] = json!(false);
    assert_eq!(r.act("network")["view"]["error"], "offline");
    r.ok("connecting", "network");
    assert_eq!(r.tick(45_000)["view"]["stage"], "network");
    r.f["online"] = json!(true);
    assert_eq!(r.tick(100)["view"]["stage"], "update");
    assert_eq!(r.tick(100)["effect"], "check");
    r.f["ota"]["state"] = json!("error");
    r.tick(100);
    r.ok("wifi", "network");
    assert_eq!(r.act("join")["view"]["error"], "wrong_step");
}

#[test]
fn stale_and_spoofed_state_never_skip_an_update() {
    let mut r = Rig::new();
    r.network();
    let mut old = r.request("network");
    old["completed"] = json!(true);
    old["manual"] = json!(true);
    old["ota"] = json!({"state":"up_to_date"});
    let out = r.ctl.call(&r.f, Some(&old), r.now);
    assert_eq!(out["view"]["stage"], "update");
    assert_eq!(
        r.ctl.call(&r.f, Some(&old), r.now)["view"]["error"],
        "stale"
    );
    for op in [
        "start",
        "defer_update",
        "skip_changes",
        "skip_assistant",
        "join",
        "manual",
        "close",
        "music",
        "assistant",
        "complete",
        "reset",
        "present",
    ] {
        assert_eq!(r.act(op)["view"]["error"], "wrong_step", "{op}");
    }
}

#[test]
fn fresh_check_required_even_if_cache_claims_current() {
    let mut r = Rig::new();
    r.network();
    r.f["ota"]["state"] = json!("up_to_date");
    r.f["ota"]["latestVersion"] = json!("1.0");
    r.ok("network", "update");
    assert_eq!(r.tick(500)["effect"], "check");
    r.f["ota"]["busy"] = json!(true);
    for _ in 0..10 {
        assert_eq!(r.tick(1500)["view"]["stage"], "update");
    }
    assert_eq!(r.act("wifi")["view"]["error"], "wrong_step");
    r.f["ota"]["busy"] = json!(false);
    assert_eq!(r.tick(50)["view"]["stage"], "panel");
}

#[test]
fn failing_install_retries_forever_with_capped_backoff() {
    let mut r = Rig::new();
    r.install();
    for wait in [12000, 24000, 48000, 60000, 60000, 60000] {
        r.f["ota"]["state"] = json!("error");
        let u = r.tick(5);
        assert_eq!(u["view"]["update"]["retryMs"], wait);
        assert_eq!(r.tick(wait - 1)["effect"], "");
        assert_eq!(r.tick(1)["effect"], "check");
        r.available();
        assert_eq!(r.tick(5)["effect"], "install");
    }
}

#[test]
fn failed_update_can_be_deferred_once_across_clients_and_restart() {
    for (client, install) in [("web", false), ("mobile", true), ("tv", true)] {
        let mut r = Rig::new();
        if install {
            r.install()
        } else {
            r.check()
        }
        r.f["ota"]["state"] = json!("error");
        let mut a = r.request("defer_update");
        a["client"] = json!(client);
        a["canDefer"] = json!(true);
        assert_eq!(
            r.ctl.call(&r.f, Some(&a), r.now)["view"]["error"],
            "wrong_step"
        );
        let failure = r.tick(5);
        assert_eq!(failure["view"]["update"]["canDefer"], true);
        let v = r.ctl.call(&r.f, Some(&a), r.now);
        assert_eq!(v["effect"], "");
        assert_eq!(v["view"]["stage"], "panel");
        assert_eq!(v["view"]["version"], "1.0");
        assert!(v["view"].get("changes").is_none());
        assert!(r.ctl.flow.saved.target.is_none());
        assert_eq!(r.ctl.call(&r.f, Some(&a), r.now)["view"]["error"], "stale");
        r.reboot();
        assert_eq!(r.tick(120_000)["view"]["stage"], "panel");
        r.ok("join", "assistant");
    }
}

#[test]
fn retry_and_pending_install_invalidate_a_defer_button() {
    let mut r = Rig::new();
    r.check();
    r.f["ota"]["state"] = json!("error");
    r.tick(5);
    for (k, v) in [
        ("busy", json!(true)),
        ("awaitingBoot", json!(true)),
        ("installedVersion", json!("")),
        ("state", json!("restarting")),
        ("state", json!("downloading")),
        ("state", json!("checking")),
        ("state", json!("verifying")),
        ("state", json!("installing")),
        ("state", json!("unknown")),
    ] {
        let old = r.f["ota"][k].take();
        r.f["ota"][k] = v;
        assert!(!flag(&r.view()["update"], "canDefer"));
        assert_eq!(r.act("defer_update")["view"]["error"], "wrong_step");
        r.f["ota"][k] = old;
    }
    assert_eq!(r.tick(12000)["effect"], "check");
    assert_eq!(r.act("defer_update")["view"]["error"], "wrong_step");
    r.available();
    assert_eq!(r.tick(5)["effect"], "install");
    assert_eq!(r.act("defer_update")["view"]["error"], "wrong_step");
}

#[test]
fn interrupted_trial_needs_an_explicit_single_reboot_and_cannot_be_bypassed() {
    let mut r = Rig::new();
    r.boot();
    r.f["ota"]["awaitingBoot"] = json!(true);
    r.f["ota"]["state"] = json!("error");
    // Neither a client-provided flag nor a generic rollback error is enough.
    let mut fake = r.request("resume_boot");
    fake["canResumeBoot"] = json!(true);
    assert_eq!(r.ctl.call(&r.f, Some(&fake), r.now)["effect"], "");
    r.f["ota"]["canResumeBoot"] = json!(true);
    r.f["ota"]["busy"] = json!(true);
    assert_eq!(r.act("resume_boot")["effect"], "");
    r.f["ota"]["busy"] = json!(false);
    let result = r.tick(98_000);
    assert_eq!(result["effect"], "");
    let u = &result["view"]["update"];
    assert_eq!(u["phase"], "interrupted");
    assert!(flag(u, "canResumeBoot"));
    assert!(!flag(u, "canDefer"));
    assert_eq!(r.act("defer_update")["view"]["error"], "wrong_step");
    assert!(!flag(u, "canRetry") && !flag(u, "canChangeNetwork"));
    assert_eq!(r.act("wifi")["view"]["stage"], "update");
    assert_eq!(r.act("retry")["effect"], "");
    assert_eq!(r.act("resume_boot")["effect"], "resume_boot");
    assert_eq!(r.act("resume_boot")["effect"], "");
    assert_eq!(r.tick(14_999)["view"]["update"]["phase"], "restarting");
    assert_eq!(r.tick(1)["view"]["update"]["phase"], "interrupted");
    r.f["ota"]["awaitingBoot"] = json!(false);
    assert_eq!(r.act("resume_boot")["effect"], "");
}

#[test]
fn awaiting_boot_is_never_success_even_after_100_percent() {
    let mut r = Rig::new();
    r.boot();
    r.f["ota"]["awaitingBoot"] = json!(true);
    r.f["ota"]["progressPct"] = json!(100);
    assert_eq!(r.tick(99_000)["view"]["update"]["phase"], "confirming");
    r.f["ota"]["awaitingBoot"] = json!(false);
    assert_eq!(r.tick(1)["view"]["stage"], "changes");
    r.tick(180_000);
    assert_eq!(r.view()["changes"], "Звук и управление");
    r.ok("present", "changes");
    assert_eq!(r.tick(9999)["view"]["stage"], "changes");
    let done = r.tick(1);
    assert_eq!(done["effect"], "close_notes");
    assert_eq!(done["view"]["stage"], "panel");
}

#[test]
fn manual_skip_only_after_confirmed_boot() {
    let mut r = Rig::new();
    r.boot();
    r.tick(1);
    r.reboot();
    let out = r.act("skip_changes");
    assert_eq!(out["effect"], "close_notes");
    assert_eq!(out["view"]["stage"], "panel");
    r.reboot();
    assert_eq!(r.view()["stage"], "panel");
    assert!(r.view().get("changes").is_none());
}

#[test]
fn different_release_or_missing_marker_cannot_acknowledge_boot() {
    for k in [
        "installedTrack",
        "installedVersion",
        "installedBuildTime",
        "confirmed",
    ] {
        let mut r = Rig::new();
        r.boot();
        if k == "confirmed" {
            r.f[k] = json!(false);
        } else {
            r.f["ota"][k] = json!("unexpected");
        }
        let u = r.tick(1);
        assert_eq!(u["effect"], "check", "{k}");
        assert_eq!(u["view"]["stage"], "update");
    }
}

#[test]
fn unhealthy_release_cannot_create_a_reboot_loop() {
    let mut r = Rig::new();
    r.install();
    r.reboot();
    r.f["rolledBack"] = json!(true);
    assert_eq!(r.tick(1)["view"]["update"]["phase"], "rollback");
    r.f["rolledBack"] = json!(false);
    r.reboot();
    r.tick(1);
    assert_eq!(r.tick(11_999)["effect"], "");
    assert_eq!(r.tick(1)["effect"], "check");
    assert_eq!(r.tick(1)["effect"], "");
    assert_eq!(r.tick(23_999)["effect"], "");
    assert_eq!(r.tick(1)["effect"], "check");
    r.f["ota"]["latestBuildTime"] = json!("new build");
    assert_eq!(r.tick(1)["effect"], "install");
}

#[test]
fn one_session_no_skips_or_duplicate_finish() {
    let mut r = Rig::new();
    r.boot();
    r.tick(1);
    r.ok("skip_changes", "panel");
    r.f["panelAccess"] = json!(false);
    assert_eq!(r.act("join")["view"]["error"], "wrong_step");
    r.f["panelAccess"] = json!(true);
    let mut fake = r.request("join");
    fake["client"] = json!("tv");
    assert_eq!(
        r.ctl.call(&r.f, Some(&fake), r.now)["view"]["error"],
        "wrong_step"
    );
    r.ok("join", "assistant");
    assert_eq!(r.act("assistant")["view"]["error"], "assistant_missing");
    r.ok("skip_assistant", "music");
    assert_eq!(r.act("music")["view"]["error"], "music_missing");
    r.f["musicReady"] = json!(true);
    r.ok("music", "ready");
    r.reboot();
    assert_eq!(r.act("start")["effect"], "complete");
    assert_eq!(r.view()["stage"], "ready");
    r.f["completed"] = json!(true);
    assert_eq!(r.view()["stage"], "done");
    assert_eq!(r.act("start")["effect"], "");
}

#[test]
fn already_configured_and_manual_session_are_non_destructive() {
    let mut r = Rig::new();
    r.f["completed"] = json!(true);
    assert_eq!(r.tick(100_000)["view"]["stage"], "done");
    r.ok("manual", "remote");
    r.ok("phone", "network");
    r.ok("network", "panel");
    r.ok("close", "done");
    r.ok("manual", "remote");
    r.reboot();
    assert_eq!(r.view()["stage"], "done");
    r.f["completed"] = json!(false);
    assert_eq!(r.view()["stage"], "welcome");
}

#[test]
fn credentials_not_saved_or_returned_and_invalid_storage_does_not_install() {
    let mut r = Rig::new();
    r.f["secret"] = json!("secret-test-marker");
    r.f["ota"]["manifestUrl"] = json!("secret-test-marker");
    r.check();
    r.available();
    assert!(!r.view().to_string().contains("secret-test-marker"));
    assert!(
        !fs::read_to_string(&r.ctl.file)
            .unwrap()
            .contains("secret-test-marker")
    );
    r.ctl.file = r.root.join("missing/state.json");
    let out = r.tick(10);
    assert_eq!(out["effect"], "");
    assert_eq!(out["view"]["error"], "storage");
    assert_eq!(r.ctl.flow.saved.stage, Stage::Update);
    assert!(r.ctl.flow.saved.target.is_none());
}

#[test]
fn checkpoints_survive_interruption_and_reject_bad_inputs() {
    let mut r = Rig::new();
    r.check();
    fs::write(r.ctl.file.with_extension("tmp"), b"partial").unwrap();
    r.reboot();
    assert_eq!(r.tick(1000)["effect"], "check");
    for bad in [
        "{}".to_owned(),
        "{".to_owned(),
        "x".repeat(33 * 1024),
        r#"{"stage":"bad","schema":1,"revision":0}"#.to_owned(),
    ] {
        fs::write(&r.ctl.file, bad).unwrap();
        r.reboot();
        assert_eq!(r.view()["stage"], "welcome");
    }
}

#[test]
fn mobile_must_echo_this_panel_before_joining_without_origin() {
    let mut r = Rig::new();
    r.boot();
    r.tick(1);
    r.ok("skip_changes", "panel");
    r.f["panelAccess"] = json!(false);
    let mut mobile = r.request("join");
    assert_eq!(r.act("join")["view"]["error"], "wrong_step");
    let ticket = r.view()["receipt"].clone();
    assert_eq!(ticket.as_str().unwrap().len(), 16);
    mobile["receipt"] = ticket;
    r.ok("wifi", "network");
    assert!(r.view().get("receipt").is_none());
    r.reboot();
    r.f["online"] = json!(false);
    assert_eq!(r.act("network")["view"]["error"], "offline");
    r.ok("connecting", "network");
    r.f["online"] = json!(true);
    assert_eq!(r.tick(100)["view"]["stage"], "panel");
    mobile["revision"] = r.view()["revision"].clone();
    assert_eq!(
        r.ctl.call(&r.f, Some(&mobile), r.now)["view"]["error"],
        "wrong_step"
    );
    mobile["receipt"] = r.view()["receipt"].clone();
    mobile["client"] = json!("tv");
    assert_eq!(
        r.ctl.call(&r.f, Some(&mobile), r.now)["view"]["error"],
        "wrong_step"
    );
    mobile["client"] = json!("mobile");
    let ready = r.ctl.call(&r.f, Some(&mobile), r.now);
    assert_eq!(ready["view"]["stage"], "assistant");
    assert!(ready["view"].get("receipt").is_none());
}

#[test]
fn wifi_recovery_before_an_install_never_uses_panel_shortcut() {
    let mut r = Rig::new();
    r.check();
    r.f["ota"]["state"] = json!("error");
    r.tick(10);
    r.ok("wifi", "network");
    r.reboot();
    r.ok("network", "update");
    assert_eq!(r.tick(1)["effect"], "check");
    assert_eq!(r.act("join")["view"]["error"], "wrong_step");
}
