use super::{Report, Settings, Shared, delay, probe};
use crate::plugin_host::Engine;
use crate::proxy::{fetch, source::pin, xray};
use std::io::Read;
use std::net::{Ipv4Addr, TcpListener};
use std::sync::Arc;
use std::time::{Duration, Instant};

const NO_ENGINE: &str = "Xray не установлен или не прошёл проверку. Установите проверенный файл либо выберите локальный прокси.";
const NO_NODES: &str =
    "Не удалось определить адреса узлов. Проверьте подписку и подключение к сети.";
const FAILED: &str = "Xray не запустился. Проверьте версию, параметры узлов и выбранный порт.";
const EXITED: &str = "Xray остановился. Станция восстановит соединение автоматически.";

pub(super) fn run(shared: &Shared) {
    while let Some((revision, settings)) = shared.next() {
        let mut failures = 0u32;
        while shared.current(revision) {
            let since = Instant::now();
            let Err(error) = attempt(shared, revision, &settings) else {
                break;
            };
            if since.elapsed() >= Duration::from_secs(120) {
                failures = 0;
            }
            failures = failures.saturating_add(1);
            let retry = if error == NO_ENGINE {
                300
            } else {
                delay(failures)
            };
            if !shared.publish(
                revision,
                Report {
                    error: Some(error),
                    retry,
                    ..Report::default()
                },
            ) || !shared.wait(revision, Duration::from_secs(retry))
            {
                break;
            }
            if !shared.publish(revision, Report::default()) {
                break;
            }
        }
    }
}

fn attempt(shared: &Shared, revision: u64, settings: &Settings) -> Result<(), &'static str> {
    // Check local prerequisites before sending a subscription URL anywhere.
    let engine = Engine::trusted().map_err(|_| NO_ENGINE)?;
    let socket = TcpListener::bind((Ipv4Addr::LOCALHOST, settings.port))
        .map_err(|_| "Порт VLESS занят. Закройте другое приложение или укажите свободный порт.")?;
    let stopped = || !shared.current(revision);
    if stopped() {
        return Ok(());
    }
    let candidates = settings.source.nodes(settings.max_nodes, fetch::download)?;
    let start = Instant::now();
    let nodes = pin::outbound(candidates, |host| {
        let remaining = Duration::from_secs(8).checked_sub(start.elapsed())?;
        crate::dns::lookup_addresses(
            host,
            443,
            remaining.min(Duration::from_secs(2)),
            Some(&stopped),
        )
    });
    if stopped() {
        return Ok(());
    }
    if nodes.is_empty() {
        return Err(NO_NODES);
    }

    let mut random = [0; 32];
    std::fs::File::open("/dev/urandom")
        .and_then(|mut file| file.read_exact(&mut random))
        .map_err(|_| "Не удалось защитить локальное подключение к Xray.")?;
    let password = xray::login(&random);
    let auth: Arc<str> = xray::basic(&password).into();
    let document = xray::document(settings, &nodes, &password)?;
    let bytes = serde_json::to_vec(&document).map_err(|_| FAILED)?;
    let count = nodes.len();
    drop((nodes, document, password));
    if stopped() {
        return Ok(());
    }
    drop(socket);
    let mut child = engine.start(&bytes).map_err(|_| FAILED)?;
    drop(bytes);

    let started = Instant::now();
    loop {
        if !child.alive() || started.elapsed() > Duration::from_secs(5) {
            return Err(FAILED);
        }
        if !shared.wait(revision, Duration::from_millis(100)) {
            return Ok(());
        }
        if probe::challenge(settings.port) && child.alive() {
            break;
        }
    }
    if !shared.publish(
        revision,
        Report {
            auth: Some(auth),
            count,
            ..Report::default()
        },
    ) {
        return Ok(());
    }
    // Process liveness is local; do not generate probe traffic from here.
    // The engine compares nodes only when there is more than one candidate.
    while shared.wait(revision, Duration::from_secs(2)) {
        if !child.alive() {
            return Err(EXITED);
        }
    }
    Ok(())
}
