//! State for the ChatGPT settings panel. A refresh never persists settings.
//! The displayed model is controlled by the live form until a save completes.
use crate::models;
use serde_json::Value;

pub type Options = Vec<(String, String)>;

#[derive(Default)]
pub struct Picker {
    account: String,
    generation: Option<u64>,
    revision: u64,
    busy: Option<u64>,
    next_ms: u64,
    loaded: bool,
    failed: bool,
    pub items: Vec<String>,
}

impl Picker {
    pub fn account(&mut self, account: String, generation: Option<u64>) -> bool {
        if self.account == account && self.generation == generation {
            return false;
        }
        *self = Self {
            account,
            generation,
            revision: self.revision.wrapping_add(1),
            ..Self::default()
        };
        true
    }

    pub fn begin(&mut self, now: u64, visible: bool) -> Option<u64> {
        if self.account.is_empty() || !visible || self.busy.is_some() || now < self.next_ms {
            return None;
        }
        self.revision = self.revision.wrapping_add(1);
        self.busy = Some(self.revision);
        self.busy
    }

    pub fn complete(&mut self, ticket: u64, now: u64, response: &Value) -> bool {
        if self.busy != Some(ticket) {
            return false;
        }
        self.busy = None;
        let same_generation =
            self.generation.is_none() || self.generation == response["catalogGeneration"].as_u64();
        let mut ids = Vec::new();
        if let Some(rows) = response["models"].as_array().filter(|_| same_generation) {
            for id in rows.iter().take(128).filter_map(Value::as_str) {
                if models::text_model(id) && !ids.iter().any(|s| s == id) {
                    ids.push(id.to_owned());
                }
            }
        }
        self.failed = ids.is_empty();
        if !self.failed {
            self.items = ids;
            self.loaded = true;
        }
        self.next_ms = now.saturating_add(if self.failed { 60_000 } else { 1_800_000 });
        true
    }

    pub fn hint(&self) -> String {
        if self.busy.is_some() {
            "Получаем список из ChatGPT…".into()
        } else if self.failed && self.loaded {
            "Не удалось обновить список. Показаны последние доступные модели.".into()
        } else if self.failed {
            "Каталог аккаунта недоступен. Показан встроенный список.".into()
        } else if self.loaded {
            format!("Из вашего аккаунта ChatGPT · {}", self.items.len())
        } else {
            "Встроенный список моделей".into()
        }
    }
}

pub fn with_saved(mut list: Options, selected: &str) -> Options {
    if !selected.is_empty() && selected.len() <= 64 && !list.iter().any(|(id, _)| id == selected) {
        list.insert(0, (selected.to_owned(), format!("{selected} (сохранено)")));
    }
    list
}

pub fn realtime(ids: &[String], now_ms: u64) -> Options {
    // OpenAI's published retirement dates, in UTC. Keep an existing
    // installation's saved choice through with_saved, even after expiry.
    const JAN_20_2027: u64 = 1_800_403_200_000;
    const JUN_01_2027: u64 = 1_811_808_000_000;
    let mut list = Vec::new();
    for id in ids {
        let s = id.as_str();
        if !models::oauth_voice(s)
            || s == "gpt-live-1.1-codex"
            || list.iter().any(|(key, _)| key == s)
        {
            continue;
        }
        let deadline = if models::LEGACY.contains(&s) {
            Some((JAN_20_2027, "20.01.2027"))
        } else if s == "gpt-realtime-2" {
            Some((JUN_01_2027, "01.06.2027"))
        } else {
            None
        };
        let label = match deadline {
            None if s == models::LIVE => "GPT-Live-1.2 · ChatGPT (экспериментально)".into(),
            Some((end, _)) if now_ms >= end => continue,
            Some((_, date)) => format!("{s} · до {date}"),
            None => id.clone(),
        };
        list.push((id.clone(), label));
    }
    list
}

pub fn voices(live: bool, api: &Options, desired: &str) -> (Options, String) {
    if live {
        let rows = models::LIVE_VOICES
            .iter()
            .map(|(id, label, _)| (id.to_string(), label.to_string()))
            .collect();
        return (rows, models::live_voice(desired).to_owned());
    }
    let selected = if api.iter().any(|(id, _)| id == desired) {
        desired
    } else if api.iter().any(|(id, _)| id == "marin") {
        "marin"
    } else {
        api.first().map_or("", |row| row.0.as_str())
    };
    (api.clone(), selected.to_owned())
}

