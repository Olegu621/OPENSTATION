//! Petrovich's host adapter. The render thread only snapshots timed poses.
//! JSON, gallery generation and action validation happen on request threads.
use super::petrovich::{self, DEFAULT_MS, Emotion, GALLERY, Pixels, Reaction, duration, envelope};
use serde_json::{Value, json};
use std::sync::{LazyLock, Mutex};
use std::time::{Duration, Instant};

pub(crate) const ID: &str = "mishanya-studio";
const TOOL: &str = "show_mishanya_emotion";
const INVALID: &str = "Проверьте параметры студии Петровича";
const RELEASE: Duration = Duration::from_millis(350);
const ATTACK: Duration = Duration::from_millis(220);

#[derive(Clone, Copy, PartialEq, Eq)]
enum Frequency {
    Manual,
    Natural,
    Expressive,
}

#[derive(Clone, Copy)]
struct Settings {
    ms: u32,
    mode: Frequency,
}

impl Default for Settings {
    fn default() -> Self {
        Self {
            ms: DEFAULT_MS,
            mode: Frequency::Natural,
        }
    }
}

fn milliseconds(v: &Value, default: u32) -> Result<u32, &'static str> {
    if v.is_null() {
        return Ok(default);
    }
    v.as_i64()
        .or_else(|| v.as_str()?.parse().ok())
        .map(duration)
        .ok_or("Укажите длительность в миллисекундах")
}

impl Settings {
    fn parse(v: &Value) -> Result<Self, &'static str> {
        let mode = match v["reactionMode"].as_str().unwrap_or("natural") {
            "manual" => Frequency::Manual,
            "natural" => Frequency::Natural,
            "expressive" => Frequency::Expressive,
            _ => return Err("Выберите режим реакций"),
        };
        Ok(Self {
            ms: milliseconds(&v["durationMs"], DEFAULT_MS)?,
            mode,
        })
    }

    fn json(self) -> Value {
        let mode = match self.mode {
            Frequency::Manual => "manual",
            Frequency::Natural => "natural",
            Frequency::Expressive => "expressive",
        };
        json!({"durationMs":self.ms, "reactionMode":mode})
    }
}

#[derive(Clone, Copy)]
struct Cue {
    emotion: Emotion,
    started: Instant,
    fade_in: Instant,
    from: f32,
    end: Instant,
    fade_out: Option<f32>,
}

impl Cue {
    fn reaction(self, now: Instant) -> Reaction {
        let time = now.saturating_duration_since(self.started).as_secs_f32();
        let remaining = self.end.saturating_duration_since(now).as_secs_f32();
        let attack = now.saturating_duration_since(self.fade_in).as_secs_f32();
        let k = if let Some(level) = self.fade_out {
            level * envelope(1., remaining)
        } else {
            (self.from + (1. - self.from) * envelope(attack, 1.)).min(envelope(1., remaining))
        };
        Reaction {
            emotion: self.emotion,
            elapsed: time,
            strength: k,
        }
    }
}

#[derive(Default, Clone, Copy)]
struct Timeline {
    cue: Option<Cue>,
    previous: Option<Reaction>,
}

impl Timeline {
    fn trigger(&mut self, now: Instant, emotion: Emotion, ms: u32) {
        let end = now + Duration::from_millis(ms as u64);
        if let Some(cue) = self.cue.as_mut().filter(|c| now < c.end) {
            let at = cue.reaction(now);
            if emotion == Emotion::Neutral {
                // Don't relight the LEDs if "clear" arrives during fade-out.
                if cue.fade_out.is_none() && cue.end > now + RELEASE {
                    cue.end = now + RELEASE;
                    cue.fade_out = Some(at.strength);
                }
                return;
            }
            if cue.emotion == emotion {
                if cue.fade_out.is_some() || now + RELEASE > cue.end {
                    cue.from = at.strength;
                    cue.fade_in = now;
                    cue.fade_out = None;
                }
                cue.end = end.max(cue.end);
                return;
            }
            self.previous = Some(at);
        } else {
            self.previous = None;
        }
        self.cue = (emotion != Emotion::Neutral).then_some(Cue {
            emotion,
            started: now,
            fade_in: now,
            from: 0.,
            fade_out: None,
            end,
        });
    }

