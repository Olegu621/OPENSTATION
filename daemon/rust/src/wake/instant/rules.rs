//! Shared, deliberately closed vocabulary for the native plug-in and its editor.
//! Stored text is never interpreted as an action, keyword label or tool JSON.
use serde_json::{Value, json};

pub const LIMIT: usize = 40;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Target {
    Step(i32),
    Volume,
    Transport(&'static str),
    Music(&'static str),
    Radio,
    Home,
    Power(&'static str),
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Action {
    pub id: &'static str,
    pub title: &'static str,
    pub target: Target,
    pub playing: bool,
}
impl Action {
    const fn new(id: &'static str, title: &'static str, target: Target, playing: bool) -> Self {
        Self {
            id,
            title,
            target,
            playing,
        }
    }
    pub fn range(self) -> Option<(u8, u8)> {
        match self.target {
            Target::Volume => Some((0, 100)),
            Target::Step(_) => Some((1, 30)),
            _ => None,
        }
    }
}

pub const ACTIONS: &[Action] = &[
    Action::new("volume_down", "Тише", Target::Step(-1), false),
    Action::new("volume_up", "Громче", Target::Step(1), false),
    Action::new("volume_set", "Громкость в процентах", Target::Volume, false),
    Action::new("media_play", "Продолжить", Target::Transport("play"), false),
    Action::new("media_pause", "Пауза", Target::Transport("pause"), true),
    Action::new(
        "media_next",
        "Следующий трек",
        Target::Transport("next"),
        true,
    ),
    Action::new(
        "media_prev",
        "Предыдущий трек",
        Target::Transport("prev"),
        true,
    ),
    Action::new(
        "media_toggle",
        "Воспроизведение или пауза",
        Target::Transport("play_pause"),
        false,
    ),
    Action::new("media_like", "В избранное", Target::Music("like"), true),
    Action::new(
        "media_dislike",
        "Не нравится",
        Target::Music("dislike"),
        true,
    ),
    Action::new(
        "play_wave",
        "Моя волна",
        Target::Music("play_my_wave"),
        false,
    ),
    Action::new(
        "play_liked",
        "Включить любимое",
        Target::Music("play_liked"),
        false,
    ),
    Action::new("radio_open", "Открыть радио", Target::Radio, false),
    Action::new("go_home", "Главный экран", Target::Home, false),
    Action::new(
        "station_sleep",
        "Режим сна",
        Target::Power("screen_sleep"),
        false,
    ),
    Action::new(
        "wake_station",
        "Выйти из сна",
        Target::Power("screen_wake"),
        false,
    ),
];

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Rule {
    pub id: String,
    pub phrase: String,
    pub action: Action,
    pub argument: Option<u8>,
    pub enabled: bool,
    pub playing: bool,
}

impl Rule {
    pub fn json(&self) -> Value {
        json!({"id":self.id,"phrase":self.phrase,"action":self.action.id,
            "enabled":self.enabled,"playingOnly":self.playing,
            "arg":self.argument.map(|x|x.to_string()).unwrap_or_default()})
    }
}
pub fn encode(rules: &[Rule]) -> Value {
    Value::Array(rules.iter().map(Rule::json).collect())
}

/// A single short word in ordinary conversation is a poor trigger. Allow the
/// familiar volume / transport words only in their normal playback context.
fn phrase(input: &str, action: Action, playing: bool) -> Result<String, &'static str> {
    if input.len() > 192
        || input
            .chars()
            .any(|c| !matches!(c,'а'..='я'|'А'..='Я'|'ё'|'Ё'|' ' |'-'))
    {
        return Err("Напишите фразу русскими буквами. Числа пишите словами.");
    }
    let lower = input.to_lowercase().replace('ё', "е").replace('-', " ");
    let mut parts = lower.split_whitespace();
    let first = parts.next().ok_or("Введите фразу")?;
    let tail: Vec<_> = parts.collect();
    if tail.len() >= 6 || lower.chars().filter(|c| *c != ' ').count() > 48 {
        return Err("Сократите фразу до шести слов и 48 букв");
    }
    if matches!(
        first,
        "алиса"
            | "яндекс"
            | "стоп"
            | "хватит"
            | "отмена"
            | "замолчи"
            | "тихо"
            | "достаточно"
            | "не"
            | "погоди"
            | "остановись"
    ) {
        return Err("Это обращение или команда остановки. Выберите другую фразу.");
    }
    if tail.is_empty() {
        let expected = match first {
            "тише" | "потише" => "volume_down",
            "громче" | "погромче" => "volume_up",
            "дальше" | "следующий" | "следующая" | "следующее" => {
                "media_next"
            }
            "предыдущий" | "предыдущая" | "предыдущее" => {
                "media_prev"
            }
            "пауза" => "media_pause",
            _ => "",
        };
        if !playing || action.id != expected {
            return Err("Выберите фразу из двух или более слов");
        }
    }
    let result = std::iter::once(first)
        .chain(tail)
        .collect::<Vec<_>>()
        .join(" ");
    if result.chars().filter(|c| *c != ' ').count() < 4 {
        return Err("Выберите более длинную фразу");
    }
    Ok(result)
}

fn flag(value: &Value, key: &str, def: bool) -> Result<bool, &'static str> {
    match value.get(key) {
        None => Ok(def),
        Some(v) => v
            .as_bool()
            .ok_or("Для переключателя нужно выбрать «Вкл.» или «Выкл.»"),
    }
}

fn one(item: &Value) -> Result<Rule, &'static str> {
    let id = item.get("id").and_then(Value::as_str).unwrap_or_default();
    if id.is_empty()
        || id.len() > 40
        || !id
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || matches!(c, b'-' | b'_'))
    {
        return Err("Неверный идентификатор фразы");
    }
    let name = item
        .get("action")
        .and_then(Value::as_str)
        .unwrap_or_default();
    let action = ACTIONS
        .iter()
        .find(|a| a.id == name)
        .copied()
        .ok_or("Это действие недоступно для быстрой фразы")?;
    let enabled = flag(item, "enabled", true)?;
    let playing = flag(
        item,
        "playingOnly",
        action.playing || matches!(action.target, Target::Step(_)),
    )? || action.playing;
    let input = item
        .get("phrase")
        .and_then(Value::as_str)
        .unwrap_or_default();
    let phrase = phrase(input, action, playing)?;
    let text = match item.get("arg") {
        None | Some(Value::Null) => String::new(),
        Some(Value::String(s)) => s.trim().to_owned(),
        Some(Value::Number(n)) if n.is_u64() => n.to_string(),
        _ => return Err("Проверьте значение громкости"),
    };
    let argument = if text.is_empty() && action.target != Target::Volume {
        None
    } else {
        let (lo, hi) = action.range().ok_or("У этого действия нет параметров")?;
        let n = text.parse::<u8>().ok().filter(|n| (lo..=hi).contains(n));
        Some(n.ok_or(if lo == 0 {
            "Укажите громкость от 0 до 100%"
        } else {
            "Укажите шаг от 1 до 30%"
        })?)
    };
    Ok(Rule {
        id: id.to_owned(),
        phrase,
        action,
        argument,
        playing,
        enabled,
    })
}

