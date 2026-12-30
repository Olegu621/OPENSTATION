//! The daemon and the phone use exactly the same vocabulary and constraints.
//! Retain only confirmed station state. An edit describes one atomic write.
use crate::rules::{self, LIMIT, Rule};
use serde_json::{Value, json};
use std::collections::BTreeSet;

pub const ID: &str = "instant-commands";
pub const CONFLICT: &str = "Список уже изменён. Загрузите новые фразы со станции.";
pub const UNCONFIRMED: &str =
    "Станция не подтвердила изменения. Проверьте соединение и повторите попытку.";

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Book {
    pub enabled: bool,
    pub rules: Vec<Rule>,
    pub revision: String,
    pub compiled: bool,
    pub armed: BTreeSet<String>,
    pub problem: bool,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Change {
    Enable(bool),
    Replace(Vec<Rule>),
}

impl Book {
    pub fn read(data: &Value) -> Option<Self> {
        let enabled = data["enabled"].as_bool()?;
        let revision = data["revision"].as_str()?;
        let problem = data["error"].as_str().is_some_and(|s| !s.is_empty());
        if !(problem && revision.is_empty()
            || revision.len() == 16 && revision.bytes().all(|c| c.is_ascii_hexdigit()))
        {
            return None;
        }
        let rules = rules::parse(&data["rules"]).ok()?;
        let armed = data["armed"]
            .as_array()?
            .iter()
            .filter_map(Value::as_str)
            .map(str::to_owned)
            .collect();
        Some(Self {
            enabled,
            rules,
            revision: revision.to_owned(),
            compiled: data["compiled"].as_bool()?,
            armed,
            problem,
        })
    }

    pub fn waiting(&self) -> bool {
        self.enabled && !self.compiled && !self.problem && self.count() > 0
    }

    /// Accept only a readiness change. A different client's edits need
    /// explicit reload, even while we are waiting for an acoustic graph.
    pub fn adopt_ready(&mut self, next: Self) -> bool {
        if !self.waiting()
            || !next.compiled
            || next.problem
            || self.enabled != next.enabled
            || self.revision != next.revision
            || self.rules != next.rules
        {
            return false;
        }
        self.armed = next.armed;
        self.compiled = true;
        true
    }

    pub fn count(&self) -> usize {
        self.rules.iter().filter(|r| r.enabled).count()
    }
    pub fn blocked(&self, r: &Rule) -> bool {
        self.enabled && self.compiled && r.enabled && !self.armed.contains(&r.id)
    }

    pub fn next_id(&self) -> Option<String> {
        if self.rules.len() >= LIMIT {
            return None;
        }
        (1..=LIMIT)
            .map(|k| format!("user_{k}"))
            .find(|id| !self.rules.iter().any(|r| r.id == *id))
    }
    pub fn by_id(&self, id: &str) -> Option<&Rule> {
        self.rules.iter().find(|r| r.id == id)
    }

    pub fn edit(&self, id: Option<&str>, mut fields: Value) -> Result<Change, String> {
        let mut list = self.rules.iter().map(Rule::json).collect::<Vec<_>>();
        let target = match id {
            Some(id) => {
                let i = self.rules.iter().position(|r| r.id == id).ok_or(CONFLICT)?;
                fields["id"] = Value::from(id);
                list[i] = fields;
                i
            }
            None => {
                fields["id"] = Value::from(self.next_id().ok_or("Достигнут предел в 40 фраз")?);
                list.push(fields);
                list.len() - 1
            }
        };
        // Present the conflict in terms of the other phrase, even when it
        // is later in the list. Preserve the user's ordering on success.
        let updated = list.remove(target);
        list.push(updated);
        let mut checked = rules::parse(&Value::Array(list)).map_err(|why| {
            why.strip_prefix(&format!(
                "Фраза {}. ",
                self.rules.len() + usize::from(id.is_none())
            ))
            .unwrap_or(&why)
            .to_string()
        })?;
        let row = checked.pop().ok_or(CONFLICT)?;
        checked.insert(target, row);
        Ok(Change::Replace(checked))
    }
    pub fn toggle(&self, id: &str) -> Result<Change, String> {
        let row = self.by_id(id).ok_or(CONFLICT)?;
        let mut values = row.json();
        values["enabled"] = Value::Bool(!row.enabled);
        self.edit(Some(id), values)
    }
    pub fn remove(&self, id: &str) -> Result<Change, String> {
        self.by_id(id).ok_or(CONFLICT)?;
        Ok(Change::Replace(
            self.rules.iter().filter(|r| r.id != id).cloned().collect(),
        ))
    }
}

impl Change {
    pub fn restore() -> Result<Self, String> {
        rules::parse(&rules::defaults()).map(Self::Replace)
    }
    pub fn request(&self, book: &Book) -> (&'static str, Value) {
        match self {
            Self::Enable(on) => ("/api/plugins/toggle", json!({"id":ID,"enabled":on})),
            Self::Replace(r) => (
                "/api/plugins/settings",
                json!({"id":ID,"settings":{
                    "rules":rules::encode(r),"baseRevision":book.revision
                }}),
            ),
        }
    }

    pub fn confirm(&self, reply: &Value) -> Result<Book, &'static str> {
        let p = &reply["plugin"];
        if reply["ok"] != true || reply["id"] != ID || p["id"] != ID {
            return Err(UNCONFIRMED);
        }
        let book = Book::read(&p["runtime"]).ok_or(UNCONFIRMED)?;
        if p["enabled"] != book.enabled {
            return Err(CONFLICT);
        }
        match self {
            Self::Enable(on) if *on == book.enabled && reply["enabled"] == *on => Ok(book),
            Self::Replace(sent)
                if *sent == book.rules
                    && p["settings"]["rules"] == rules::encode(sent)
                    && !book.problem =>
            {
                Ok(book)
            }
            _ => Err(CONFLICT),
        }
    }
}

pub fn noun(n: usize) -> &'static str {
    if (11..=14).contains(&(n % 100)) {
        return "фраз";
    }
    match n % 10 {
        1 => "фраза",
        2..=4 => "фразы",
        _ => "фраз",
    }
}

#[cfg(test)]
mod tests;
