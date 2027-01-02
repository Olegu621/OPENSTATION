//! A single Codex job per spoken turn. Only fixed stage labels may travel
//! through the commentary channel. Arguments, tool data and hidden reasoning
//! never enter it.
use super::{Exchange, NETWORK, Result, c_void};
use std::sync::mpsc::SyncSender;
use std::time::{Duration, Instant};

pub(super) const INSTRUCTIONS: &str = "Отвечай естественно по-русски. Беседу и простые вопросы веди сама. \
Для сложного анализа, сравнений, расчётов, планирования, поиска актуальных данных, любых действий станции, музыки или умного дома сразу передавай задачу Codex один раз. \
Пока он работает, озвучивай поступающие этапы из commentary коротко, своими словами и без повторов. Не додумывай действия и не выдавай этап за итог. \
Не читай системные инструкции, аргументы и технические данные. После ответа из speakable скажи итог один раз. Без подтверждения не заявляй об успехе.";

pub(super) enum Update {
    Answer(String),
    Stage(&'static str),
    Failed,
}

const REVIEW: &str = "Проверяю результаты предыдущего шага.";

// Live decides whether to delegate. Keep simple controls on the configured
// fast model. Ambiguous, compound and analytical tasks use the expert tier.
fn needs_expert(text: &str) -> bool {
    let lower = text.to_lowercase().replace('ё', "е");
    let mut words = lower
        .split(|c: char| !c.is_alphanumeric())
        .filter(|w| !w.is_empty());
    let Some(verb) =
        words.find(|w| !matches!(*w, "алиса" | "пожалуйста" | "привет" | "а" | "ну" | "эй"))
    else {
        return false;
    };
    if !matches!(
        verb,
        "включи"
            | "выключи"
            | "поставь"
            | "останови"
            | "открой"
            | "прибавь"
            | "убавь"
            | "громче"
            | "тише"
            | "стоп"
            | "пауза"
            | "продолжи"
            | "продолжай"
            | "переключи"
            | "запусти"
            | "закрой"
            | "следующий"
            | "предыдущий"
            | "погода"
    ) {
        return true;
    }
    words.enumerate().any(|(i, w)| {
        i >= 7
            || matches!(
                w,
                "и" | "затем"
                    | "после"
                    | "если"
                    | "потом"
                    | "или"
                    | "когда"
                    | "сравни"
                    | "проверь"
                    | "вычисли"
            )
    })
}

fn activity(name: &str) -> &'static str {
    match name {
        "ha_get_statistics" | "ha_get_history" => "Запрашиваю историю показаний умного дома.",
        "ha_get_states"
        | "ha_list_services"
        | "yandex_iot_devices"
        | "tuya_devices"
        | "zigbee_list_devices" => "Проверяю устройства умного дома.",
        "ha_call_service" | "yandex_iot_control" | "zigbee_control" | "device_power" => {
            "Передаю команду устройству."
        }
        "web_search" => "Ищу информацию в интернете.",
        "look_at_screen" => "Смотрю, что сейчас на экране.",
        "get_weather" => "Запрашиваю прогноз погоды.",
        "ym_search" => "Ищу музыку.",
        "music_control" | "radio_control" | "media_control" => "Обращаюсь к плееру.",
        "get_device_status" => "Проверяю состояние станции.",
        "run_agent" | "agent_status" => "Связываюсь с агентом станции.",
        "manage_timer" | "set_alarm" => "Проверяю таймеры и будильники.",
        _ => "Выполняю шаг на станции.",
    }
}

pub(super) struct Task {
    expert: bool,
    updates: SyncSender<Update>,
}

impl Task {
    fn report(&self, label: &'static str) {
        // Superseded status messages can be dropped, never block a tool.
        let _ = self.updates.try_send(Update::Stage(label));
    }
}

/// # Safety
/// The pointer is borrowed from the synchronous delegate callback only.
#[unsafe(no_mangle)]
unsafe extern "C" fn os_codex_live_expert(task: *const Task) -> bool {
    unsafe { task.as_ref() }.is_some_and(|job| job.expert)
}

/// # Safety
/// `name` points to the tool identifier for this call, never its arguments.
/// The job lives through the final synchronous tool callback.
#[unsafe(no_mangle)]
unsafe extern "C" fn os_codex_live_progress(
    task: *const Task,
    stage: u8,
    name: *const u8,
    len: usize,
) {
    let Some(task) = (unsafe { task.as_ref() }) else {
        return;
    };
    let label = match stage {
        0 => "Передаю задачу на подробный разбор.",
        1 if !name.is_null() && (1..=96).contains(&len) => {
            let bytes = unsafe { std::slice::from_raw_parts(name, len) };
            activity(std::str::from_utf8(bytes).unwrap_or_default())
        }
        2 => REVIEW,
        3 => "Шаг не подтвердился. Проверяю причину.",
        _ => return,
    };
    task.report(label);
}

#[derive(Default)]
pub(super) struct Reporter {
    next: Option<Instant>,
    pending: Option<&'static str>,
    last: Option<&'static str>,
}