pub fn parse(input: &Value) -> Result<Vec<Rule>, String> {
    let items = input.as_array().ok_or("Ожидается список быстрых фраз")?;
    if items.len() > LIMIT {
        return Err(format!("Можно сохранить до {LIMIT} фраз"));
    }
    let mut rules = Vec::<Rule>::with_capacity(items.len());
    for (index, item) in items.iter().enumerate() {
        let n = index + 1;
        let rule = one(item).map_err(|why| format!("Фраза {n}. {why}"))?;
        for old in &rules {
            if old.id == rule.id {
                return Err(format!("Фраза {n}. Идентификатор уже используется"));
            }
            if !old.enabled || !rule.enabled {
                continue;
            }
            // A detector may commit the shorter keyword before the longer one ends.
            if overlaps(&rule.phrase, &old.phrase) || overlaps(&old.phrase, &rule.phrase) {
                return Err(format!(
                    "Фраза {n} совпадает с «{}» или содержит её целиком",
                    old.phrase
                ));
            }
        }
        rules.push(rule)
    }
    Ok(rules)
}
pub(crate) fn overlaps(whole: &str, part: &str) -> bool {
    whole.match_indices(part).any(|(i, _)| {
        (i == 0 || whole.as_bytes()[i - 1] == b' ')
            && (i + part.len() == whole.len() || whole.as_bytes()[i + part.len()] == b' ')
    })
}

pub fn defaults() -> Value {
    // Do not turn a conversation in the room into a sequence of actions.
    // The short playback phrases remain a separate station preference.
    let rows = [
        ("resume", "продолжи музыку", "media_play", false),
        ("pause", "приостанови музыку", "media_pause", true),
        ("skip", "переключи песню", "media_next", true),
        ("back", "верни песню", "media_prev", true),
        ("less", "убавь музыку", "volume_down", true),
        ("more", "прибавь музыку", "volume_up", true),
        ("wave", "включи мою волну", "play_wave", false),
        ("favorites", "включи любимое", "play_liked", false),
        ("radio", "открой радио", "radio_open", false),
        ("home", "главный экран", "go_home", false),
        ("like", "добавь в любимое", "media_like", true),
    ];
    Value::Array(rows.into_iter().map(|(id,phrase,action,playing)|json!({
        "id":id,"phrase":phrase,"action":action,"arg":"","enabled":true,"playingOnly":playing
    })).collect())
}
