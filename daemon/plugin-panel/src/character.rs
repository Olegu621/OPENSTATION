//! Drafts belong to one visible card. Each POST contains only the dials
//! touched since the last confirmed write. Edits made in flight stay pending.
#[path = "../../rust/src/persona/dials.rs"]
mod dials;
pub mod portraits;
pub use dials::{DIALS, percent};

pub type Values = [u8; DIALS.len()];
pub type Patch = [Option<u8>; DIALS.len()];

#[derive(Default)]
pub struct Draft {
    pub values: Values,
    confirmed: Values,
    pending: Patch,
    busy: bool,
    failed: bool,
}

impl Draft {
    pub fn from(values: Values) -> Self {
        Self {
            values,
            confirmed: values,
            ..Self::default()
        }
    }

    pub fn edit(&mut self, field: usize, level: f64) {
        let Some(value) = self.values.get_mut(field) else {
            return;
        };
        *value = percent(level);
        self.pending[field] =
            (self.failed || self.busy || self.confirmed[field] != *value).then_some(*value);
    }

    pub fn reset(&mut self) {
        for i in 0..DIALS.len() {
            self.edit(i, 0.0);
        }
    }

    pub fn saving(&self) -> bool {
        self.busy
    }

    pub fn changed(&self) -> bool {
        self.busy || self.pending.iter().any(Option::is_some)
    }

    pub fn begin(&mut self) -> Option<Patch> {
        if self.busy || !self.changed() {
            return None;
        }
        self.busy = true;
        self.failed = false;
        Some(std::mem::take(&mut self.pending))
    }

    // Ack only fields in the request, never install an older server snapshot
    // over a newer local edit. A timeout may happen after a committed write,
    // so an explicit retry resends even a return to the previous value.
    pub fn finish(&mut self, sent: Patch, ok: bool) {
        self.busy = false;
        self.failed = !ok;
        for (i, sent) in sent.into_iter().enumerate() {
            if let Some(sent) = sent {
                if ok {
                    self.confirmed[i] = sent;
                    self.pending[i] = self.pending[i].filter(|v| *v != sent);
                } else {
                    self.pending[i] = Some(self.values[i]);
                }
            }
        }
    }
}

pub fn trigger_label(phrase: Option<&str>) -> String {
    match phrase.map(str::trim) {
        Some("") => "Отклик на имя выключен".to_owned(),
        Some(name) => format!("Скажите «{name}»"),
        None => "Проверяем слово активации…".to_owned(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn only_edited_fields_cross_the_wire() {
        let mut d = Draft::from([0, 5, 27, 6, 0]);
        d.edit(1, 5.);
        d.edit(7, 100.);
        assert!(!d.changed());
        d.edit(2, 104.);
        let first = d.begin().unwrap();
        assert_eq!(first, [None, None, Some(100), None, None]);
        d.edit(2, 15.);
        d.edit(1, 32.);
        d.edit(2, 27.);
        assert!(d.begin().is_none());
        d.finish(first, true);
        let second = d.begin().unwrap();
        assert_eq!(second, [None, Some(32), Some(27), None, None]);
        d.finish(second, true);
        assert!(!d.changed());
        assert_eq!(d.values, [0, 32, 27, 6, 0]);
    }

    #[test]
    fn failures_coalesce_without_forgetting_user_intent() {
        let mut d = Draft::from([5; 5]);
        d.edit(1, 35.);
        let first = d.begin().unwrap();
        d.edit(1, 78.);
        d.edit(2, 2.);
        d.finish(first, false);
        d.edit(1, 5.);
        let retry = d.begin().unwrap();
        assert_eq!(retry, [None, Some(5), Some(2), None, None]);
        d.finish(retry, true);
        assert!(!d.changed());
    }

    #[test]
    fn reset_is_one_request_and_survives_a_slow_ack() {
        let mut d = Draft::from([7; 5]);
        d.edit(0, 40.);
        let first = d.begin().unwrap();
        d.reset();
        assert!(d.saving());
        d.finish(first, true);
        let reset = d.begin().unwrap();
        assert_eq!(reset, [Some(0); 5]);
        d.edit(4, 17.8);
        d.finish(reset, true);
        assert_eq!(d.begin().unwrap(), [None, None, None, None, Some(18)]);
    }

    #[test]
    fn activation_label_never_guesses_from_the_character_name() {
        assert_eq!(trigger_label(Some("Джарвис")), "Скажите «Джарвис»");
        assert!(trigger_label(Some("")).ends_with("выключен"));
        assert!(!trigger_label(None).contains("Алиса"));
    }
}
