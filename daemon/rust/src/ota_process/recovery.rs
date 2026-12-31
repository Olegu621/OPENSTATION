//! Evaluate liveness once per five seconds after an actual Android reboot.
//! A PID, a version string or a single stale heartbeat is never enough.
//! The caller also proves the service owns the lock and the installed inode.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) struct Recovery {
    observed: u8,
    last: Option<(i32, u64)>,
    stable: u8,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) enum Decision {
    Wait,
    ResumeHome,
    Accept,
    Restore,
}

pub(super) fn heartbeat(
    ready: &str,
    pulse: &str,
    pid: i32,
    boot: &str,
    version: &str,
) -> Option<(i32, u64)> {
    let mut r = ready.split_ascii_whitespace();
    let mut p = pulse.split_ascii_whitespace();
    if pid <= 1
        || boot.is_empty()
        || version.is_empty()
        || r.next()?.parse::<i32>().ok()? != pid
        || r.next()? != version
        || r.next().is_some()
        || p.next()? != boot
        || p.next()?.parse::<i32>().ok()? != pid
    {
        return None;
    }
    let tick = p.next()?.parse::<u64>().ok()?;
    (tick > 0 && p.next().is_none()).then_some((pid, tick))
}

impl Recovery {
    pub fn sample(&mut self, completed: bool, beat: Option<(i32, u64)>) -> Decision {
        if !completed {
            return Decision::Wait;
        }
        self.observed = self.observed.saturating_add(1);
        match beat {
            None => {
                self.stable = 0;
                self.last = None;
            }
            Some(curr) if Some(curr) == self.last => {}
            Some((pid, tick)) => {
                self.stable = match self.last {
                    Some((old, then)) if old == pid && tick > then => self.stable.saturating_add(1),
                    _ => 1,
                };
                self.last = beat;
            }
        }
        if self.stable >= 7 {
            Decision::Accept
        } else if self.observed >= 36 {
            Decision::Restore
        } else if self.stable > 0 && self.observed <= 5 {
            Decision::ResumeHome
        } else {
            Decision::Wait
        }
    }
}

// Read only the resumed *activity record*. Activity dumps also contain
// history, intent extras and unrelated tasks, none of which authorize HOME.
pub(super) fn unobstructed_home(out: &[u8]) -> Option<bool> {
    for line in String::from_utf8_lossy(out).lines() {
        let line = line.trim_start();
        let Some(record) = [
            "mResumedActivity:",
            "topResumedActivity=",
            "ResumedActivity:",
        ]
        .into_iter()
        .find_map(|s| line.strip_prefix(s)) else {
            continue;
        };
        let Some(rest) = record.trim_start().strip_prefix("ActivityRecord{") else {
            continue;
        };
        let mut words = rest.split_ascii_whitespace();
        words.next()?;
        if words.next()? != "u0" {
            return Some(false);
        }
        return Some(matches!(
            words.next()?,
            "android/com.android.internal.app.ResolverActivity"
                | "com.android.launcher3/.Launcher"
                | "com.android.launcher3/.uioverrides.QuickstepLauncher"
                | "com.android.settings/.FallbackHome"
        ));
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn old_or_mixed_markers_cannot_confirm_a_boot() {
        assert_eq!(
            heartbeat("24 2.0.50\n", "abc 24 110\n", 24, "abc", "2.0.50"),
            Some((24, 110))
        );
        for ready in ["23 2.0.50", "24 2.0.5", "24 2.0.50 extra", ""] {
            assert!(heartbeat(ready, "abc 24 110", 24, "abc", "2.0.50").is_none());
        }
        for pulse in [
            "abc 24 0",
            "abc 1 11",
            "old 24 110",
            "abc 24 11 12",
            "abc 24 -1",
            "",
        ] {
            assert!(heartbeat("24 2.0.50", pulse, 24, "abc", "2.0.50").is_none());
        }
    }

    #[test]
    fn needs_seven_increasing_ticks_for_one_live_service() {
        let mut r = Recovery::default();
        for tick in 1..=6 {
            assert_ne!(r.sample(true, Some((5, tick))), Decision::Accept)
        }
        for _ in 0..3 {
            assert_ne!(r.sample(true, Some((5, 6))), Decision::Accept)
        }
        for tick in 1..=6 {
            assert_ne!(r.sample(true, Some((7, tick))), Decision::Accept)
        }
        for tick in 1..=6 {
            assert_ne!(r.sample(true, Some((7, tick))), Decision::Accept)
        }
        assert_eq!(r.sample(true, Some((7, 7))), Decision::Accept);
    }

    #[test]
    fn startup_of_android_does_not_consume_the_service_budget() {
        let mut r = Recovery::default();
        for _ in 0..96 {
            assert_eq!(r.sample(false, None), Decision::Wait)
        }
        for _ in 0..35 {
            assert_eq!(r.sample(true, None), Decision::Wait)
        }
        assert_eq!(r.sample(true, None), Decision::Restore);
        let mut r = Recovery::default();
        for _ in 0..35 {
            assert_ne!(r.sample(true, Some((31, 1))), Decision::Accept)
        }
        assert_eq!(r.sample(true, Some((31, 1))), Decision::Restore);
    }

    #[test]
    fn return_from_the_chooser_but_never_interrupt_an_app() {
        let chooser = "android/com.android.internal.app.ResolverActivity";
        for (prefix, app, ok) in [
            ("mResumedActivity: ", chooser, true),
            (
                "topResumedActivity=",
                "com.android.launcher3/.uioverrides.QuickstepLauncher",
                true,
            ),
            (
                "ResumedActivity: ",
                "com.openstation.launcher/.MainActivity",
                false,
            ),
            (
                "mResumedActivity: ",
                "com.android.settings/.Settings",
                false,
            ),
            ("mResumedActivity: ", "example.tv/.Video", false),
        ] {
            let text = format!(
                "* Hist #1: ActivityRecord{{dd u0 {chooser} t1}}\n {prefix}ActivityRecord{{0123 u0 {app} t2}}"
            );
            assert_eq!(unobstructed_home(text.as_bytes()), Some(ok));
        }
        assert_eq!(unobstructed_home(b"mResumedActivity: null"), None);
        assert_eq!(
            unobstructed_home(
                b"topResumedActivity=ActivityRecord{ddd u10 com.android.launcher3/.Launcher t1}"
            ),
            Some(false)
        );
        assert_eq!(unobstructed_home(chooser.as_bytes()), None);
    }
}