pub fn save_ok(routing: &str, fields: &[(String, String)]) -> bool {
    routing != "chatgpt_oauth"
        || fields
            .iter()
            .all(|(sent, saved)| sent.is_empty() || sent == saved)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn subscription_live_has_its_own_voice_list_and_roundtrips_every_id() {
        let api = vec![
            ("marin".into(), "Marin".into()),
            ("ash".into(), "Ash".into()),
        ];
        let (live, default) = voices(true, &api, "ash");
        assert_eq!(default, "cove");
        assert_eq!(live.len(), 9);
        for (id, _) in &live {
            assert_eq!(voices(true, &api, id).1, *id);
            assert_eq!(voices(false, &api, id), (api.clone(), "marin".to_owned()));
        }
        assert_eq!(voices(false, &api, "ash").1, "ash");
    }

    #[test]
    fn in_flight_result_cannot_replace_the_new_account() {
        let mut p = Picker::default();
        assert_eq!(p.begin(0, true), None);
        assert!(p.account("a".to_owned(), Some(4)));
        assert_eq!(p.begin(0, false), None);
        let a = p.begin(0, true).unwrap();
        assert_eq!(p.begin(1, true), None);
        assert!(!p.account("a".to_owned(), Some(4)));
        assert!(p.account("a".to_owned(), Some(5)));
        let b = p.begin(2, true).unwrap();
        assert!(!p.complete(a, 3, &json!({"models":["codex-a"],"catalogGeneration":4})));
        assert!(p.complete(b,4,&json!({"models":["codex-b","codex-b","codex-auto-review",99,"gpt-realtime-2.1","gpt-6\nx"],"catalogGeneration":5})));
        assert_eq!(p.items, ["codex-b"]);
        assert!(p.hint().contains("ChatGPT"));
        assert!(!p.complete(b, 5, &Value::Null));
        assert!(p.account(String::new(), None));
        assert!(p.items.is_empty());
    }

    #[test]
    fn failures_are_bounded_and_keep_current_selection() {
        let mut p = Picker::default();
        p.account("a".to_owned(), Some(8));
        let id = p.begin(10, true).unwrap();
        assert!(p.complete(
            id,
            10,
            &json!({"models":["codex-notmine"],"catalogGeneration":9})
        ));
        assert!(p.items.is_empty());
        assert_eq!(p.begin(60_009, true), None);
        let id = p.begin(60_010, true).unwrap();
        assert!(p.complete(
            id,
            60_010,
            &json!({"models":["codex-b"],"catalogGeneration":8})
        ));
        assert_eq!(p.begin(1_860_009, true), None);
        let id = p.begin(1_860_010, true).unwrap();
        assert!(p.complete(id, 1_860_011, &Value::Null));
        assert_eq!(p.items, ["codex-b"]);
        assert!(p.hint().contains("последние"));
        let list = with_saved(vec![("codex-b".to_owned(), "B".to_owned())], "codex-saved");
        assert_eq!(list.len(), 2);
        assert_eq!(list[0].0, "codex-saved");
        assert_eq!(with_saved(list, "codex-b").len(), 2);
    }

    #[test]
    fn subscription_live_is_unique_and_not_a_text_or_direct_model() {
        let ids = [models::LIVE.to_owned(), models::LIVE.to_owned()];
        let list = realtime(&ids, 1_811_808_000_000);
        assert_eq!(list.len(), 1);
        assert_eq!(list[0].0, models::LIVE);
        assert!(list[0].1.contains("ChatGPT"));
        assert!(!models::DIRECT.contains(&models::LIVE));
        assert!(!models::text_model(models::LIVE));
    }

    #[test]
    fn retired_models_vanish_from_new_options_but_survive_round_trip() {
        let ids = models::DIRECT
            .into_iter()
            .chain(models::LEGACY)
            .chain(["gpt-7", "gpt-live-1.1-codex", "gpt-realtime"])
            .map(str::to_owned)
            .collect::<Vec<_>>();
        let early = realtime(&ids, 1_800_403_199_999);
        assert_eq!(early.len(), 8);
        let expired = realtime(&ids, 1_800_403_200_000);
        assert_eq!(expired.len(), 4);
        assert_eq!(with_saved(expired, "gpt-realtime").len(), 5);
        assert_eq!(realtime(&ids, 1_811_808_000_000).len(), 3);
    }

    #[test]
    fn success_requires_confirmation_for_the_current_provider() {
        let changes = [("ash".to_owned(), "marin".to_owned())];
        assert!(!save_ok("chatgpt_oauth", &changes));
        assert!(save_ok("live", &changes));
        assert!(save_ok(
            "chatgpt_oauth",
            &[("ash".to_owned(), "ash".to_owned())]
        ));
    }
}
