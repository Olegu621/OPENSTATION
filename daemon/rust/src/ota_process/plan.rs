//! Inert handoff marker. Older watchdogs look for a file called ota_apply.sh,
//! but there is no shell program or arbitrary path inside the new marker.
//! The child accepts it only from the actual daemon that still owns the lock.
use serde_json::Value;
use sha2::{Digest, Sha256};

pub(super) const MANIFEST_LIMIT: usize = 256 * 1024;
pub(super) const MAX_DAEMON: u64 = 64 * 1024 * 1024;

#[derive(Debug, PartialEq, Eq)]
pub(super) struct Plan {
    pub pid: i32,
    pub boot: String,
    pub version: String,
    pub one: bool,
    pub launcher: bool,
    pub ime: bool,
    digest: String,
}
pub(super) fn version(s: &str) -> bool {
    (1..=64).contains(&s.len())
        && s.as_bytes()[0].is_ascii_digit()
        && s.bytes()
            .all(|c| c.is_ascii_alphanumeric() || b".-+_".contains(&c))
}

fn hash(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|c| c.is_ascii_hexdigit())
}

pub(super) fn exact_reply(out: &[u8], target: &str) -> bool {
    let reply = String::from_utf8_lossy(out);
    let mut versions = reply
        .lines()
        .filter_map(|s| s.strip_prefix("openstationd "));
    version(target) && versions.next() == Some(target) && versions.next().is_none()
}

impl Plan {
    pub fn new(
        pid: i32,
        boot: &str,
        target: &str,
        manifest: &[u8],
        one: bool,
        launcher: bool,
        ime: bool,
    ) -> Option<Self> {
        if manifest.is_empty() || manifest.len() > MANIFEST_LIMIT {
            return None;
        }
        let plan = Self {
            pid,
            boot: boot.into(),
            version: target.into(),
            one,
            launcher,
            ime,
            digest: format!("{:x}", Sha256::digest(manifest)),
        };
        plan.artifact(manifest)?;
        plan.valid().then_some(plan)
    }

    fn valid(&self) -> bool {
        self.pid > 1
            && (1..=64).contains(&self.boot.len())
            && self
                .boot
                .bytes()
                .all(|b| b.is_ascii_hexdigit() || b == b'-')
            && version(&self.version)
            && hash(&self.digest)
    }
    pub fn encode(&self) -> String {
        format!(
            "# openstation-ota-v1 {} {} {} {} {} {} {}\n",
            self.pid,
            self.boot,
            self.version,
            self.digest,
            u8::from(self.one),
            u8::from(self.launcher),
            u8::from(self.ime)
        )
    }
    pub fn parse(text: &str) -> Option<Self> {
        let mut words = text.split_ascii_whitespace();
        if words.next()? != "#" || words.next()? != "openstation-ota-v1" {
            return None;
        }
        let parsed = Self {
            pid: words.next()?.parse().ok()?,
            boot: words.next()?.into(),
            version: words.next()?.into(),
            digest: words.next()?.into(),
            one: words.next()? == "1",
            launcher: words.next()? == "1",
            ime: words.next()? == "1",
        };
        (parsed.valid() && parsed.encode() == text).then_some(parsed)
    }

    pub fn decode(text: &str, parent: i32, boot: &str, one: bool) -> Option<Self> {
        Self::parse(text).filter(|p| p.pid == parent && p.boot == boot && p.one == one)
    }

    pub fn record(&self) -> String {
        format!("{} {}\n", self.boot, self.version)
    }