    fn sample(&mut self, now: Instant) -> FrameCue {
        let Some(cue) = self.cue.filter(|c| now < c.end) else {
            *self = Self::default();
            return FrameCue::default();
        };
        let age = now.saturating_duration_since(cue.started);
        if age >= ATTACK {
            self.previous = None;
        }
        FrameCue {
            current: cue.reaction(now),
            previous: self.previous.map(|mut prev| {
                prev.elapsed += age.as_secs_f32();
                (prev, envelope(age.as_secs_f32(), 1.))
            }),
        }
    }
}

#[derive(Default)]
pub(super) struct FrameCue {
    current: Reaction,
    previous: Option<(Reaction, f32)>,
}

impl FrameCue {
    pub(super) fn render(self, pose: petrovich::Pose, time: f64) -> Pixels {
        let mut pixels = petrovich::render(pose, time, self.current);
        if let Some((prev, ratio)) = self.previous {
            let old = petrovich::render(pose, time, prev);
            for (p, o) in pixels.iter_mut().zip(old) {
                *p = (o as f32 + (*p as f32 - o as f32) * ratio).round() as u8;
            }
        }
        pixels
    }
}

#[derive(Clone, Copy, Default, PartialEq, Eq)]
enum Display {
    #[default]
    Other,
    Asleep,
    NoEmotions,
    Selected,
}

#[derive(Default)]
struct State {
    enabled: bool,
    settings: Settings,
    display: Display,
    last_frame: Option<Instant>,
    background: Option<Instant>,
    manual_until: Option<Instant>,
    last_auto: Option<Instant>,
    timeline: Timeline,
}

impl State {
    fn clear(&mut self) {
        self.background = None;
        self.manual_until = None;
        self.timeline = Timeline::default();
        self.last_auto = None;
    }

    fn observe(&mut self, display: Display) {
        if self.display != display {
            self.display = display;
            self.last_frame = None;
            self.clear();
        }
    }

    // A user preview can temporarily cover music and seasonal animations.
    // It may never hide a notification, a timer, weather, sleep or an update.
    fn preview(&mut self, now: Instant, busy: bool, background: bool) -> bool {
        if busy || !self.enabled || self.display != Display::Selected {
            self.background = None;
            self.last_frame = None;
            if self.manual_until.take().is_some() {
                self.timeline = Timeline::default();
            }
            return false;
        }
        self.background = background.then_some(now);
        if self.manual_until.is_some_and(|end| now >= end) {
            self.manual_until = None;
        }
        self.manual_until.is_some()
    }

    fn ready(&self, now: Instant) -> Result<(), &'static str> {
        if !self.enabled {
            return Err("Включите студию Петровича");
        }
        match self.display {
            Display::Other => Err("В настройках экрана выберите режим «Лицо» и Петровича"),
            Display::NoEmotions => Err("Включите эмоции в настройках экрана"),
            Display::Asleep => Err("Станция спит. Повторите после пробуждения"),
            Display::Selected
                if self.background.or(self.last_frame).is_some_and(|t| {
                    now.saturating_duration_since(t) < Duration::from_millis(300)
                }) =>
            {
                Ok(())
            }
            Display::Selected => Err("Экран занят. Повторите, когда появится лицо"),
        }
    }

    fn trigger(
        &mut self,
        now: Instant,
        emotion: Emotion,
        ms: u32,
        automatic: bool,
    ) -> Result<bool, &'static str> {
        self.ready(now)?;
        if automatic {
            if self.settings.mode == Frequency::Manual {
                return Err("В студии выбран ручной режим");
            }
            if self.background.is_some() || self.manual_until.is_some_and(|end| now < end) {
                return Ok(false);
            }
            let interval_ms = if self.settings.mode == Frequency::Natural {
                4800
            } else {
                950
            };
            if emotion != Emotion::Neutral
                && self.last_auto.is_some_and(|t| {
                    now.saturating_duration_since(t) < Duration::from_millis(interval_ms)
                })
            {
                return Ok(false);
            }
            self.last_auto = Some(now);
        } else {
            self.manual_until = Some(now + Duration::from_millis(ms.into()));
        }
        self.timeline.trigger(now, emotion, ms);
        Ok(true)
    }
}

static LIVE: LazyLock<Mutex<State>> = LazyLock::new(Mutex::default);
fn with_state<T>(f: impl FnOnce(&mut State) -> T) -> T {
    f(&mut LIVE.lock().unwrap_or_else(|e| e.into_inner()))
}

