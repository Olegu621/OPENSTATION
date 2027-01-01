//! Optional Android preferences after the APK has been installed and compared.
//! A stalled Binder client must not hold a verified OTA hostage. Only the
//! previous binary, from a current trial, may run these fixed actions.
use std::time::Duration;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub(super) enum Task {
    Configure,
    Keyboard,
    Home,
}
impl Task {
    pub(super) fn authorized(
        self,
        trial: &str,
        boot: &str,
        ready: &str,
        pid: i32,
        committed: Option<&str>,
    ) -> bool {
        let mut words = ready.split_ascii_whitespace();
        if pid <= 1 || words.next().and_then(|v| v.parse::<i32>().ok()) != Some(pid) {
            return false;
        }
        let Some(version) = words.next() else {
            return false;
        };
        if words.next().is_some() || !super::valid_trial(trial, boot, version, false) {
            return false;
        }
        match self {
            Self::Configure => committed.is_none(),
            Self::Keyboard | Self::Home => committed.is_some_and(|s| s.trim() == trial.trim()),
        }
    }

    fn budget(self) -> Duration {
        Duration::from_secs(match self {
            Self::Configure => 32,
            Self::Keyboard => 12,
            Self::Home => 8,
        })
    }

    fn run(
        self,
        mut elapsed: impl FnMut() -> Duration,
        mut execute: impl FnMut(&'static str, &[&str], Duration) -> bool,
    ) -> bool {
        const LAUNCHER: &str = "com.openstation.launcher";
        const HOME: &str = "com.openstation.launcher/.MainActivity";
        const IME: &str = "com.openstation.ime/.OpenStationImeService";
        let mut call = |tool: &'static str, args: &[&str]| {
            let time = self.budget().saturating_sub(elapsed());
            time >= Duration::from_millis(100)
                && execute(tool, args, time.min(Duration::from_secs(5)))
        };
        match self {
            Self::Configure => {
                for name in [
                    "RECORD_AUDIO",
                    "ACCESS_FINE_LOCATION",
                    "ACCESS_COARSE_LOCATION",
                    "READ_EXTERNAL_STORAGE",
                    "WRITE_EXTERNAL_STORAGE",
                ] {
                    call(
                        "/system/bin/pm",
                        &["grant", LAUNCHER, &format!("android.permission.{name}")],
                    );
                }
                for name in [
                    "RECORD_AUDIO",
                    "FINE_LOCATION",
                    "COARSE_LOCATION",
                    "READ_EXTERNAL_STORAGE",
                    "WRITE_EXTERNAL_STORAGE",
                    "REQUEST_INSTALL_PACKAGES",
                    "SYSTEM_ALERT_WINDOW",
                ] {
                    call("/system/bin/appops", &["set", LAUNCHER, name, "allow"]);
                }
                for db in ["secure", "global"] {
                    call(
                        "/system/bin/settings",
                        &["put", db, "install_non_market_apps", "1"],
                    );
                }
                call(
                    "/system/bin/cmd",
                    &["package", "set-home-activity", "--user", "0", HOME],
                ) || call(
                    "/system/bin/pm",
                    &["set-home-activity", "--user", "0", HOME],
                )
            }
            Self::Keyboard => {
                call(
                    "/system/bin/settings",
                    &["put", "secure", "show_ime_with_hard_keyboard", "1"],
                );
                call("/system/bin/ime", &["enable", IME]);
                call("/system/bin/ime", &["set", IME])
            }
            Self::Home => call(
                "/system/bin/am",
                &[
                    "start",
                    "-a",
                    "android.intent.action.MAIN",
                    "-c",
                    "android.intent.category.HOME",
                    "-n",
                    HOME,
                ],
            ),
        }
    }

    #[cfg(target_os = "android")]
    pub(super) fn apply(self) -> bool {
        let start = std::time::Instant::now();
        self.run(|| start.elapsed(), run_client)
    }
}

#[cfg(target_os = "android")]
fn run_client(tool: &str, args: &[&str], budget: Duration) -> bool {
    super::command::run(tool, args, None, false, budget).is_ok_and(|reply| reply.success())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    #[test]
    fn checks_trial_pid_version_and_commit_before_any_framework_call() {
        let trial = "boot 2.0.51\n";
        let ready = "128 2.0.51\n";
        for task in [Task::Configure, Task::Keyboard, Task::Home] {
            let commit = (task != Task::Configure).then_some(trial);
            assert!(task.authorized(trial, "boot", ready, 128, commit));
            assert!(!task.authorized(trial, "boot", ready, 129, commit));
            assert!(!task.authorized(trial, "newboot", ready, 128, commit));
            assert!(!task.authorized(trial, "boot", "128 2.0.49", 128, commit));
            assert!(!task.authorized(trial, "boot", ready, 128, Some("other 2.0.51")));
            if task != Task::Configure {
                assert!(!task.authorized(trial, "boot", ready, 128, None));
            }
        }
    }

    #[test]
    fn one_budget_even_when_all_binder_clients_stall() {
        for task in [Task::Configure, Task::Keyboard, Task::Home] {
            let clock = Cell::new(Duration::ZERO);
            let mut calls = 0;
            assert!(!task.run(
                || clock.get(),
                |tool, _, time| {
                    assert!(tool.starts_with("/system/bin/"));
                    assert!(time <= Duration::from_secs(5));
                    clock.set(clock.get() + time);
                    calls += 1;
                    false
                }
            ));
            assert!(calls > 0 && clock.get() <= task.budget());
        }
    }

    #[test]
    fn preferred_home_fallback_and_keyboard_are_preserved() {
        let mut calls = vec![];
        let mut act = |tool: &str, args: &[&str], _: Duration| {
            calls.push(format!("{tool} {}", args.join(" ")));
            !tool.ends_with("/cmd")
        };
        assert!(Task::Configure.run(|| Duration::ZERO, &mut act));
        assert!(Task::Keyboard.run(|| Duration::ZERO, &mut act));
        assert!(Task::Home.run(|| Duration::ZERO, &mut act));
        assert!(
            calls[15]
                .starts_with("/system/bin/pm set-home-activity --user 0 com.openstation.launcher/")
        );
        assert!(calls[18].starts_with("/system/bin/ime set com.openstation.ime/"));
        assert!(calls[19].starts_with("/system/bin/am start "));
        assert_eq!(calls.len(), 20);
    }

    #[cfg(target_os = "android")]
    #[test]
    fn android_kills_only_its_stalled_client() {
        let start = std::time::Instant::now();
        assert!(!run_client(
            "/system/bin/sleep",
            &["10"],
            Duration::from_millis(100)
        ));
        assert!(start.elapsed() < Duration::from_secs(4));
        assert!(run_client(
            "/system/bin/sh",
            &["-c", "exit 0"],
            Duration::from_secs(2)
        ));
    }
}
