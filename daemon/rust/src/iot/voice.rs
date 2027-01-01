//! Resolve one explicit request inside a single model tool call. The callback
//! can read the address book once. It can never post a control command.
use super::directory::{Cache, Match, Scope, key, valid_id};
use serde_json::Value;
use std::time::Instant;

#[derive(Debug, PartialEq)]
pub(super) enum Error {
    Invalid,
    Operation,
    Denied,
    Ambiguous,
    NotFound,
    Stale,
    Fetch,
}

#[derive(Debug, PartialEq)]
pub(super) struct Target {
    pub id: String,
    pub action: u32,
    pub value: f64,
    pub scenario: bool,
}

fn field<'a>(v: &'a Value, name: &str) -> Result<&'a str, Error> {
    match v.get(name) {
        None | Some(Value::Null) => Ok(""),
        Some(Value::String(s)) => Ok(s),
        _ => Err(Error::Invalid),
    }
}
pub(super) fn select(
    scope: &Scope<'_>,
    cache: &Cache,
    args: &[u8],
    refresh: impl FnOnce() -> bool,
) -> Result<Target, Error> {
    if args.len() > 8192 {
        return Err(Error::Invalid);
    }
    let q: Value = serde_json::from_slice(args).map_err(|_| Error::Invalid)?;
    let id = field(&q, "device_id")?;
    let scenario = field(&q, "scenario_id")?;
    let name = field(&q, "device_name")?;
    let room = field(&q, "room")?;
    let command = field(&q, "command")?;
    if !scenario.is_empty() {
        if !valid_id(scenario)
            || !id.is_empty()
            || !name.is_empty()
            || !room.is_empty()
            || !command.is_empty()
        {
            return Err(Error::Invalid);
        }
        return Ok(Target {
            id: scenario.into(),
            action: 0,
            value: 0.,
            scenario: true,
        });
    }
    let value = q["value"].as_f64().unwrap_or_default();
    let action = super::action(command.as_bytes(), value);
    if action == 0 {
        return Err(Error::Operation);
    }
    let id = match (id.is_empty(), name.is_empty()) {
        (false, true) if room.is_empty() && valid_id(id) => id.to_owned(),
        (true, false) => {
            let name = key(name).ok_or(Error::Invalid)?;
            let room = if room.is_empty() {
                None
            } else {
                Some(key(room).ok_or(Error::Invalid)?)
            };
            let find = || cache.lookup(scope, &name, room.as_deref(), Instant::now());
            let result = match find() {
                Some(Match::Multiple) => return Err(Error::Ambiguous),
                Some(m @ Match::Found(_)) => m,
                Some(Match::Unavailable) => return Err(Error::Stale),
                None | Some(Match::Missing) => {
                    if !refresh() {
                        return Err(Error::Fetch);
                    }
                    find().ok_or(Error::Stale)?
                }
            };
            match result {
                Match::Found(id) => id,
                Match::Missing => return Err(Error::NotFound),
                Match::Multiple => return Err(Error::Ambiguous),
                Match::Unavailable => return Err(Error::Stale),
            }
        }
        _ => return Err(Error::Invalid),
    };
    if !scope.allows(&id) {
        return Err(Error::Denied);
    }
    Ok(Target {
        id,
        action,
        value,
        scenario: false,
    })
}
