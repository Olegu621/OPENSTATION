//! Only the fingerprint of the authenticated client public key identifies a station.
//! Model and version are untrusted display metadata. Automatic enrollment
//! grants Gemini transport only. Only the owner can verify or reinstate a key.

use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::time::{Instant, SystemTime, UNIX_EPOCH};

const ACTIVE_LIMIT: u8 = 6;
const APPROVED_LIMIT: usize = 20_000;
const AUTO_LIMIT: usize = 20_000;
const PENDING_LIMIT: usize = 1_500;
// Keep space for revocations. Revoking a known key must always be possible.
const RECORD_LIMIT: usize = APPROVED_LIMIT + PENDING_LIMIT + 20_000;
const NEW_PER_MINUTE: usize = 60;
const PENDING_TTL: u64 = 7 * 86_400;
const ONLINE_TTL: u64 = 7 * 60;
const MAX_FILE_BYTES: u64 = 16 * 1024 * 1024;

fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs()
}

fn valid(id: &str, model: &str, version: &str) -> bool {
    id.len() == 64
        && id.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
        && matches!(model, "max" | "one" | "midi")
        && version.len() <= 14
        && version.split('.').count() == 3
        && version
            .split('.')
            .all(|s| (1..=4).contains(&s.len()) && s.bytes().all(|b| b.is_ascii_digit()))
}

#[derive(Clone)]
struct Station {
    model: String,
    version: String,
    first: u64,
    last: u64,
    connections: u64,
    active: u8,
    confirmed: bool,
    state: &'static str,
}

#[derive(Clone)]
struct Data {
    stations: BTreeMap<String, Station>,
    accepted: u64,
    rejected: u64,
    pending: usize,
    auto_enroll: bool,
    automatic: usize,
    window: Instant,
    arrivals: usize,
    dirty: bool,
}

impl Data {
    fn empty() -> Self {
        Self {
            stations: BTreeMap::new(),
            accepted: 0,
            rejected: 0,
            pending: 0,
            auto_enroll: false,
            automatic: 0,
            window: Instant::now(),
            arrivals: 0,
            dirty: false,
        }
    }

    fn decode(value: Value) -> Option<Self> {
        if value.as_object()?.len() != 4 || value["format"] != 1 {
            return None;
        }
        let rows = value["stations"].as_array()?;
        if rows.len() > RECORD_LIMIT {
            return None;
        }
        let mut data = Self::empty();
        data.rejected = value["rejected"].as_u64()?;
        let mut approved = 0;
        for row in rows {
            let id = row["id"].as_str()?;
            let model = row["model"].as_str()?;
            let version = row["version"].as_str()?;
            let first = row["first"].as_u64()?;
            let last = row["last"].as_u64()?;
            let connections = row["connections"].as_u64()?;
            let confirmed = match row.get("confirmed") {
                Some(flag) if row.as_object()?.len() == 8 => flag.as_bool()?,
                None if row.as_object()?.len() == 7 => {
                    row["state"] == "approved" || connections > 0
                }
                _ => return None,
            };
            if !valid(id, model, version) || first > last {
                return None;
            }
            let state = match row["state"].as_str()? {
                "pending" if !confirmed && connections == 0 => {
                    data.pending += 1;
                    "pending"
                }
                "automatic" if !confirmed => {
                    data.automatic += 1;
                    "automatic"
                }
                "approved" if confirmed => {
                    approved += 1;
                    "approved"
                }
                "revoked" => "revoked",
                _ => return None,
            };
            let station = Station {
                model: model.into(),
                version: version.into(),
                first,
                last,
                connections,
                confirmed,
                active: 0,
                state,
            };
            if data.stations.insert(id.into(), station).is_some() {
                return None;
            }
            data.accepted = data.accepted.saturating_add(connections);
        }
        (data.accepted == value["accepted"].as_u64()?
            && approved <= APPROVED_LIMIT
            && data.automatic <= AUTO_LIMIT
            && data.pending <= PENDING_LIMIT)
            .then_some(data)
    }