pub(super) fn observe(
    selected: bool,
    emotions: bool,
    asleep: bool,
    busy: bool,
    background: bool,
) -> bool {
    let display = match (selected, emotions, asleep) {
        (false, _, _) => Display::Other,
        (_, _, true) => Display::Asleep,
        (_, false, _) => Display::NoEmotions,
        _ => Display::Selected,
    };
    with_state(|s| {
        s.observe(display);
        display == Display::Selected && s.preview(Instant::now(), busy, background)
    })
}

pub(super) fn on_frame() -> FrameCue {
    with_state(|s| {
        if s.display != Display::Selected || !s.enabled {
            return FrameCue::default();
        }
        let now = Instant::now();
        s.last_frame = Some(now);
        s.timeline.sample(now)
    })
}

pub(crate) fn assistant_enabled() -> bool {
    with_state(|s| {
        s.enabled && s.display == Display::Selected && s.settings.mode != Frequency::Manual
    })
}

fn manifest() -> Value {
    let ids = GALLERY.map(|(_, id, _)| id);
    json!({
        "schemaVersion":2, "id": ID, "name":"Петрович", "version":"1.2.0",
        "author":"Daniel Müller / BearLogics", "category":"Ассистент",
        "icon":"/sprites/plugin.svg", "uiMode":"mishanya_studio", "builtin":true,
        "description":"19 эмоций на экране Max. Посмотрите, как меняется выражение лица, и выберите, когда ассистенту реагировать.",
        "settingsSchema":[
            {"key":"durationMs","label":"Длительность, мс","type":"number","default":DEFAULT_MS},
            {"key":"reactionMode","label":"Реакции в разговоре","type":"text","default":"natural"}
        ],
        "actions":[
            {"id":"preview","label":"Посмотреть","runner":{"type":"native"}},
            {"id":"show","label":"Показать на станции","runner":{"type":"native"}},
            {"id":"gallery","label":"Все эмоции","runner":{"type":"native"}}
        ],
        "assistantHint":"По просьбе или в подходящий момент покажи одну короткую реакцию, не комментируя мимику. Не меняй своё имя или голос. Не повторяй вызов при ошибке.",
        "tools":[{
            "name":TOOL, "description":"Выразить эмоцию на LED-экране Петровича в ходе ответа. neutral мягко возвращает спокойное лицо. Не повторяй жест и не произноси название инструмента.",
            "parameters":{
                "emotion":{"type":"STRING","enum":ids,"description":"Выражение лица"},
                "duration_ms":{"type":"INTEGER","description":"Длительность 700–6000 мс, обычно задаётся в студии"}
            },
            "required":["emotion"], "runner":{"type":"native"}
        }]
    })
}

fn hex(pixels: Pixels) -> String {
    use std::fmt::Write;
    let mut s = String::with_capacity(pixels.len() * 2);
    for b in pixels {
        let _ = write!(s, "{b:02x}");
    }
    s
}

fn input(bytes: &[u8]) -> Result<Value, &'static str> {
    if bytes.len() > 4096 {
        return Err(INVALID);
    }
    let v: Value = serde_json::from_slice(bytes).map_err(|_| INVALID)?;
    if !v.is_object() {
        return Err(INVALID);
    }
    Ok(v)
}

fn invoke(op: &[u8], args: &Value, now: Instant) -> Result<Value, &'static str> {
    let tool = op == b"tool:show_mishanya_emotion";
    if !tool && !matches!(op, b"action:preview" | b"action:show" | b"action:gallery") {
        return Err("Неизвестное действие студии");
    }
    let settings =
        with_state(|s| s.enabled.then_some(s.settings)).ok_or("Включите студию Петровича")?;
    if op == b"action:gallery" {
        // Legacy preview clients can request the complete gallery on demand.
        // Never attach 16 KB of pixels to every poll of the plug-in manager.
        let mut gallery = json!({});
        for (e, id, _) in GALLERY {
            gallery[id] = json!(hex(petrovich::thumbnail(e)));
        }
        return Ok(json!({"ok":true,"gallery":gallery}));
    }
    let name = args["emotion"].as_str().ok_or("Выберите эмоцию")?;
    let emotion = Emotion::parse(name).ok_or("Неизвестная эмоция")?;
    let ms = milliseconds(
        &args[if tool { "duration_ms" } else { "durationMs" }],
        settings.ms,
    )?;
    let show = op != b"action:preview";
    let shown = show && with_state(|s| s.trigger(now, emotion, ms, tool))?;
    let mut out = json!({"ok":true, "emotion":name, "durationMs":ms, "shown":shown});
    if !tool && !args["compact"].as_bool().unwrap_or(false) {
        let frames: Vec<_> = (0..(ms * 12).div_ceil(1000))
            .map(|i| hex(petrovich::sample(emotion, i as f32 / 12., ms)))
            .collect();
        out["frames"] = json!(frames);
    }
    Ok(out)
}

