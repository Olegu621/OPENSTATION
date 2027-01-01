//! Fetch only public release metadata, never a user's token or device data.
use crate::summary::version_key;
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::fs;
use std::io::{Read, Write};
use std::path::PathBuf;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

const API: &str = "https://api.github.com/repos/Olegu621/OPENSTATION/releases";
const TTL: u64 = 600;
const MAX_AGE: u64 = 86400;
fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Release {
    pub version: String,
    pub downloads: [Option<u64>; 3],
    pub fetched: u64,
}
impl Release {
    pub fn fresh(&self) -> bool {
        now().checked_sub(self.fetched).is_some_and(|age| age < TTL)
    }
}

// Store only the public counters and the earliest retry time. The SSH session,
// responses from the station registry and owner-specific values never go here.
#[derive(Debug, Default, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Cache {
    last: Option<Release>,
    retry_after: u64,
}
impl Cache {
    fn path() -> Option<PathBuf> {
        let dir = PathBuf::from(std::env::var_os("LOCALAPPDATA")?);
        dir.is_absolute()
            .then(|| dir.join("OpenStation").join("downloads-v1.json"))
    }
    fn decode(bytes: &[u8], at: u64) -> Self {
        let Ok(mut view) = serde_json::from_slice::<Self>(bytes) else {
            return Self::default();
        };
        view.last = view.last.filter(|r| {
            version_key(&r.version).is_some()
                && at.checked_sub(r.fetched).is_some_and(|age| age < MAX_AGE)
        });
        if view.retry_after > at.saturating_add(86400) {
            view.retry_after = 0
        }
        view
    }
    fn load() -> Option<Self> {
        let file = fs::File::open(Self::path()?).ok()?;
        if file.metadata().ok()?.len() > 1024 {
            return None;
        }
        let mut bytes = Vec::new();
        file.take(1025).read_to_end(&mut bytes).ok()?;
        Some(Self::decode(&bytes, now()))
    }
    fn save(&self) -> Option<()> {
        let path = Self::path()?;
        fs::create_dir_all(path.parent()?).ok()?;
        let temp = path.with_extension(format!("{}.tmp", std::process::id()));
        let mut file = fs::OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(&temp)
            .ok()?;
        let written = file.write_all(&serde_json::to_vec(self).ok()?).is_ok();
        drop(file);
        if !written || fs::rename(&temp, &path).is_err() {
            let _ = fs::remove_file(temp);
            return None;
        }
        Some(())
    }
    fn defer(&mut self, at: u64, reset: Option<u64>, retry: Option<u64>) {
        let until = retry
            .map(|delay| at.saturating_add(delay))
            .into_iter()
            .chain(reset)
            .max()
            .unwrap_or(at.saturating_add(600));
        self.retry_after = until.clamp(at.saturating_add(60), at.saturating_add(86400));
    }
}

fn request(agent: &ureq::Agent, path: &str, cache: &mut Cache) -> Option<Value> {
    let mut res = agent
        .get(format!("{API}/{path}"))
        .header("User-Agent", "OpenStation-Admin/1.1")
        .header("Accept", "application/vnd.github+json")
        .header("Accept-Encoding", "identity")
        .call()
        .ok()?;
    if res.status().as_u16() != 200 {
        let number = |name: &str| {
            res.headers()
                .get(name)
                .and_then(|h| h.to_str().ok())
                .and_then(|s| s.parse::<u64>().ok())
        };
        if matches!(res.status().as_u16(), 403 | 429) {
            cache.defer(now(), number("x-ratelimit-reset"), number("retry-after"));
        }
        return None;
    }
    let content = res
        .body_mut()
        .with_config()
        .limit(2 * 1024 * 1024)
        .read_to_vec()
        .ok()?;
    serde_json::from_slice(&content).ok()
}

fn stable_tag(release: &Value) -> Option<&str> {
    if release["draft"] != false || release["prerelease"] != false {
        return None;
    }
    let version = release["tag_name"].as_str()?.strip_prefix('v')?;
    version_key(version)?;
    Some(version)
}
fn downloads(release: &Value, tag: &str, name: &str) -> Option<u64> {
    if release["tag_name"] != tag || release["draft"] != false {
        return None;
    }
    let mut assets = release["assets"]
        .as_array()?
        .iter()
        .filter(|v| v["name"] == name);
    let asset = assets.next()?;
    if assets.next().is_some() || asset["state"] != "uploaded" || asset["size"].as_u64()? == 0 {
        return None;
    }
    asset["download_count"].as_u64()
}
fn parse(main: &Value, midi: Option<&Value>) -> Option<Release> {
    let version = stable_tag(main)?;
    let tag = format!("v{version}");
    Some(Release {
        version: version.to_owned(),
        fetched: now(),
        downloads: [
            downloads(main, &tag, "openstationd"),
            downloads(main, &tag, "one-openstationd"),
            midi.and_then(|m| downloads(m, &format!("{tag}-midi"), "openstationd")),
        ],
    })
}