    // Hash the *exact bytes* which passed the updater's release/channel checks.
    // The local path of the executable is fixed by the installer, not the URL.
    pub fn artifact(&self, manifest: &[u8]) -> Option<(u64, String)> {
        if manifest.len() > MANIFEST_LIMIT
            || self.digest != format!("{:x}", Sha256::digest(manifest))
        {
            return None;
        }
        let doc: Value = serde_json::from_slice(manifest).ok()?;
        let remote = doc["version"].as_str()?.trim();
        let remote = remote.strip_prefix(['v', 'V']).unwrap_or(remote).trim();
        let (channel, device) = if self.one {
            ("one", "tulip-d1")
        } else {
            ("max", "yandexstation_2")
        };
        if remote != self.version
            || doc.get("channel").is_some_and(|s| s != "" && s != channel)
            || doc.get("device").is_some_and(|s| s != "" && s != device)
            || (self.launcher && !super::package::available(&doc, remote))
        {
            return None;
        }
        let exe = &doc["files"]["daemon"];
        let len = exe["size"].as_u64()?;
        let sum = exe["sha256"].as_str()?;
        ((256..=MAX_DAEMON).contains(&len) && hash(sum)).then(|| (len, sum.to_ascii_lowercase()))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    const BOOT: &str = "fc545c82-a928-4903-be35-3121de009cb3";
    const SAMPLE:&[u8]=br#"{"version":"v2.0.51","channel":"max","files":{"daemon":{"size":22025008,"sha256":"43fa65b23dbfc43008d00597989bf5c3ae04efcd494e8ba86d88379a6682f840"}}}"#;
    #[test]
    fn exact_boot_parent_channel_and_release() {
        let p = Plan::new(220, BOOT, "2.0.51", SAMPLE, false, false, true).unwrap();
        let text = p.encode();
        assert_eq!(p.record(), format!("{BOOT} 2.0.51\n"));
        assert_eq!(Plan::decode(&text, 220, BOOT, false).unwrap(), p);
        assert!(Plan::decode(&text, 221, BOOT, false).is_none());
        assert!(Plan::decode(&text, 220, "abcd", false).is_none());
        assert!(Plan::decode(&text, 220, BOOT, true).is_none());
        assert!(Plan::decode(&(text.clone() + "\n"), 220, BOOT, false).is_none());
        assert!(Plan::decode(&text.replace(" 0 0 1\n", " 0 2 1\n"), 220, BOOT, false).is_none());
        assert!(p.artifact(&[SAMPLE, b" "].concat()).is_none());
        assert!(Plan::new(220, BOOT, "2.0.51", SAMPLE, true, false, false).is_none());
        assert!(Plan::new(220, BOOT, "2.0.51", SAMPLE, false, true, false).is_none());
        assert!(Plan::new(220, BOOT, "2.0.50", SAMPLE, false, false, false).is_none());
    }
    #[test]
    fn both_android_families_require_their_own_artifacts() {
        for (one, channel, device) in [(false, "max", "yandexstation_2"), (true, "one", "tulip-d1")]
        {
            let mut doc: Value = serde_json::from_slice(SAMPLE).unwrap();
            doc["channel"] = channel.into();
            doc["device"] = device.into();
            doc["files"]["launcher"] = serde_json::json!({
                "fileName":"OpenStationLauncher.apk","size":44011315,"sha256":"9".repeat(64)
            });
            let bytes = serde_json::to_vec(&doc).unwrap();
            let manifest = bytes.as_slice();
            let version = "2.0.51";
            let p = Plan::new(380, BOOT, version, manifest, one, true, true).unwrap();
            assert!(p.artifact(manifest).is_some());
            assert!(Plan::new(380, BOOT, version, manifest, !one, true, true).is_none());
        }
    }

    #[test]
    fn version_probe_distinguishes_prefixes_linker_warnings_and_duplicate_replies() {
        assert!(exact_reply(
            b"WARNING: unsupported option\nopenstationd 2.0.50\r\n",
            "2.0.50"
        ));
        for bad in [
            b"openstationd 2.0.500".as_slice(),
            b"openstationd 2.0.5",
            b"error: openstationd 2.0.50",
            b"openstationd 2.0.50 test",
            b"openstationd 2.0.50\nopenstationd 2.0.51",
            b"openstationd 2.0.50\nopenstationd 2.0.50",
        ] {
            assert!(!exact_reply(bad, "2.0.50"));
        }
    }
}