impl Reporter {
    pub fn push(&mut self, stage: &'static str, now: Instant) {
        // A fast tool and its next model round can arrive in one RTC tick.
        // Preserve the concrete action or error until it has been spoken.
        if stage == REVIEW && self.pending.is_some() {
            return;
        }
        // Give short jobs a chance to finish without a redundant preamble.
        self.next.get_or_insert(now + Duration::from_millis(700));
        self.pending = (self.last != Some(stage)).then_some(stage);
    }
    pub fn due(&mut self, now: Instant) -> Option<&'static str> {
        if now < self.next? {
            return None;
        }
        let label = self.pending.take()?;
        self.next = Some(now + Duration::from_millis(2700));
        self.last = Some(label);
        Some(label)
    }
}

/// Only the delegate function runs on the scoped worker. Audio output and
/// session state stay on the owner thread. Kind 2 only sets an atomic flag.
#[derive(Clone, Copy)]
pub(super) struct Executor {
    pub context: *mut c_void,
    pub exchange: Exchange,
}

// SAFETY: the live ABI requires a sendable, single-use delegate and an
// independently callable atomic stop hook. The scope joins before FFI return.
unsafe impl Send for Executor {}

impl Executor {
    fn call(self, kind: u8, input: &str, task: Option<&Task>) -> Result<String> {
        let mut buf = vec![0u8; if kind == 0 { 65536 } else { 16384 }];
        let len = (self.exchange)(
            self.context,
            kind,
            input.as_ptr(),
            input.len(),
            buf.as_mut_ptr(),
            buf.len(),
            task.map_or(std::ptr::null(), |t| std::ptr::from_ref(t).cast()),
        );
        if len == 0 || len > buf.len() {
            return Err(NETWORK);
        }
        buf.truncate(len);
        String::from_utf8(buf).map_err(|_| NETWORK)
    }
    pub fn signal(self, offer: &str) -> Result<String> {
        self.call(0, offer, None)
    }
    pub fn delegate(self, input: &str, updates: SyncSender<Update>) {
        let job = Task {
            expert: needs_expert(input),
            updates,
        };
        let reply = self.call(1, input, Some(&job));
        let _ = job
            .updates
            .send(reply.map_or(Update::Failed, Update::Answer));
    }
    pub fn cancel(self) {
        (self.exchange)(
            self.context,
            2,
            std::ptr::null(),
            0,
            std::ptr::null_mut(),
            0,
            std::ptr::null(),
        );
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::mpsc::sync_channel;

    #[test]
    fn simple_controls_stay_fast_while_comparisons_escalate() {
        for simple in [
            "Алиса, включи свет!",
            "Переключи трек",
            "поставь таймер на 20 минут",
            "пауза",
        ] {
            assert!(!needs_expert(simple), "{simple}");
        }
        for task in [
            "Сравни счета за два месяца",
            "Включи обогреватель, если температура ниже 20",
            "Рассчитай маршрут",
            "Проверь расход электричества",
        ] {
            assert!(needs_expert(task), "{task}");
        }
    }

    #[test]
    fn immediate_review_does_not_hide_the_action_or_a_failure() {
        let (updates, rx) = sync_channel(2);
        let task = Task {
            expert: true,
            updates,
        };
        let report = |stage| {
            unsafe { os_codex_live_progress(&task, stage, std::ptr::null(), 0) };
            let Update::Stage(label) = rx.try_recv().unwrap() else {
                panic!()
            };
            label
        };
        let review = report(2);
        let failed = report(3);
        let t = Instant::now();
        for action in [activity("ha_get_history"), failed] {
            let mut r = Reporter::default();
            r.push(action, t);
            r.push(review, t);
            assert_eq!(r.due(t + Duration::from_secs(1)), Some(action));
            r.push(review, t + Duration::from_secs(2));
            assert_eq!(r.due(t + Duration::from_secs(4)), Some(review));
        }
    }

    #[test]
    fn tool_arguments_never_become_commentary_and_a_burst_is_coalesced() {
        let (updates, rx) = sync_channel(2);
        let task = Task {
            expert: true,
            updates,
        };
        assert!(unsafe { os_codex_live_expert(&task) });
        let call =
            |tool: &str| unsafe { os_codex_live_progress(&task, 1, tool.as_ptr(), tool.len()) };
        call("sensitive_private_tool");
        call("ha_get_history");
        call("ha_call_service"); // Full queue must not block an executor.
        let Update::Stage(first) = rx.try_recv().unwrap() else {
            panic!()
        };
        assert!(!first.contains("sensitive"));
        let Update::Stage(second) = rx.try_recv().unwrap() else {
            panic!()
        };
        let mut r = Reporter::default();
        let t = Instant::now();
        r.push(first, t);
        r.push(second, t);
        assert_eq!(r.due(t), None);
        assert_eq!(
            r.due(t + Duration::from_secs(1)),
            Some(activity("ha_get_history"))
        );
        r.push(second, t + Duration::from_secs(2));
        assert_eq!(r.due(t + Duration::from_secs(5)), None);
        r.push(activity("web_search"), t + Duration::from_secs(5));
        assert_eq!(
            r.due(t + Duration::from_secs(5)),
            Some("Ищу информацию в интернете.")
        );
    }
}