    fn encode(&self, snapshot_time: Option<u64>) -> Value {
        let mut out = json!({"accepted": self.accepted, "rejected": self.rejected});
        if let Some(ts) = snapshot_time {
            out["now"] = ts.into();
            out["online_ttl"] = ONLINE_TTL.into();
            out["auto_enroll"] = self.auto_enroll.into();
        } else {
            out["format"] = 1.into();
        }
        out["stations"] = Value::Array(
            self.stations
                .iter()
                .map(|(id, s)| {
                    let mut row = json!({
                        "id": id, "model": s.model, "version": s.version, "state": s.state,
                        "first": s.first, "last": s.last, "connections": s.connections,
                        "confirmed": s.confirmed,
                    });
                    if let Some(ts) = snapshot_time {
                        row["active"] = s.active.into();
                        row["online"] = (s.active > 0 || ts.abs_diff(s.last) <= ONLINE_TTL).into();
                    }
                    row
                })
                .collect(),
        );
        out
    }

    fn expire(&mut self, ts: u64) {
        if self.pending > 0 {
            let before = self.stations.len();
            self.stations
                .retain(|_, s| s.state != "pending" || ts.saturating_sub(s.last) < PENDING_TTL);
            self.pending -= before - self.stations.len();
            self.dirty |= before != self.stations.len();
        }
    }

    fn visit(&mut self, id: &str, model: &str, version: &str, connect: bool) -> &'static str {
        if !valid(id, model, version) {
            return "denied";
        }
        let ts = now();
        if !self.stations.contains_key(id) {
            if self.window.elapsed().as_secs() >= 60 {
                self.window = Instant::now();
                self.arrivals = 0;
            }
            if self.arrivals >= NEW_PER_MINUTE
                || (!self.auto_enroll && self.pending >= PENDING_LIMIT)
                || (self.auto_enroll && self.automatic >= AUTO_LIMIT)
                || self.stations.len() >= RECORD_LIMIT
            {
                return "busy";
            }
            self.arrivals += 1;
            let state = if self.auto_enroll {
                self.automatic += 1;
                "automatic"
            } else {
                self.pending += 1;
                "pending"
            };
            self.stations.insert(
                id.into(),
                Station {
                    model: model.into(),
                    version: version.into(),
                    first: ts,
                    last: ts,
                    connections: 0,
                    confirmed: false,
                    active: 0,
                    state,
                },
            );
        }
        self.dirty = true;
        let s = self.stations.get_mut(id).unwrap();
        // Upgrade outstanding requests on the next authenticated visit.
        // Never promote a revoked key, even if it reports another model.
        if self.auto_enroll && s.state == "pending" {
            if self.automatic >= AUTO_LIMIT {
                return "busy";
            }
            self.pending -= 1;
            self.automatic += 1;
            s.state = "automatic";
        }
        s.last = s.last.max(ts);
        model.clone_into(&mut s.model);
        version.clone_into(&mut s.version);
        if connect && matches!(s.state, "approved" | "automatic") {
            if s.active >= ACTIVE_LIMIT {
                return "busy";
            }
            s.active += 1;
            s.connections = s.connections.saturating_add(1);
            self.accepted = self.accepted.saturating_add(1);
        }
        s.state
    }

    fn change(&mut self, id: &str, state: &'static str) {
        let s = self.stations.get_mut(id).unwrap();
        if s.state == "pending" {
            self.pending -= 1;
        } else if s.state == "automatic" {
            self.automatic -= 1;
        }
        s.confirmed |= state == "approved";
        s.state = state;
    }
}

pub struct Registry {
    path: PathBuf,
    data: Mutex<Data>,
    // Serialize disk commits without blocking live connection checks on fsync.
    writer: Mutex<()>,
}

