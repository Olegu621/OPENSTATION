//! Shared client for the TV, phone WebView and panel. Stages come from the
//! daemon. Local selection, input and in-flight calls never advance a page.
use serde_json::{Value, json};
use std::collections::VecDeque;

pub const STATUS: &str = "/api/setup/state";
const ACTION: &str = "/api/setup/action";

pub fn txt<'a>(v: &'a Value, k: &str) -> &'a str {
    v.get(k).and_then(Value::as_str).unwrap_or_default()
}
pub fn yes(v: &Value, k: &str) -> bool {
    v.get(k).and_then(Value::as_bool).unwrap_or(false)
}
pub fn num(v: &Value, k: &str) -> u64 {
    v.get(k).and_then(Value::as_u64).unwrap_or_default()
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    Waiting,
    Welcome,
    Remote,
    Network,
    Update,
    Changes,
    Panel,
    Assistant,
    Music,
    Ready,
    Done,
}
impl Stage {
    fn parse(v: &Value) -> Option<Self> {
        if v["schema"].as_u64() != Some(1) || v["revision"].as_u64().is_none() {
            return None;
        }
        Some(match txt(v, "stage") {
            "welcome" => Self::Welcome,
            "remote" => Self::Remote,
            "network" => Self::Network,
            "update" => Self::Update,
            "changes" => Self::Changes,
            "panel" => Self::Panel,
            "assistant" => Self::Assistant,
            "music" => Self::Music,
            "ready" => Self::Ready,
            "done" => Self::Done,
            _ => return None,
        })
    }
    pub fn film(self) -> Option<&'static str> {
        match self {
            Self::Welcome => Some("setup_welcome"),
            Self::Changes => Some("setup_updated"),
            Self::Ready => Some("setup_ready"),
            _ => None,
        }
    }
    pub fn index(self) -> usize {
        match self {
            Self::Remote => 1,
            Self::Network => 2,
            Self::Update | Self::Changes => 3,
            Self::Panel => 4,
            Self::Assistant => 5,
            Self::Music => 6,
            _ => 0,
        }
    }
}

#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Network {
    pub name: String,
    pub security: String,
    pub signal: u8,
    pub connected: bool,
    pub open: bool,
}
impl Network {
    pub fn hidden(name: String) -> Self {
        Self {
            name,
            security: "AUTO".into(),
            signal: 0,
            connected: false,
            open: false,
        }
    }
    fn parse(v: &Value) -> Option<Self> {
        let name = txt(v, "ssid");
        if name.is_empty() || name.len() > 128 || name.chars().any(char::is_control) {
            return None;
        }
        Some(Self {
            name: name.into(),
            security: txt(v, "security").into(),
            signal: num(v, "signalPct").min(100) as u8,
            connected: yes(v, "connected"),
            open: yes(v, "open"),
        })
    }
}

