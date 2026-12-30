//! Temporary visibility is independent of Android power, HDMI hotplug,
//! sound, and CEC. All times are elapsedRealtime milliseconds (include sleep).
#[derive(Default)]
struct Lease {
    observed: i64,
    deadline: i64,
}
impl Lease {
    fn update(&mut self, requested: i64, ttl: i64, now: i64) -> bool {
        // Count time spent fetching/parsing status against the grant. An old
        // reply cannot undo a more recent revoke or restart an expired lease.
        if requested < self.observed || requested > now {
            return false;
        }
        self.observed = requested;
        let old = self.deadline;
        self.deadline = if (1..=12_000).contains(&ttl) {
            requested.saturating_add(ttl)
        } else {
            0
        };
        (old > now) != (self.deadline > now) || (old != 0 && self.deadline == 0)
    }
    fn delay(&self, now: i64) -> i64 {
        let until = self.deadline.saturating_sub(now);
        until.max(0)
    }
    fn visible(&self, physical: bool, now: i64) -> bool {
        physical || (now >= self.observed && now < self.deadline)
    }
}

// Android can clear FULLSCREEN and HIDE_NAVIGATION when a different
// activity takes the window. Only restore the home window after it returns.
fn home_visibility(focused: bool, current: i32) -> Option<i32> {
    const LAYOUT: i32 = 0x0100 | 0x0200 | 0x0400;
    const IMMERSIVE_STICKY: i32 = 0x1000;
    const FULLSCREEN: i32 = 0x0004;
    const HIDE_NAVIGATION: i32 = 0x0002;
    let flags = current | LAYOUT | IMMERSIVE_STICKY | FULLSCREEN | HIDE_NAVIGATION;
    (focused && current != flags).then_some(flags)
}

#[cfg(target_os = "android")]
mod bridge {
    use super::Lease;
    use jni::{
        JNIEnv,
        objects::JObject,
        sys::{jboolean, jlong},
    };
    use std::sync::Mutex;

    #[unsafe(no_mangle)]
    extern "system" fn Java_com_openstation_launcher_MainActivity_homeWindow(
        mut env: JNIEnv,
        _: JObject,
        decor: JObject,
        focus: jboolean,
    ) {
        if focus == 0 {
            return;
        }
        let Ok(current) = env
            .call_method(&decor, "getSystemUiVisibility", "()I", &[])
            .and_then(|v| v.i())
        else {
            return;
        };
        if let Some(flags) = super::home_visibility(focus != 0, current) {
            let _ = env.call_method(
                &decor,
                "setSystemUiVisibility",
                "(I)V",
                &[jni::objects::JValue::Int(flags)],
            );
        }
    }

    static RENDER: Mutex<Lease> = Mutex::new(Lease {
        observed: 0,
        deadline: 0,
    });

    #[unsafe(no_mangle)]
    extern "system" fn Java_com_openstation_launcher_MainActivity_updateLease(
        _: JNIEnv,
        _: JObject,
        requested: jlong,
        ttl: jlong,
        now: jlong,
    ) -> jboolean {
        RENDER
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .update(requested, ttl, now)
            .into()
    }
    #[unsafe(no_mangle)]
    extern "system" fn Java_com_openstation_launcher_MainActivity_nextCheck(
        _: JNIEnv,
        _: JObject,
        now: jlong,
    ) -> jlong {
        RENDER.lock().unwrap_or_else(|e| e.into_inner()).delay(now)
    }
    #[unsafe(no_mangle)]
    extern "system" fn Java_com_openstation_launcher_MainActivity_shouldDraw(
        _: JNIEnv,
        _: JObject,
        physical: jboolean,
        now: jlong,
    ) -> jboolean {
        RENDER
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .visible(physical != 0, now)
            .into()
    }
}

#[cfg(test)]
mod tests {
    use super::Lease;
    #[test]
    fn temporary_picture_does_not_override_physical_tv() {
        let mut v = Lease::default();
        assert!(!v.visible(false, 5));
        assert!(v.update(10, 10_000, 20));
        assert_eq!(v.delay(800), 9210);
        assert_eq!(v.delay(10009), 1);
        assert!(v.visible(false, 10009));
        assert!(!v.visible(false, 10010));
        assert!(v.visible(true, 10011));
        assert!(v.update(11000, 2000, 11110));
        assert!(v.update(12000, 0, 12001));
        assert!(!v.visible(false, 12002));
        assert!(v.visible(true, 12002));
    }
    #[test]
    fn home_recovers_android_9_flags_after_setup_only_when_focused() {
        use super::home_visibility;
        assert_eq!(home_visibility(false, 0x1708), None);
        assert_eq!(home_visibility(true, 0x1708), Some(0x170e));
        assert_eq!(home_visibility(true, 0), Some(0x1706));
        assert_eq!(home_visibility(true, 0x170e), None);
        assert_eq!(home_visibility(true, 0x3708), Some(0x370e));
    }
    #[test]
    fn expired_malformed_and_reordered_grants_are_ignored() {
        let mut v = Lease::default();
        assert!(!v.update(100, 3000, 3500));
        assert!(!v.visible(false, 3500));
        assert!(v.update(4000, 3000, 4005));
        assert!(!v.update(5100, 3000, 5101));
        assert!(v.update(5300, -1, 5300));
        assert!(!v.update(5100, 3000, 5310));
        assert!(!v.visible(false, 5311));
        assert!(!v.update(6000, 12001, 6100));
        assert!(!v.update(8000, 4000, 7000));
        assert!(!v.visible(false, 8001));
    }
}