impl Registry {
    pub fn new(path: PathBuf, auto_enroll: bool) -> io::Result<Self> {
        let mut data = match fs::symlink_metadata(&path) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => Data::empty(),
            Err(e) => return Err(e),
            Ok(meta) => {
                if !meta.is_file() || meta.len() > MAX_FILE_BYTES {
                    return Err(io::Error::other("invalid registry file"));
                }
                #[cfg(unix)]
                {
                    use std::os::unix::fs::PermissionsExt;
                    if meta.permissions().mode() & 0o077 != 0 {
                        return Err(io::Error::other("registry file must be private"));
                    }
                }
                let reader = io::BufReader::new(File::open(&path)?.take(MAX_FILE_BYTES));
                let value = serde_json::from_reader(reader)?;
                Data::decode(value)
                    .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidData, "invalid registry"))?
            }
        };
        data.expire(now());
        data.auto_enroll = auto_enroll;
        Ok(Self {
            path,
            data: Mutex::new(data),
            writer: Mutex::new(()),
        })
    }

    pub fn visit(&self, id: &str, model: &str, version: &str, connect: bool) -> &'static str {
        let mut data = self.data.lock().unwrap();
        let result = data.visit(id, model, version, connect);
        if connect && !matches!(result, "approved" | "automatic") {
            data.rejected = data.rejected.saturating_add(1);
            data.dirty = true;
        }
        result
    }

    pub fn finish(&self, id: &str) {
        let mut data = self.data.lock().unwrap();
        if let Some(s) = data.stations.get_mut(id) {
            s.active = s.active.saturating_sub(1);
        }
    }

    pub fn admitted(&self, id: &str) -> bool {
        self.data
            .lock()
            .unwrap()
            .stations
            .get(id)
            .is_some_and(|s| matches!(s.state, "approved" | "automatic"))
    }

    pub fn snapshot(&self) -> Value {
        let copy = self.data.lock().unwrap().clone();
        copy.encode(Some(now()))
    }

    pub fn overview(&self) -> Option<crate::summary::Overview> {
        let data = self.data.lock().unwrap().clone();
        let ts = now();
        let mut summary = crate::summary::Overview {
            utc_seconds: (ts % 86_400) as u32,
            accepted: data.accepted,
            rejected: data.rejected,
            ..Default::default()
        };
        for s in data.stations.values() {
            summary.verified += u32::from(s.confirmed);
            summary.record(
                &s.model,
                &s.version,
                matches!(s.state, "automatic" | "approved"),
                ts.abs_diff(s.last) <= ONLINE_TTL,
                s.active.into(),
                ts.checked_sub(s.first).is_some_and(|age| age < 86_400),
            )?;
        }
        (summary.total()?.registrations as usize == data.stations.len()).then_some(summary)
    }

    pub fn set(&self, id: &str, approve: bool) -> bool {
        self.commit(Some((id, approve))).is_ok()
    }

    pub fn flush(&self) -> io::Result<()> {
        self.commit(None)
    }

    fn commit(&self, decision: Option<(&str, bool)>) -> io::Result<()> {
        let _writer = self.writer.lock().unwrap();
        let mut data = self.data.lock().unwrap();
        data.expire(now());
        if let Some((id, approve)) = decision {
            let s = data
                .stations
                .get(id)
                .ok_or_else(|| io::Error::other("unknown station"))?;
            if approve && s.state != "approved" {
                if (s.state == "revoked" && s.active != 0)
                    || data
                        .stations
                        .values()
                        .filter(|s| s.state == "approved")
                        .count()
                        >= APPROVED_LIMIT
                {
                    return Err(io::Error::other("cannot approve station"));
                }
            } else if !approve {
                // Deny even when persistence fails. A later flush will retry.
                data.change(id, "revoked");
            }
        } else if !data.dirty {
            return Ok(());
        }
        data.dirty = false;
        let mut copy = data.clone();
        drop(data);
        if let Some((id, true)) = decision {
            copy.change(id, "approved");
        }
        if let Err(e) = write_atomic(&self.path, &copy.encode(None)) {
            self.data.lock().unwrap().dirty = true;
            return Err(e);
        }
        // Never expose a new approval before the durable commit succeeds.
        if let Some((id, true)) = decision {
            self.data.lock().unwrap().change(id, "approved");
        }
        Ok(())
    }
}