#[derive(PartialEq, Eq, Clone, Copy, Debug)]
pub enum Platform {
    Tv,
    Web,
    Mobile,
}
impl Platform {
    fn id(self) -> &'static str {
        match self {
            Self::Tv => "tv",
            Self::Web => "web",
            Self::Mobile => "mobile",
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kind {
    Status,
    Action(&'static str),
    Scan,
    Connect,
    Key,
    Code,
    Poll,
    Radio,
    Pair,
}

pub struct Request {
    pub kind: Kind,
    pub url: &'static str,
    pub body: Option<Value>,
    pub revision: u64,
    pub id: u64,
}

impl Request {
    pub fn timeout_ms(&self) -> u32 {
        match self.kind {
            Kind::Scan => 17_000,
            Kind::Connect => 30_000,
            Kind::Code | Kind::Poll | Kind::Key | Kind::Pair => 20_000,
            Kind::Radio => 10_000,
            Kind::Status => 4300,
            Kind::Action(_) => 6500,
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Provider {
    Gemini,
    OpenAi,
    Gateway,
    Pc,
}
impl Provider {
    pub fn patch(self, key: &str, endpoint: &str, model: &str) -> Result<Value, &'static str> {
        let key = key.trim();
        let mut base = endpoint.trim().trim_end_matches('/');
        if self == Self::Pc {
            base = base.strip_prefix("http://").unwrap_or(base);
            if !base
                .parse::<std::net::SocketAddrV4>()
                .is_ok_and(|a| a.ip().is_private() && a.port() > 0 && a.to_string() == base)
            {
                return Err("Укажите домашний IP и порт, например 192.168.1.8:1234.");
            }
        }
        let model = model.trim();
        if self != Self::Pc
            && (key.is_empty() || key.len() > 4096 || key.chars().any(char::is_control))
        {
            return Err("Проверьте ключ API.");
        }
        if matches!(self, Self::Gateway | Self::Pc) {
            if self == Self::Gateway
                && (base.is_empty()
                    || base.len() > 512
                    || base.contains(['@', '?', '#'])
                    || base.chars().any(char::is_whitespace)
                    || !(base.starts_with("https://") || base.starts_with("http://")))
            {
                return Err("Укажите полный адрес сервера с http:// или https://.");
            }
            if model.is_empty() || model.len() > 128 || model.chars().any(char::is_control) {
                return Err("Укажите название модели.");
            }
        }
        let assistant = match self {
            Self::Gemini => {
                json!({"enabled":true,"mode":"gemini","routing":"live","geminiApiKey":key})
            }
            Self::OpenAi => {
                json!({"enabled":true,"mode":"openai","routing":"live","openaiApiKey":key})
            }
            Self::Gateway => {
                json!({"enabled":true,"mode":"gemini","routing":"cloud","cloudProvider":"custom",
                "cloudBaseUrl":base,"cloudApiKey":key,"cloudModel":model})
            }
            Self::Pc => {
                json!({"enabled":true,"mode":"gemini","routing":"pc","pcAddress":base,"pcModel":model})
            }
        };
        Ok(json!({"assistant":assistant}))
    }
}

#[derive(Default)]
pub struct Login {
    pub code: String,
    next: u64,
}

pub struct Client {
    pub platform: Platform,
    pub stage: Stage,
    pub data: Value,
    pub entered: u64,
    pub last_seen: Option<u64>,
    pub first_failure: Option<u64>,
    pub networks: Vec<Network>,
    pub scanning: bool,
    pub login: Login,
    pub message: String,
    pub busy: Option<Kind>,
    pub manual_request: bool,
    pub dirty: bool,
    pub network_result: bool,
    pub generation: u64,
    timed_at: u64,
    elapsed: u64,
    serial: u64,
    last_applied: u64,
    status_pending: bool,
    next_status: u64,
    next_poll: u64,
    auto_after: Option<(&'static str, u64)>,
    next_join: u64,
    pending: VecDeque<Request>,
    pending_connect: Option<Value>,
}

impl Client {
    pub fn new(platform: Platform, manual: bool) -> Self {
        Self {
            platform,
            stage: Stage::Waiting,
            data: json!({}),
            entered: 0,
            last_seen: None,
            first_failure: None,
            networks: vec![],
            scanning: false,
            login: Login::default(),
            message: String::new(),
            busy: None,
            manual_request: manual,
            dirty: true,
            network_result: false,
            generation: 0,
            timed_at: 0,
            elapsed: 0,
            serial: 0,
            last_applied: 0,
            status_pending: false,
            next_status: 0,
            next_poll: 0,
            auto_after: None,
            next_join: 0,
            pending: VecDeque::new(),
            pending_connect: None,
        }
    }
    pub fn version(&self) -> u64 {
        num(&self.data, "revision")
    }
    pub fn online(&self) -> bool {
        yes(&self.data, "online")
    }
    pub fn manual(&self) -> bool {
        yes(&self.data, "manual")
    }
    pub fn url(&self) -> String {
        let ip = txt(&self.data, "ip");
        let port = num(&self.data, "port");
        if !self.online()
            || ip.parse::<std::net::Ipv4Addr>().is_err()
            || !(1..=65535).contains(&port)
        {
            return String::new();
        }
        format!("http://{ip}:{port}")
    }
    pub fn age(&self, now: u64) -> u64 {
        now.saturating_sub(self.entered)
    }
    pub fn elapsed(&self, now: u64) -> u64 {
        if !yes(&self.data, "presented") {
            return 0;
        }
        self.elapsed
            .saturating_add(now.saturating_sub(self.timed_at))
            .min(num(&self.data, "durationMs"))
    }
    pub fn remaining(&self, now: u64) -> u64 {
        num(&self.data, "durationMs")
            .saturating_sub(self.elapsed(now))
            .div_ceil(1000)
    }
    pub fn disconnected(&self, now: u64) -> bool {
        self.first_failure
            .is_some_and(|t| now.saturating_sub(t) > 2500)
    }
    pub fn update_hint(&self, now: u64) -> String {
        let (phase, detail) = self.update_parts(now);
        format!("{phase}{detail}")
    }

    // Keep progress and the countdown outside the live region for screen readers.
    pub fn update_parts(&self, now: u64) -> (&'static str, String) {
        let v = &self.data["update"];
        if self.disconnected(now) {
            return ("Восстанавливаем связь со станцией…", String::new());
        }
        let retry = num(v, "retryMs")
            .saturating_sub(now.saturating_sub(self.last_seen.unwrap_or(now)))
            .div_ceil(1000);
        let phase = match txt(v, "phase") {
            "downloading" => {
                return (
                    "Загрузка",
                    format!("  ·  {}%", num(v, "progressPct").min(100)),
                );
            }
            "verifying" => "Проверяем файлы…",
            "installing" => "Устанавливаем обновление…",
            "interrupted" => "Установка прервалась",
            "restarting" => "Перезапускаем станцию…",
            "confirming" => "Проверяем запуск станции…",
            "offline" => "Нет связи с сетью. Подключите Wi-Fi.",
            "retry" if retry > 0 => {
                return ("Не удалось обновить.", format!(" Повтор через {retry} с"));
            }
            "rollback" => "Ищем новую сборку после отката…",
            _ => "Проверяем версию…",
        };
        (phase, String::new())
    }

    fn enqueue(&mut self, kind: Kind, url: &'static str, body: Option<Value>) {
        self.serial += 1;
        self.pending.push_back(Request {
            kind,
            url,
            body,
            revision: self.version(),
            id: self.serial,
        });
        match kind {
            Kind::Status => self.status_pending = true,
            Kind::Scan => self.scanning = true,
            _ => self.busy = Some(kind),
        }
        if kind != Kind::Status && kind != Kind::Poll {
            self.dirty = true;
        }
    }
    pub fn take(&mut self) -> Option<Request> {
        self.pending.pop_front()
    }

    pub fn action(&mut self, op: &'static str) {
        if self.busy.is_some() {
            return;
        }
        self.message.clear();
        let mut body = json!({"op":op,"revision":self.version(),"client":self.platform.id()});
        if op == "join" && self.platform == Platform::Mobile {
            body["receipt"] = self.data["receipt"].clone();
        }
        self.enqueue(Kind::Action(op), ACTION, Some(body));
    }
    pub fn scan(&mut self, refresh: bool) {
        if self.stage == Stage::Network && !self.scanning {
            self.message.clear();
            self.enqueue(
                Kind::Scan,
                if refresh {
                    "/api/wifi/scan?refresh=1"
                } else {
                    "/api/wifi/scan?refresh=0"
                },
                None,
            );
        }
    }
    pub fn connect(&mut self, n: &Network, password: &str, hidden: bool) {
        if self.stage != Stage::Network || self.busy.is_some() {
            return;
        }
        if n.connected && self.online() {
            self.action("network");
            return;
        }
        if n.name.is_empty()
            || n.name.len() > 128
            || password.len() > 128
            || (!hidden && !n.open && password.is_empty())
        {
            self.warn("Проверьте название сети и пароль.");
            return;
        }
        self.message.clear();
        self.network_result = false;
        let body = json!({"ssid":n.name,"security":n.security,"password":password,"hidden":hidden});
        if !self.online() {
            // A Bluetooth or AP handoff may sever our link before Connect returns.
            self.pending_connect = Some(body);
            self.action("connecting");
        } else {
            self.enqueue(Kind::Connect, "/api/wifi/connect", Some(body));
        }
    }
    pub fn save_key(&mut self, p: Provider, k: &str, address: &str, model: &str) {
        if self.stage != Stage::Assistant || self.busy.is_some() {
            return;
        }
        match p.patch(k, address, model) {
            Ok(body) => {
                self.message.clear();
                self.enqueue(Kind::Key, "/api/config", Some(body));
            }
            Err(m) => self.warn(m),
        }
    }
    fn music_request(&mut self, kind: Kind, op: &'static str) {
        if self.stage != Stage::Music || self.busy.is_some() {
            return;
        }
        let m = &self.data["musicLogin"];
        if yes(m, "confirming") {
            return;
        }
        let body = json!({"op":op,"revision":self.version(),"generation":num(m,"generation")});
        if kind != Kind::Poll {
            self.message.clear();
        }
        self.enqueue(kind, "/api/setup/music", Some(body));
    }
    pub fn radio(&mut self) {
        self.music_request(Kind::Radio, "radio");
    }
    pub fn pair(&mut self) {
        if self.stage == Stage::Remote && self.busy.is_none() {
            self.message.clear();
            self.enqueue(Kind::Pair, "/api/remote/pair", Some(json!({"force":false})));
        }
    }
    pub fn login(&mut self) {
        self.music_request(
            Kind::Code,
            if self.login.code.is_empty() {
                "start"
            } else {
                "renew"
            },
        );
    }

    fn sync_login(&mut self, now: u64) {
        let m = &self.data["musicLogin"];
        let code = txt(m, "userCode");
        self.login.code = if code.len() <= 40
            && code
                .chars()
                .all(|c| c.is_ascii_alphanumeric() || matches!(c, '-' | ' '))
        {
            code.to_owned()
        } else {
            String::new()
        };
        if yes(m, "confirmed") && yes(&self.data, "musicReady") {
            if self.busy.is_none() {
                self.auto_after = Some(("music", now + 20_000));
            }
        } else if yes(m, "confirming") {
            self.warn("Подтверждаем выбор плеера…");
        } else {
            let message = match txt(m, "error") {
                "code_failed" => {
                    "Не удалось получить код. Проверьте подключение и повторите попытку."
                }
                "radio_failed" => "Не удалось выбрать радио. Повторите попытку.",
                "unsupported" => "На этой станции вход в Яндекс Музыку недоступен.",
                "expired" => "Время действия кода истекло. Получите новый код.",
                "rate_limit" => "Яндекс временно ограничил вход. Повторите через минуту.",
                "unconfirmed" => "Плеер не подтвердил вход. Попробуйте ещё раз.",
                _ => "",
            };
            if self.message != message {
                self.warn(message);
            }
        }
    }
    pub fn warn(&mut self, m: &str) {
        self.message = m.into();
        self.dirty = true;
    }

    /// The caller sets visible only after a frame has actually been presented.
    pub fn step(&mut self, now: u64, visible: bool) {
        if now >= self.next_status && !self.status_pending && self.busy.is_none() {
            self.enqueue(Kind::Status, STATUS, None);
        }
        if !visible || self.busy.is_some() || self.last_seen.is_none() {
            return;
        }
        if self.manual_request {
            self.manual_request = false;
            if self.stage == Stage::Done {
                self.action("manual");
                return;
            }
        }
        if self.disconnected(now) {
            return;
        }
        if matches!(self.stage, Stage::Welcome | Stage::Changes)
            && !yes(&self.data, "presented")
            && now >= self.next_poll
        {
            self.next_poll = now + 1200;
            self.action("present");
            return;
        }
        if self.stage == Stage::Panel && self.platform != Platform::Tv && now >= self.next_join {
            self.next_join = now + 6000;
            self.action("join");
            return;
        }
        if self.stage == Stage::Music
            && yes(&self.data["musicLogin"], "poll")
            && now >= self.login.next
        {
            self.login.next = now.saturating_add(1700);
            self.music_request(Kind::Poll, "poll");
        }
    }

    fn after(&mut self, op: &'static str, now: u64) {
        self.auto_after = Some((op, now + 18_000));
        self.next_status = 0;
    }

    fn receive(&mut self, v: Value, now: u64, serial: u64) -> bool {
        let Some(stage) = Stage::parse(&v) else {
            return false;
        };
        if serial < self.last_applied {
            return true;
        }
        self.last_applied = serial;
        self.first_failure = None;
        self.last_seen = Some(now);
        self.next_status = now
            + match stage {
                Stage::Done => 5000,
                Stage::Remote | Stage::Network | Stage::Panel => 620,
                Stage::Update => 720,
                Stage::Welcome | Stage::Changes => num(&v, "durationMs")
                    .saturating_sub(num(&v, "elapsedMs"))
                    .clamp(130, 1000),
                _ => 750,
            };
        let changed = self.stage != stage;
        if changed {
            self.stage = stage;
            self.generation += 1;
            self.entered = now;
            self.message.clear();
            self.busy = None;
            self.scanning = false;
            self.networks.clear();
            self.login = Login::default();
            self.auto_after = None;
            self.next_join = 0;
            self.next_poll = 0;
            self.network_result = false;
            self.pending.clear();
            self.pending_connect = None;
            self.status_pending = false;
        }
        self.elapsed = num(&v, "elapsedMs");
        self.timed_at = now;
        if changed
            || [
                "revision",
                "ip",
                "online",
                "paired",
                "assistantReady",
                "musicReady",
                "musicLogin",
                "presented",
                "manual",
                "update",
                "changes",
                "version",
                "error",
            ]
            .iter()
            .any(|&k| self.data[k] != v[k])
        {
            self.dirty = true;
        }
        self.data = v;
        if stage == Stage::Music {
            self.sync_login(now);
        }
        if changed && stage == Stage::Network {
            self.scan(!self.online() && self.platform != Platform::Web);
        }
        match txt(&self.data, "error") {
            "offline" => self.warn("Сеть ещё не подключена."),
            "settings" | "storage" => {
                self.warn("Станция не может сохранить настройки. Повторите попытку.")
            }
            "assistant_missing" => self.warn("Проверьте настройки модели."),
            "music_missing" => self.warn("Вход в музыку пока не подтверждён."),
            "stale" | "" => {}
            _ => self.warn("Шаг изменился. Обновляем данные…"),
        }
        if let Some((op, until)) = self.auto_after {
            let ready = match op {
                "network" => self.online(),
                "assistant" => yes(&self.data, "assistantReady"),
                "music" => yes(&self.data, "musicReady"),
                _ => false,
            };
            if ready && self.busy.is_none() {
                self.auto_after = None;
                self.action(op);
            } else if now >= until {
                self.auto_after = None;
                self.network_result = false;
                self.warn("Нет подтверждения от станции. Проверьте подключение.");
            }
        }
        true
    }

    pub fn response(&mut self, request: Request, payload: Option<Value>, now: u64) {
        let Request {
            kind, id, revision, ..
        } = request;
        if kind == Kind::Status {
            self.status_pending = false;
        }
        if self.busy == Some(kind) {
            self.busy = None;
        }
        if kind == Kind::Scan {
            self.scanning = false;
        }
        if kind != Kind::Status && revision != self.version() && id < self.last_applied {
            return;
        }
        if kind != Kind::Status && kind != Kind::Poll {
            self.dirty = true;
        }
        if matches!(kind, Kind::Action(_) | Kind::Status) {
            let connecting = if kind == Kind::Action("connecting") {
                self.pending_connect.take()
            } else {
                None
            };
            if let Some(v) = payload {
                let allowed = yes(&v, "ok");
                if self.receive(v, now, id) {
                    if let Some(body) =
                        connecting.filter(|_| allowed && self.stage == Stage::Network)
                    {
                        self.enqueue(Kind::Connect, "/api/wifi/connect", Some(body));
                    }
                    return;
                }
            }
            if id >= self.last_applied {
                self.first_failure.get_or_insert(now);
                self.next_status = now + 900;
                self.dirty = true;
            }
            return;
        }
        let v = payload.unwrap_or(Value::Null);
        let ok = v.is_object()
            && !matches!(v.get("ok"), Some(Value::Bool(false)))
            && txt(&v, "error").is_empty();
        match kind {
            Kind::Scan if self.stage == Stage::Network => {
                self.networks = v["networks"]
                    .as_array()
                    .into_iter()
                    .flatten()
                    .filter_map(Network::parse)
                    .take(100)
                    .collect();
                if self.networks.is_empty() && !self.online() {
                    self.warn("Сетей пока нет. Обновите список или введите название.");
                }
            }
            Kind::Connect if self.stage == Stage::Network => {
                if ok {
                    self.network_result = true;
                    self.after("network", now);
                } else {
                    self.warn("Не удалось подключиться. Проверьте пароль и сигнал сети.");
                }
            }
            Kind::Key if self.stage == Stage::Assistant => {
                if ok {
                    self.after("assistant", now);
                } else {
                    self.warn("Не удалось сохранить модель. Проверьте параметры.");
                }
            }
            Kind::Pair if self.stage == Stage::Remote => {
                self.warn(if ok {
                    "Ищем пульт…"
                } else {
                    "Не удалось запустить поиск. Повторите попытку."
                });
            }
            Kind::Radio | Kind::Code | Kind::Poll if self.stage == Stage::Music => {
                // Only a new station snapshot may publish the PIN or confirm sign-in.
                self.next_status = 0;
                if !ok && txt(&v, "error") != "stale" && kind != Kind::Poll {
                    self.warn("Станция не ответила. Повторите попытку.");
                }
            }
            _ => {}
        }
    }
}
