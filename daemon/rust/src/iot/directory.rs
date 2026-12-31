//! Short lived, process-local address book. Never cache live state or an
//! authorization header. A new account or permission set is a cache miss.
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

const LIFE: Duration = Duration::from_secs(60);
const MAX_ENTRIES: usize = 4096;
const MAX_NAMES: usize = 16384;
pub(super) fn valid_id(s: &str) -> bool {
    (1..=128).contains(&s.len())
        && !matches!(s, "." | "..")
        && s.bytes()
            .all(|c| c.is_ascii_alphanumeric() || b"-._".contains(&c))
}

pub(super) struct Scope<'a> {
    tag: [u8; 32],
    blocked: BTreeSet<&'a str>,
}

impl<'a> Scope<'a> {
    pub fn new(token: &[u8], blocked: &'a str) -> Option<Self> {
        if token.is_empty() || token.len() > 2048 || blocked.len() > 1024 * 1024 {
            return None;
        }
        let mut digest = Sha256::new();
        digest.update((token.len() as u32).to_le_bytes());
        digest.update(token);
        digest.update(blocked.as_bytes());
        let mut ids = BTreeSet::new();
        for id in blocked.lines() {
            if !valid_id(id) {
                return None;
            }
            ids.insert(id);
        }
        Some(Self {
            tag: digest.finalize().into(),
            blocked: ids,
        })
    }
    pub fn allows(&self, id: &str) -> bool {
        valid_id(id) && !self.blocked.contains(id)
    }
}

// Compare whole names, including multiword names. No substring, fuzzy,
// device-type or "first in the list" fallback can trigger an action.
pub(super) fn key(s: &str) -> Option<String> {
    if s.len() > 512 || s.chars().any(|c| c.is_control() && !c.is_whitespace()) {
        return None;
    }
    let folded = s
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
        .to_lowercase()
        .replace('ё', "е");
    (!folded.is_empty()).then_some(folded)
}

#[derive(Default)]
pub(super) struct Directory {
    by_name: BTreeMap<String, Vec<usize>>,
    devices: Vec<(String, Option<String>)>,
    names: usize,
    incomplete: bool,
}

#[derive(Debug, PartialEq, Eq)]
pub(super) enum Match {
    Found(String),
    Multiple,
    Missing,
    Unavailable,
}

impl Directory {
    pub fn add<'a>(&mut self, id: &str, room: &str, names: impl Iterator<Item = &'a str>) {
        if self.devices.len() >= MAX_ENTRIES {
            self.incomplete = true;
            return;
        }
        let idx = self.devices.len();
        self.devices.push((id.to_owned(), key(room)));
        for name in names {
            let Some(name) = key(name) else { continue };
            if self.names >= MAX_NAMES {
                // Refuse the entire index. Truncating it could hide a second match.
                self.incomplete = true;
                return;
            }
            let ids = self.by_name.entry(name).or_default();
            if ids.last() != Some(&idx) {
                ids.push(idx);
                self.names += 1;
            }
        }
    }

    fn find(&self, name: &str, room: Option<&str>) -> Match {
        if self.incomplete {
            return Match::Unavailable;
        }
        let mut found = None;
        for &idx in self.by_name.get(name).into_iter().flatten() {
            let (id, location) = &self.devices[idx];
            if room.is_some() && room != location.as_deref() {
                continue;
            }
            if found.is_some_and(|prior| prior != id) {
                return Match::Multiple;
            }
            found = Some(id);
        }
        found.cloned().map_or(Match::Missing, Match::Found)
    }
}

struct Snapshot {
    tag: [u8; 32],
    at: Instant,
    directory: Arc<Directory>,
}

#[derive(Default)]
struct State {
    ticket: u64,
    data: Option<Snapshot>,
}
#[derive(Default)]
pub(super) struct Cache(Mutex<State>);

impl Cache {
    pub const fn new() -> Self {
        Self(Mutex::new(State {
            ticket: 0,
            data: None,
        }))
    }

    pub fn publish(
        &self,
        ticket: u64,
        scope: &Scope<'_>,
        directory: Option<Directory>,
        at: Instant,
    ) {
        let data = directory.map(|d| Snapshot {
            tag: scope.tag,
            at,
            directory: Arc::new(d),
        });
        let mut state = self.0.lock().unwrap_or_else(|e| e.into_inner());
        if ticket <= state.ticket {
            return;
        }
        state.ticket = ticket;
        let old = std::mem::replace(&mut state.data, data);
        drop(state);
        drop(old);
    }

    pub fn lookup(
        &self,
        scope: &Scope<'_>,
        name: &str,
        room: Option<&str>,
        now: Instant,
    ) -> Option<Match> {
        let directory = {
            let mut state = self.0.lock().unwrap_or_else(|e| e.into_inner());
            let snapshot = state.data.as_ref()?;
            if now.saturating_duration_since(snapshot.at) >= LIFE {
                let old = state.data.take();
                drop(state);
                drop(old);
                return None;
            }
            if snapshot.tag != scope.tag {
                return None;
            }
            Arc::clone(&snapshot.directory)
        };
        Some(directory.find(name, room))
    }
}
