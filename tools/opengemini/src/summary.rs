//! Aggregate view shared by the private server and the Windows desk.
//! Nothing in the wire format contains station IDs, CSRF tokens, or network addresses.
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

pub const MODELS: [&str; 3] = ["max", "one", "midi"];

pub fn version_key(s: &str) -> Option<[u16; 3]> {
    let mut parts = s.split('.');
    let mut numbers = [0; 3];
    for n in &mut numbers {
        let v = parts.next()?;
        if !(1..=4).contains(&v.len()) || !v.bytes().all(|b| b.is_ascii_digit()) {
            return None;
        }
        *n = v.parse().ok()?;
    }
    parts.next().is_none().then_some(numbers)
}

#[derive(Default, Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Count {
    pub registrations: u32,
    pub granted: u32,
    pub online: u32,
    pub active: u32,
    pub sessions: u32,
    pub day: u32,
}

impl Count {
    pub fn add(&mut self, other: Self) {
        self.registrations += other.registrations;
        self.granted += other.granted;
        self.online += other.online;
        self.active += other.active;
        self.sessions += other.sessions;
        self.day += other.day;
    }

    fn consistent(self) -> bool {
        self.registrations <= 50_000
            && self.day <= self.registrations
            && self.online <= self.granted
            && self.granted <= self.registrations
            && self.active <= self.online
            && self.active <= self.sessions
            && self.sessions <= self.active * 6
    }
}

#[derive(Default, Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Overview {
    pub utc_seconds: u32,
    pub accepted: u64,
    pub rejected: u64,
    pub verified: u32,
    pub versions: BTreeMap<String, [Count; 3]>,
}

impl Overview {
    pub fn record(
        &mut self,
        model: &str,
        version: &str,
        granted: bool,
        online: bool,
        sessions: u32,
        recent: bool,
    ) -> Option<()> {
        let index = MODELS.iter().position(|m| *m == model)?;
        version_key(version)?;
        // During revocation, a connection may still be winding down. Do not
        // count that client as having access or as currently using the relay.
        let sessions = if granted { sessions } else { 0 };
        if sessions > 6 {
            return None;
        }
        self.versions.entry(version.to_owned()).or_default()[index].add(Count {
            registrations: 1,
            granted: granted.into(),
            online: (granted && (online || sessions > 0)).into(),
            active: (sessions > 0).into(),
            sessions,
            day: recent.into(),
        });
        Some(())
    }

    pub fn totals(&self) -> Option<[Count; 3]> {
        if self.utc_seconds >= 86_400 || self.versions.len() > 50_000 {
            return None;
        }
        let mut totals = [Count::default(); 3];
        let mut n = 0;
        for (version, row) in &self.versions {
            version_key(version)?;
            for (sum, &c) in totals.iter_mut().zip(row) {
                if !c.consistent() {
                    return None;
                }
                n += c.registrations;
                if n > 50_000 {
                    return None;
                }
                sum.add(c);
            }
        }
        (self.verified <= n).then_some(totals)
    }

    pub fn total(&self) -> Option<Count> {
        let mut sum = Count::default();
        for c in self.totals()? {
            sum.add(c)
        }
        Some(sum)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn full_release_numbers_only() {
        assert!(version_key("2.0.100") > version_key("2.0.99"));
        for bad in [
            "v2.0.1",
            "2..2",
            "1.1.1.2",
            "1.2.+3",
            "1.1.12345",
            "1.2.<",
            "0.1.0 ",
        ] {
            assert_eq!(version_key(bad), None);
        }
    }

    #[test]
    fn registrations_are_not_active_sessions() {
        let mut s = Overview::default();
        s.record("one", "2.0.50", true, false, 3, true).unwrap();
        s.record("midi", "2.0.50", true, true, 0, true).unwrap();
        s.record("one", "2.0.49", true, false, 0, false).unwrap();
        s.record("max", "2.0.49", false, true, 1, false).unwrap();
        assert_eq!(
            s.total(),
            Some(Count {
                registrations: 4,
                granted: 3,
                online: 2,
                active: 1,
                sessions: 3,
                day: 2
            })
        );
        let serialized = serde_json::to_string(&s).unwrap();
        let mut other: Overview = serde_json::from_str(&serialized).unwrap();
        assert_eq!(s, other);
        other.versions.get_mut("2.0.50").unwrap()[1].sessions = u32::MAX;
        assert!(other.totals().is_none());
        assert_eq!(s.record("bogus", "2.0.50", true, true, 0, true), None);
    }
}