pub(crate) fn event(op: &[u8], bytes: &[u8], enabled: bool) -> Result<Value, String> {
    match op {
        b"defaultEnabled" => Ok(Value::Bool(true)),
        b"manifest" => Ok(manifest()),
        b"runtime" => {
            let (display, ready) = with_state(|s| (s.display, s.ready(Instant::now())));
            Ok(
                json!({"selected":display != Display::Other, "emotions":display != Display::NoEmotions,
                "asleep":display == Display::Asleep, "ready":ready.is_ok(), "hint":ready.err()}),
            )
        }
        b"toggle" | b"stop" => {
            with_state(|s| {
                s.enabled = op == b"toggle" && enabled;
                s.clear();
            });
            Ok(Value::Null)
        }
        b"init" | b"reset" | b"settings" => {
            let settings = match op {
                b"reset" => Settings::default(),
                b"init" => input(bytes)
                    .and_then(|v| Settings::parse(&v))
                    .unwrap_or_default(),
                _ => Settings::parse(&input(bytes)?)?,
            };
            with_state(|s| {
                if op != b"settings" || s.settings.mode != settings.mode {
                    s.clear();
                }
                s.settings = settings;
                if op == b"init" {
                    s.enabled = enabled;
                }
                if op == b"reset" {
                    s.enabled = true;
                }
            });
            Ok(settings.json())
        }
        _ => Ok(invoke(op, &input(bytes)?, Instant::now())?),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use petrovich::{Emotion::*, Pose};

    #[test]
    fn repeat_extend_clear_and_change_are_continuous() {
        let start = Instant::now();
        let at = |ms| start + Duration::from_millis(ms);
        let mut a = Timeline::default();
        a.trigger(start, Laugh, 1200);
        let level = |a: &mut Timeline, ms| a.sample(at(ms)).current.strength;
        assert_eq!(level(&mut a, 0), 0.);
        assert!((level(&mut a, 110) - 0.5).abs() < 0.0001);
        assert_eq!(level(&mut a, 220), 1.);
        let at_release = a.sample(at(1030)).current;
        assert!((0.2..0.65).contains(&at_release.strength));
        a.trigger(at(1030), Laugh, 1200);
        assert_eq!(level(&mut a, 1030), at_release.strength);
        assert!((a.sample(at(1120)).current.elapsed - 1.12).abs() < 0.00001);
        assert_eq!(level(&mut a, 1250), 1.);
        let old = a.sample(at(1280)).render(Pose::default(), 1.28);
        a.trigger(at(1280), Wink, 6000);
        assert_eq!(old, a.sample(at(1280)).render(Pose::default(), 1.28));
        assert!(a.sample(at(1500)).previous.is_none());
        assert_eq!(level(&mut a, 1500), 1.);
        a.trigger(at(1600), Neutral, 700);
        let fading = level(&mut a, 1775);
        assert!((fading - 0.5).abs() < 0.0001);
        a.trigger(at(1775), Neutral, 700);
        assert_eq!(fading, level(&mut a, 1775));
        assert_eq!(a.sample(at(1950)).current.emotion, Neutral);
        assert_eq!(level(&mut a, 2500), 0.);
        a.trigger(at(2600), Laugh, 1400);
        let low = level(&mut a, 2640);
        a.trigger(at(2640), Neutral, 700);
        assert_eq!(level(&mut a, 2640), low);
        assert!(level(&mut a, 2700) < low);
    }

    #[test]
    fn explicit_preview_covers_music_temporarily_but_never_alerts() {
        let t = Instant::now();
        let mut s = State {
            enabled: true,
            ..Default::default()
        };
        s.observe(Display::Selected);
        assert!(!s.preview(t, false, true));
        assert_eq!(s.trigger(t, Joy, 700, true), Ok(false));
        assert_eq!(s.trigger(t, Joy, 700, false), Ok(true));
        assert!(s.preview(t, false, true));
        assert!(!s.preview(t + Duration::from_millis(700), false, true));
        assert!(
            s.trigger(t + Duration::from_secs(2), Joy, 700, false)
                .is_err()
        );
        assert!(!s.preview(t, true, true));
        assert!(s.trigger(t, Wink, 700, false).is_err());
        assert!(!s.preview(t, false, true));
    }

    #[test]
    fn disabled_stale_and_hidden_screens_never_claim_success() {
        let now = Instant::now();
        let mut s = State::default();
        s.observe(Display::Selected);
        s.last_frame = Some(now);
        assert!(s.trigger(now, Joy, 2000, true).is_err());
        s.enabled = true;
        assert_eq!(s.trigger(now, Joy, 2000, true), Ok(true));
        assert_eq!(s.trigger(now, Laugh, 2000, true), Ok(false));
        assert_eq!(s.trigger(now, Wink, 2200, false), Ok(true));
        assert!(
            s.trigger(now + Duration::from_secs(2), Laugh, 2000, true)
                .is_err()
        );
        for hidden in [Display::Asleep, Display::Other, Display::NoEmotions] {
            s.observe(hidden);
            assert!(s.timeline.cue.is_none());
            assert!(s.trigger(now, Joy, 2000, false).is_err());
            s.observe(Display::Selected);
            assert!(s.trigger(now, Joy, 2000, false).is_err());
            s.last_frame = Some(now);
            s.settings.mode = Frequency::Manual;
            assert!(s.trigger(now, Joy, 2000, true).is_err());
            assert_eq!(s.trigger(now, Joy, 2000, false), Ok(true));
        }
    }

    #[test]
    fn plugin_wire_contract_and_private_preview() {
        let call = |op: &[u8], args: Value| event(op, args.to_string().as_bytes(), true);
        let manifest = call(b"manifest", json!({})).unwrap();
        assert_eq!(manifest["tools"][0]["name"], TOOL);
        assert_eq!(
            manifest["tools"][0]["parameters"]["emotion"]["enum"]
                .as_array()
                .unwrap()
                .len(),
            20
        );
        assert!(call(b"settings", json!({"reactionMode":"no"})).is_err());
        assert!(event(b"action:show", &[0; 4200], true).is_err());
        call(b"init", json!({})).unwrap();
        observe(false, true, false, false, false);
        assert!(!assistant_enabled());
        let args = json!({"emotion":"wink","durationMs":9001});
        assert!(call(b"action:show", args.clone()).is_err());
        let p = call(b"action:preview", args).unwrap();
        assert_eq!(p["durationMs"], 6000);
        let frames = p["frames"].as_array().unwrap();
        assert_eq!(frames.len(), 72);
        assert!(frames.iter().all(|f| f.as_str().unwrap().len() == 800));
        assert_eq!(p["shown"], false);
        observe(true, true, false, false, false);
        assert!(assistant_enabled());
        assert!(call(b"action:show", json!({"emotion":"wink"})).is_err());
        on_frame();
        let s = call(
            b"action:show",
            json!({"emotion":"joy","durationMs":0,"compact":true}),
        )
        .unwrap();
        assert_eq!(s["durationMs"], 700);
        assert!(s.get("frames").is_none());
        let r = call(
            b"tool:show_mishanya_emotion",
            json!({"emotion":"surprise","duration_ms":1234}),
        )
        .unwrap();
        assert!(r.get("frames").is_none());
        assert_eq!(r["durationMs"], 1234);
        assert_eq!(r["shown"], false);
        // After the manual cue ends an automatic reaction may take over.
        let end = with_state(|s| s.manual_until.unwrap());
        with_state(|s| s.last_frame = Some(end));
        let r = invoke(
            b"tool:show_mishanya_emotion",
            &json!({"emotion":"surprise"}),
            end,
        )
        .unwrap();
        assert_eq!(r["shown"], true);
        assert!(call(b"tool:other", json!({"emotion":"wink"})).is_err());
        assert!(call(b"action:show", json!({"emotion":"unknown"})).is_err());
        assert!(call(b"action:show", json!({})).is_err());
        let v = call(
            b"settings",
            json!({"reactionMode":"manual","durationMs":"1500"}),
        )
        .unwrap();
        assert_eq!(v["durationMs"], 1500);
        assert!(!assistant_enabled());
        assert!(call(b"tool:show_mishanya_emotion", json!({"emotion":"love"})).is_err());
        assert_eq!(
            call(b"action:show", json!({"emotion":"joy","compact":true})).unwrap()["durationMs"],
            1500
        );
        event(b"toggle", b"{}", false).unwrap();
        assert!(!assistant_enabled());
        assert!(call(b"action:show", json!({"emotion":"love"})).is_err());
        assert!(with_state(|s| s.timeline.cue.is_none()));
        observe(false, true, false, false, false);
    }
}