fn write_atomic(path: &Path, value: &Value) -> io::Result<()> {
    let parent = path
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    let mut options = OpenOptions::new();
    options.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.mode(0o600);
    }
    let stamp = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_nanos();
    let temp = parent.join(format!(".registry-{}-{stamp}.tmp", std::process::id()));
    let mut file = options.open(&temp)?;
    let result = (|| {
        file.write_all(&serde_json::to_vec(value)?)?;
        file.sync_all()?;
        drop(file);
        fs::rename(&temp, path)?;
        #[cfg(unix)]
        File::open(parent)?.sync_all()?;
        Ok(())
    })();
    if result.is_err() {
        let _ = fs::remove_file(&temp);
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    const ID: &str = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    struct Temp(PathBuf);

    impl Temp {
        fn new() -> Self {
            static NEXT: AtomicUsize = AtomicUsize::new(0);
            let path = std::env::temp_dir().join(format!(
                "opengemini-test-{}-{}-{}",
                std::process::id(),
                now(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir(&path).unwrap();
            Self(path.join("registry.json"))
        }

        fn open(&self) -> Registry {
            Registry::new(self.0.clone(), false).unwrap()
        }
    }

    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = fs::remove_file(&self.0);
            let _ = fs::remove_dir(self.0.parent().unwrap());
        }
    }

    #[test]
    fn overview_keeps_only_last_version_and_no_identifiers() {
        let temp = Temp::new();
        let reg = Registry::new(temp.0.clone(), true).unwrap();
        assert_eq!(reg.visit(ID, "one", "2.0.49", true), "automatic");
        assert_eq!(reg.visit(ID, "one", "2.0.50", true), "automatic");
        let stats = reg.overview().unwrap();
        let total = stats.total().unwrap();
        assert_eq!(
            (total.registrations, total.active, total.sessions, total.day),
            (1, 1, 2, 1)
        );
        assert!(!stats.versions.contains_key("2.0.49"));
        let out = serde_json::to_string(&stats).unwrap();
        assert!(!out.contains(ID) && !out.contains("csrf"));
        assert!(reg.set(ID, false));
        let revoked = reg.overview().unwrap().total().unwrap();
        assert_eq!(
            (revoked.registrations, revoked.online, revoked.sessions),
            (1, 0, 0)
        );
    }

    #[test]
    fn new_keys_connect_without_manual_confirmation_and_revocations_persist() {
        let file = Temp::new();
        let open = || Registry::new(file.0.clone(), true).unwrap();
        {
            let reg = open();
            for (n, model) in ["max", "midi", "one"].iter().enumerate() {
                let id = format!("{n:064x}");
                assert_eq!(reg.visit(&id, model, "2.0.49", true), "automatic");
                assert!(reg.admitted(&id));
                assert_eq!(reg.visit(&id, model, "2.0.50", false), "automatic");
                reg.finish(&id);
            }
            assert_eq!(reg.snapshot()["rejected"], 0);
            assert_eq!(reg.snapshot()["accepted"], 3);
            reg.flush().unwrap();
        }
        let reg = open();
        let id = "0".repeat(64);
        assert_eq!(reg.snapshot()["stations"][0]["confirmed"], false);
        assert_eq!(reg.visit(&id, "max", "2.0.50", true), "automatic");
        assert!(reg.set(&id, false));
        assert!(!reg.admitted(&id));
        assert!(!reg.set(&id, true));
        reg.finish(&id);
        let reg = open();
        assert_eq!(reg.visit(&id, "one", "2.0.50", true), "revoked");
        assert_eq!(reg.snapshot()["rejected"], 1);
        assert_eq!(reg.snapshot()["stations"][0]["confirmed"], false);
        assert_eq!(reg.data.lock().unwrap().automatic, 2);
        assert!(reg.set(&id, true));
        assert!(open().admitted(&id));
    }

    #[test]
    fn pending_upgrades_once_and_owner_can_confirm_during_playback() {
        let file = Temp::new();
        let old = file.open();
        assert_eq!(old.visit(ID, "one", "2.0.49", false), "pending");
        old.flush().unwrap();
        let reg = Registry::new(file.0.clone(), true).unwrap();
        assert_eq!(reg.visit(ID, "one", "2.0.49", true), "automatic");
        assert_eq!(reg.data.lock().unwrap().pending, 0);
        assert_eq!(reg.data.lock().unwrap().automatic, 1);
        assert!(reg.set(ID, true));
        assert_eq!(reg.data.lock().unwrap().automatic, 0);
        assert_eq!(reg.snapshot()["stations"][0]["active"], 1);
        assert_eq!(file.open().snapshot()["stations"][0]["confirmed"], true);
        reg.finish(ID);
    }

    #[test]
    fn automatic_clients_keep_connection_and_admission_limits() {
        let mut data = Data::empty();
        data.auto_enroll = true;
        for _ in 0..ACTIVE_LIMIT {
            assert_eq!(data.visit(ID, "max", "2.0.49", true), "automatic");
        }
        assert_eq!(data.visit(ID, "max", "2.0.49", true), "busy");
        data.automatic = AUTO_LIMIT;
        assert_eq!(data.visit(&"a".repeat(64), "midi", "2.0.49", false), "busy");
        assert_eq!(data.visit(ID, "max", "2.0.49", false), "automatic");
        assert_eq!(data.stations.len(), 1);
    }

    #[test]
    fn only_owner_can_approve_a_known_fingerprint() {
        let file = Temp::new();
        let reg = file.open();
        assert!(!reg.set(ID, true));
        assert_eq!(reg.visit(ID, "max", "2.0.49", false), "pending");
        assert_eq!(reg.visit(ID, "max", "2.0.49", true), "pending");
        assert!(!reg.admitted(ID));
        assert!(reg.set(ID, true));
        assert!(file.open().admitted(ID));
        assert_eq!(reg.visit(&"a".repeat(64), "max", "2.0.49", true), "pending");
        assert_eq!(reg.visit(ID, "max", "2.0.50", false), "approved");
        assert_eq!(reg.visit(ID, "max", "2.0.50", true), "approved");
        reg.flush().unwrap();
        let saved = file.open().snapshot();
        assert_eq!(saved["accepted"], 1);
        assert_eq!(saved["rejected"], 2);
        assert_eq!(saved["stations"][0]["connections"], 1);
        assert_eq!(saved["stations"][0]["active"], 0);
        assert_eq!(saved["stations"][0]["version"], "2.0.50");
        assert!(reg.set(ID, false));
        assert!(!reg.admitted(ID));
        assert!(!reg.set(ID, true)); // wait for the old session to close
        reg.finish(ID);
        assert_eq!(file.open().visit(ID, "max", "2.0.50", true), "revoked");
        let rows = file.open().snapshot();
        assert_eq!(rows["stations"][0]["confirmed"], true);
        assert_eq!(rows["stations"][1]["confirmed"], false);
        assert!(reg.set(ID, true));
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            assert_eq!(
                fs::metadata(&file.0).unwrap().permissions().mode() & 0o777,
                0o600
            );
        }
    }

    #[test]
    fn limit_is_atomic_and_heartbeats_do_not_consume_slots() {
        let file = Temp::new();
        let reg = file.open();
        reg.visit(ID, "midi", "2.0.49", false);
        assert!(reg.set(ID, true));
        std::thread::scope(|scope| {
            for _ in 0..24 {
                scope.spawn(|| {
                    assert!(matches!(
                        reg.visit(ID, "midi", "2.0.49", true),
                        "approved" | "busy"
                    ))
                });
            }
        });
        assert_eq!(reg.visit(ID, "midi", "2.0.49", false), "approved");
        let snapshot = reg.snapshot();
        assert_eq!(snapshot["stations"][0]["active"], 6);
        assert_eq!(snapshot["accepted"], 6);
        assert_eq!(snapshot["rejected"], 18);
        reg.finish(ID);
        assert_eq!(reg.visit(ID, "midi", "2.0.49", true), "approved");
        reg.data.lock().unwrap().stations.get_mut(ID).unwrap().last = now() - ONLINE_TTL - 1;
        assert_eq!(reg.snapshot()["stations"][0]["online"], true);
        for _ in 0..7 {
            reg.finish(ID);
        }
        assert_eq!(reg.snapshot()["stations"][0]["online"], false);
        reg.visit(ID, "midi", "2.0.49", false);
        assert_eq!(reg.snapshot()["stations"][0]["online"], true);
    }

    #[test]
    fn failed_writes_cannot_grant_access_or_delay_revocation() {
        let file = Temp::new();
        let reg = file.open();
        reg.visit(ID, "one", "2.0.49", false);
        fs::create_dir(&file.0).unwrap();
        assert!(!reg.set(ID, true));
        assert!(!reg.admitted(ID));
        fs::remove_dir(&file.0).unwrap();
        assert!(reg.set(ID, true));
        fs::remove_file(&file.0).unwrap();
        fs::create_dir(&file.0).unwrap();
        assert!(!reg.set(ID, false));
        assert!(!reg.admitted(ID));
        fs::remove_dir(&file.0).unwrap();
        reg.flush().unwrap();
        assert_eq!(file.open().snapshot()["stations"][0]["state"], "revoked");
    }

    #[test]
    fn invalid_metadata_and_corrupt_state_are_rejected() {
        let file = Temp::new();
        let reg = file.open();
        for (id, model, version) in [
            ("bad", "one", "2.0.49"),
            (ID, "serial", "2.0.49"),
            (ID, "one", "127.0.0.1"),
            (ID, "one", "2.0.49?key=test"),
            (ID, "one", "aa:bb:cc:dd:ee:ff"),
        ] {
            assert_eq!(reg.visit(id, model, version, false), "denied");
        }
        assert_eq!(reg.snapshot()["stations"], json!([]));
        reg.visit(ID, "one", "2.0.49", false);
        reg.flush().unwrap();
        let mut disk: Value = serde_json::from_slice(&fs::read(&file.0).unwrap()).unwrap();
        assert_eq!(disk["stations"][0].as_object().unwrap().len(), 8);
        assert_eq!(disk["stations"][0]["confirmed"], false);
        let row = disk["stations"][0].clone();
        disk["stations"][0]["state"] = "allow".into();
        assert!(Data::decode(disk.clone()).is_none());
        disk["stations"] = json!([row, row]);
        assert!(Data::decode(disk).is_none());
        fs::write(&file.0, b"{").unwrap();
        assert!(Registry::new(file.0.clone(), true).is_err());
    }

    #[test]
    fn flood_limits_only_apply_to_new_keys_and_stale_pending_rows_expire() {
        let mut data = Data::empty();
        for i in 0..PENDING_LIMIT {
            if i % NEW_PER_MINUTE == 0 {
                data.window -= std::time::Duration::from_secs(60);
            }
            assert_eq!(
                data.visit(&format!("{i:064x}"), "one", "2.0.49", false),
                "pending"
            );
            if i + 1 == NEW_PER_MINUTE {
                assert_eq!(data.visit(ID, "max", "2.0.49", false), "busy");
            }
        }
        data.window -= std::time::Duration::from_secs(60);
        assert_eq!(data.visit(ID, "max", "2.0.49", false), "busy");
        assert_eq!(
            data.visit(&"0".repeat(64), "one", "2.0.49", false),
            "pending"
        );
        data.change(&"0".repeat(64), "revoked");
        data.change(&format!("{:064x}", 1), "approved");
        data.expire(now() + PENDING_TTL);
        assert_eq!(data.stations.len(), 2);
        assert_eq!(data.pending, 0);
        assert_eq!(data.visit(ID, "max", "2.0.49", false), "pending");
    }
}