pub fn start() -> std::sync::mpsc::Receiver<Option<Release>> {
    let (tx, rx) = std::sync::mpsc::channel();
    let _ = std::thread::Builder::new()
        .name("release-metadata".into())
        .spawn(move || {
            let _ = tx.send(fetch());
        });
    rx
}

fn fetch() -> Option<Release> {
    let mut cache = Cache::load().unwrap_or_default();
    if cache.retry_after > now() || cache.last.as_ref().is_some_and(Release::fresh) {
        return cache.last;
    }
    if let Some(new) = refresh(&mut cache) {
        cache.last = Some(new)
    }
    let _ = cache.save();
    cache.last
}

fn refresh(cache: &mut Cache) -> Option<Release> {
    #[allow(deprecated)]
    let crypto = rustls::crypto::ring::default_provider();
    let agent: ureq::Agent = ureq::Agent::config_builder()
        .tls_config(
            ureq::tls::TlsConfig::builder()
                .unversioned_rustls_crypto_provider(crypto.into())
                .build(),
        )
        .https_only(true)
        .proxy(None)
        .max_redirects(0)
        .timeout_global(Some(Duration::from_secs(7)))
        .timeout_resolve(Some(Duration::from_secs(3)))
        .timeout_connect(Some(Duration::from_secs(4)))
        .http_status_as_error(false)
        .build()
        .into();
    let current = request(&agent, "latest", cache)?;
    let tag = stable_tag(&current)?;
    let midi = request(&agent, &format!("tags/v{tag}-midi"), cache);
    parse(&current, midi.as_ref())
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    #[test]
    fn only_recent_public_numbers_are_kept_and_retry_limits_are_observed() {
        let mut cache = Cache::default();
        cache.defer(1_000_000, Some(1_000_300), Some(520));
        assert_eq!(cache.retry_after, 1_000_520);
        cache.last = Some(Release {
            version: "2.0.50".into(),
            downloads: [Some(3), Some(0), None],
            fetched: 1_000_000,
        });
        let bytes = serde_json::to_vec(&cache).unwrap();
        assert_eq!(
            Cache::decode(&bytes, 1_000_100).last.unwrap().downloads[0],
            Some(3)
        );
        assert!(Cache::decode(&bytes, 1_100_000).last.is_none());
        assert!(Cache::decode(&bytes, 999_999).last.is_none());
        cache.last.as_mut().unwrap().version = "<img src=x>".into();
        assert!(
            Cache::decode(&serde_json::to_vec(&cache).unwrap(), 1_000_100)
                .last
                .is_none()
        );
        assert!(Cache::decode(b"{not valid", 1_000_000).last.is_none());
    }
    #[test]
    fn exact_artifacts_and_separate_beta() {
        let mut info = json!({"tag_name":"v2.0.50","draft":false,"prerelease":false,
          "assets":[{"name":"openstationd","state":"uploaded","size":800,"download_count":80},
          {"name":"one-openstationd","state":"uploaded","size":900,"download_count":0},
          {"name":"OpenStationLauncher.apk","state":"uploaded","size":400,"download_count":123}]});
        let mut midi = info.clone();
        midi["tag_name"] = "v2.0.50-midi".into();
        midi["prerelease"] = true.into();
        assert_eq!(
            parse(&info, Some(&midi)).unwrap().downloads,
            [Some(80), Some(0), Some(80)]
        );
        midi["tag_name"] = "v2.0.49-midi".into();
        assert_eq!(
            parse(&info, Some(&midi)).unwrap().downloads,
            [Some(80), Some(0), None]
        );
        info["assets"][0]["state"] = "starter".into();
        assert_eq!(parse(&info, None).unwrap().downloads, [None, Some(0), None]);
        info["tag_name"] = "v2.0.50/other".into();
        assert!(parse(&info, None).is_none());
    }
}
