//! Only a verified install can show release notes. An owner may defer a failed
//! attempt and keep the running version, never interrupt a write or a trial boot.
use super::{Effect, Flow, Stage, flag, json, number, text};
use serde_json::Value;

#[derive(Clone, PartialEq, Eq, Debug)]
pub(super) struct Target {
    track: String,
    version: String,
    build: String,
    pub(super) notes: String,
}

impl Target {
    fn new(track: &str, version: &str, build: &str, notes: &str) -> Option<Self> {
        if !matches!(track, "stable" | "beta")
            || version.is_empty()
            || version.len() > 80
            || build.len() > 128
            || !version
                .bytes()
                .all(|c| c.is_ascii_alphanumeric() || b".-+_".contains(&c))
        {
            return None;
        }
        let notes: String = notes
            .chars()
            .filter(|c| !c.is_control() || *c == '\n')
            .take(3200)
            .collect();
        Some(Self {
            track: track.into(),
            version: version.into(),
            build: build.into(),
            notes,
        })
    }

    pub(super) fn from_value(v: &Value) -> Option<Self> {
        Self::new(
            text(v, "track"),
            text(v, "version"),
            text(v, "build"),
            text(v, "notes"),
        )
    }

    fn from_check(v: &Value) -> Option<Self> {
        Self::new(
            text(v, "releaseTrack"),
            text(v, "latestVersion"),
            text(v, "latestBuildTime"),
            text(v, "changelog"),
        )
    }

    pub(super) fn as_json(&self) -> Value {
        json!({"track":self.track, "version":self.version, "build":self.build, "notes":self.notes})
    }

    fn installed(&self, ota: &Value) -> bool {
        self.version.trim_start_matches('v')
            == text(ota, "installedVersion").trim_start_matches('v')
            && (self.build.is_empty() || self.build == text(ota, "installedBuildTime"))
            && self.track == text(ota, "installedTrack")
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Default)]
enum Job {
    #[default]
    Idle,
    Check,
    Install,
}

#[derive(Default, Clone)]
pub(super) struct Attempt {
    job: Job,
    failures: u8,
    pub(super) retry_at: u64,
    recovered: bool,
    pub(super) reboot_until: u64,
}

impl Attempt {
    pub(super) fn fail(&mut self, now: u64) {
        self.job = Job::Idle;
        // Give the user time to hear all three actions and choose one with a remote.
        // A manual retry is immediate. The automatic interval is capped at one minute.
        let delay = (12_000u64 << self.failures.min(3)).min(60_000);
        self.retry_at = now.saturating_add(delay);
        self.failures = self.failures.saturating_add(1);
    }
}

fn reserved(ota: &Value) -> bool {
    flag(ota, "awaitingBoot") || flag(ota, "busy") || text(ota, "state") == "restarting"
}

impl Flow {
    pub(super) fn can_resume_boot(&self, f: &Value, now: u64) -> bool {
        let ota = &f["ota"];
        !self.manual
            && flag(f, "otaReady")
            && flag(ota, "canResumeBoot")
            && flag(ota, "awaitingBoot")
            && !flag(ota, "busy")
            && text(ota, "state") == "error"
            && now >= self.attempt.reboot_until
    }

    pub(super) fn can_change_network(&self, f: &Value) -> bool {
        !reserved(&f["ota"]) && self.attempt.job == Job::Idle
    }

    pub(super) fn can_retry(&self, f: &Value) -> bool {
        self.can_change_network(f) && self.attempt.failures > 0
    }

    pub(super) fn can_defer(&self, f: &Value, now: u64) -> bool {
        let ota = &f["ota"];
        self.can_retry(f)
            && flag(f, "otaReady")
            && !text(ota, "installedVersion").is_empty()
            && now >= self.attempt.reboot_until
            && matches!(
                text(ota, "state"),
                "idle" | "error" | "available" | "up_to_date"
            )
    }

    pub(super) fn poll_update(&mut self, f: &Value, now: u64) -> Effect {
        let o = &f["ota"];
        if !flag(f, "otaReady") || reserved(o) {
            return Effect::None;
        }
        let state = text(o, "state");
        if !self.attempt.recovered {
            self.attempt.recovered = true;
            if let Some(target) = self.saved.target.as_ref() {
                if flag(f, "confirmed") && target.installed(o) {
                    return self.go(Stage::Changes);
                }
                // A failed trial must not reboot in a loop. A failed build stays
                // quarantined while we keep checking for a corrected release.
                if flag(f, "rolledBack") || self.saved.quarantined {
                    self.saved.quarantined = true;
                    self.attempt.fail(now);
                    return Effect::None;
                }
            }
        }
        match self.attempt.job {
            Job::Idle if now >= self.attempt.retry_at => {
                if !flag(f, "online") {
                    self.attempt.fail(now);
                    return Effect::None;
                }
                self.attempt.job = Job::Check;
                return Effect::Check;
            }
            Job::Idle => return Effect::None,
            Job::Check
                if state == "available" && flag(o, "updateAvailable") && !flag(o, "olderBuild") =>
            {
                if let Some(target) = Target::from_check(o) {
                    if self.saved.target.as_ref().is_some_and(|t| {
                        self.saved.quarantined
                            && t.track == target.track
                            && t.build == target.build
                            && t.version == target.version
                    }) {
                        self.attempt.fail(now);
                        return Effect::None;
                    }
                    self.saved.quarantined = false;
                    self.saved.target = Some(target);
                    self.attempt.job = Job::Install;
                    self.touch();
                    return Effect::Install;
                }
            }
            Job::Check
                if state == "up_to_date"
                    && !flag(o, "updateAvailable")
                    && !flag(o, "betaUnavailable")
                    && !text(o, "installedVersion").is_empty()
                    && !text(o, "latestVersion").is_empty() =>
            {
                return self.go(Stage::Panel);
            }
            Job::Install
                if state == "up_to_date"
                    && !flag(o, "updateAvailable")
                    && self.saved.target.as_ref().is_some_and(|t| t.installed(o)) =>
            {
                return self.go(Stage::Changes);
            }
            _ => {}
        }
        self.attempt.fail(now);
        Effect::None
    }

    pub(super) fn update_view(&self, f: &Value, now: u64) -> Value {
        let o = &f["ota"];
        let state = text(o, "state");
        let phase = if self.can_resume_boot(f, now) {
            "interrupted"
        } else if now < self.attempt.reboot_until || state == "restarting" {
            "restarting"
        } else if flag(o, "awaitingBoot") {
            "confirming"
        } else if self.attempt.job == Job::Install || flag(o, "busy") {
            match state {
                "downloading" | "verifying" | "installing" => state,
                _ => "checking",
            }
        } else if !flag(f, "online") {
            "offline"
        } else if self.attempt.retry_at > now {
            if self.saved.quarantined {
                "rollback"
            } else {
                "retry"
            }
        } else {
            "checking"
        };
        json!({
            "phase":phase,
            "progressPct":if matches!(phase,"downloading"|"verifying"|"installing"|"restarting"|"confirming") {
                number(o,"progressPct").min(100)
            } else { 0 },
            "retryMs":self.attempt.retry_at.saturating_sub(now),
            "canRetry":self.can_retry(f),
            "canDefer":self.can_defer(f, now),
            "canResumeBoot":phase == "interrupted",
            "canChangeNetwork":self.can_change_network(f),
            "targetVersion":self.saved.target.as_ref().map_or("",|t|&t.version)
        })
    }
}
