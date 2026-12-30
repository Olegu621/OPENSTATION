//! Public proxy view. The only copy of a subscription held by this editor
//! comes from a user's current input. No URL is accepted in a status field.
use serde_json::{Value, json};
#[cfg(test)]
mod tests;

pub const ID: &str = "vpn-proxy";
pub const SERVICES: [(&str, &str); 3] = [
    ("gemini", "Gemini"),
    ("openai", "OpenAI"),
    ("telegram", "Telegram"),
];
pub const METHODS: [(&str, &str); 3] = [
    ("http", "HTTP CONNECT"),
    ("socks5", "SOCKS5"),
    ("vless", "VLESS"),
];
pub const UNKNOWN: &str = "Станция не подтвердила изменения. Обновите данные.";
pub const CONFLICT: &str = "Настройки изменились на другом устройстве. Обновите данные.";
pub const NO_ENGINE: &str =
    "Для VLESS нужен Xray на станции. Можно сохранить настройки и включить прокси позже.";

#[derive(Clone, PartialEq, Eq)]
pub struct Profile {
    pub method: usize,
    pub port: u16,
    pub nodes: u8,
    pub services: [bool; 3],
}
impl Profile {
    pub fn managed(&self) -> bool {
        self.method == 2
    }
    pub fn labels(&self) -> String {
        SERVICES
            .iter()
            .enumerate()
            .filter(|(i, _)| self.services[*i])
            .map(|(_, (_, name))| *name)
            .collect::<Vec<_>>()
            .join(", ")
    }
    fn read(value: &Value) -> Option<Self> {
        let method = METHODS
            .iter()
            .position(|(id, _)| value["protocol"] == *id)?;
        let port = u16::try_from(value["port"].as_u64()?).ok()?;
        let nodes = u8::try_from(value["maxNodes"].as_u64()?).ok()?;
        let mut services = [false; 3];
        for (i, (key, _)) in SERVICES.iter().enumerate() {
            services[i] = value[*key].as_bool()?;
        }
        if value.get("subscriptionUrls").is_some() {
            return None;
        }
        let profile = Self {
            method,
            port,
            nodes,
            services,
        };
        profile.check().ok()?;
        Some(profile)
    }
    pub fn check(&self) -> Result<(), &'static str> {
        if self.method >= METHODS.len() {
            return Err("Выберите способ подключения.");
        }
        if self.port < 1024 || matches!(self.port, 8080 | 8086) {
            return Err("Укажите порт от 1024 до 65535. Порты 8080 и 8086 заняты станцией.");
        }
        if !(1..=16).contains(&self.nodes) {
            return Err("Число узлов должно быть от 1 до 16.");
        }
        if !self.services.contains(&true) {
            return Err("Выберите хотя бы один сервис.");
        }
        Ok(())
    }
}
#[derive(Clone)]
pub struct Status {
    pub enabled: bool,
    pub credential: bool,
    pub engine: bool,
    pub profile: Profile,
    pub revision: String,
    pub phase: String,
    pub count: u8,
    pub error: String,
    pub opened: u64,
    pub failed: u64,
    pub delay: u64,
}
impl Status {
    pub fn read(data: &Value) -> Option<Self> {
        let rev = data["revision"].as_str()?;
        if rev.len() != 16 || !rev.bytes().all(|c| c.is_ascii_hexdigit()) {
            return None;
        }
        let enabled = data["enabled"].as_bool()?;
        let profile = Profile::read(&data["profile"])?;
        let phase = data["phase"].as_str()?;
        let valid = match phase {
            "off" => !enabled,
            "external" => enabled && !profile.managed(),
            "starting" | "waiting" | "running" => enabled && profile.managed(),
            "invalid" => enabled,
            _ => false,
        };
        if !valid {
            return None;
        }
        let error = data["error"].as_str().unwrap_or("");
        let error = if error.contains("://") || error.len() > 640 {
            UNKNOWN
        } else {
            error
        };
        Some(Self {
            enabled,
            profile,
            credential: data["hasSource"].as_bool()?,
            engine: data["hasEngine"].as_bool()?,
            revision: rev.to_owned(),
            phase: phase.to_owned(),
            count: data["nodes"].as_u64()?.min(16) as u8,
            delay: data["retrySeconds"].as_u64()?.min(300),
            opened: data["opened"].as_u64()?,
            failed: data["failed"].as_u64()?,
            error: error.to_owned(),
        })
    }
    pub fn description(&self) -> String {
        if !self.error.is_empty() {
            return self.error.clone();
        }
        if !self.enabled {
            return "HTTP, SOCKS5 или VLESS для Gemini, OpenAI и Telegram.".into();
        }
        let services = self.profile.labels();
        match self.phase.as_str() {
            "starting" => format!("Запускаем Xray для {services}…"),
            "running" => format!("VLESS · {services} · узлов {}", self.count),
            "external" => format!(
                "{} · {services} · порт {}",
                METHODS[self.profile.method].1, self.profile.port
            ),
            _ => UNKNOWN.to_owned(),
        }
    }
    pub fn settings(
        &self,
        draft: Profile,
        secret: &str,
        remove: bool,
        activate: bool,
    ) -> Result<Save, &'static str> {
        draft.check()?;
        let mut fields = json!({"baseRevision":self.revision,"protocol":METHODS[draft.method].0,"port":draft.port,"maxNodes":draft.nodes});
        for (i, (key, _)) in SERVICES.iter().enumerate() {
            fields[key] = draft.services[i].into();
        }
        let secret = secret.trim();
        let credential = if remove {
            fields["subscriptionUrls"] = Value::Null;
            false
        } else if draft.managed() && !secret.is_empty() {
            if secret.len() > 24 * 1024
                || secret
                    .chars()
                    .any(|c| c.is_control() && c != '\n' && c != '\r')
            {
                return Err("Проверьте ссылку. Максимальный размер — 24 КБ.");
            }
            if secret.contains("://")
                && !secret.starts_with("https://")
                && !secret.starts_with("vless://")
            {
                return Err("Подойдёт ссылка VLESS или прямая HTTPS-ссылка на подписку.");
            }
            fields["subscriptionUrls"] = secret.into();
            true
        } else {
            self.credential
        };
        if draft.managed() {
            if !credential {
                return Err(
                    "Добавьте ссылку VLESS или подписку. Для удаления выберите другой способ подключения.",
                );
            }
            if (self.enabled || activate) && !self.engine {
                return Err(NO_ENGINE);
            }
        }
        Ok(Save {
            profile: draft,
            credential,
            body: json!({"id":ID,"settings":fields}),
        })
    }
    pub fn confirm(
        &self,
        reply: &Value,
        save: Option<&Save>,
        enabled: bool,
    ) -> Result<Self, &'static str> {
        let item = &reply["plugin"];
        if reply["ok"] != true
            || reply["id"] != ID
            || item["id"] != ID
            || item["enabled"] != enabled
        {
            return Err(UNKNOWN);
        }
        let result = Self::read(&item["runtime"]).ok_or(UNKNOWN)?;
        if result.enabled != enabled || result.revision == self.revision {
            return Err(UNKNOWN);
        }
        let (p, cred) = save.map_or((&self.profile, self.credential), |s| {
            (&s.profile, s.credential)
        });
        if &result.profile != p || result.credential != cred {
            return Err(CONFLICT);
        }
        Ok(result)
    }
}

pub struct Save {
    profile: Profile,
    credential: bool,
    pub body: Value,
}
