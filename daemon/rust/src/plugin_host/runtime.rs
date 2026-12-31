//! Service ownership is per installed plugin generation. No child is launched
//! on an HTTP worker, and no process or socket wait holds the host mutex.
use super::{Extension, Host, ffi, manifest::Service, process::Process, transport};
use openstation_plugin_ipc::Endpoint;
use serde_json::json;
use std::io;
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::sync::{
    Arc, Condvar, Mutex,
    atomic::{AtomicU64, Ordering},
    mpsc,
};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const CAP: usize = 8;
const IDLE_MS: u64 = 25_000;
pub(super) type Result<T> = std::result::Result<T, &'static str>;

#[derive(Default)]
pub(super) struct Runtime {
    pub root: Option<PathBuf>,
    tasks: Vec<JoinHandle<()>>,
}

#[derive(Default)]
enum State {
    #[default]
    Boot,
    Active(Arc<Endpoint>),
    Failed(&'static str),
    Stopped,
}

#[derive(Default)]
struct Shared {
    state: Mutex<State>,
    changed: Condvar,
    activity: AtomicU64,
}

impl Shared {
    fn set(&self, state: State) {
        let mut current = self.state.lock().unwrap_or_else(|e| e.into_inner());
        if matches!(*current, State::Stopped) {
            return;
        }
        *current = state;
        drop(current);
        self.changed.notify_all();
    }
}

pub(super) struct Worker {
    stop: mpsc::Sender<&'static str>,
    shared: Arc<Shared>,
}
#[derive(Clone)]
pub(super) struct Request(Arc<Shared>);

impl Worker {
    pub(super) fn owns(&self, request: &Request) -> bool {
        Arc::ptr_eq(&self.shared, &request.0)
            && !matches!(
                *self.shared.state.lock().unwrap_or_else(|e| e.into_inner()),
                State::Stopped | State::Failed(_)
            )
    }
    fn stopping(&self, event: &'static str) {
        let _ = self.stop.send(event);
        self.shared.set(State::Stopped);
    }
    pub fn status(&self) -> &'static str {
        match &*self.shared.state.lock().unwrap_or_else(|e| e.into_inner()) {
            State::Boot => "starting",
            State::Active(_) => "ready",
            State::Failed(reason) => reason,
            State::Stopped => "stopped",
        }
    }
}

impl Request {
    pub fn touch(&self) {
        self.0.activity.store(ffi::now(), Ordering::Release);
    }
    pub fn connect(&self) -> Result<UnixStream> {
        self.touch();
        let guard = self.0.state.lock().unwrap_or_else(|e| e.into_inner());
        let (state, _) = self
            .0
            .changed
            .wait_timeout_while(guard, Duration::from_secs(3), |v| matches!(v, State::Boot))
            .unwrap_or_else(|e| e.into_inner());
        match &*state {
            State::Active(endpoint) => endpoint.connect().map_err(|_| "service_busy"),
            State::Failed(why) => Err(why),
            State::Stopped => Err("service_stopped"),
            State::Boot => Err("service_starting"),
        }
    }
}

impl Runtime {
    pub fn ensure(&mut self, entry: &mut Extension) -> Result<Request> {
        let spec = entry.contract.service.as_ref().ok_or("no_service")?;
        if !entry.enabled {
            return Err("plugin_disabled");
        }
        if let Some(worker) = &entry.worker {
            if worker.status() != "stopped" {
                return Ok(Request(worker.shared.clone()));
            }
        }
        let root = self.root.clone().ok_or("host_inactive")?;
        self.tasks.retain(|t| !t.is_finished());
        if self.tasks.len() >= CAP {
            return Err("service_limit");
        }
        let id = entry.contract.id.clone();
        let spec = spec.clone();
        let first = entry.events.back().map(|(_, n)| *n).unwrap_or("onStart");
        let (stop, rx) = mpsc::channel();
        let shared = Arc::new(Shared::default());
        let state = shared.clone();
        let request = Request(shared.clone());
        request.touch();
        let job = thread::Builder::new()
            .name("os.plugin".into())
            .spawn(move || {
                supervise(&root, &id, &spec, &state, rx, first);
            })
            .map_err(|_| "service_spawn_failed")?;
        self.tasks.push(job);
        entry.worker = Some(Worker { stop, shared });
        Ok(request)
    }
    pub fn drain(&mut self) -> Vec<JoinHandle<()>> {
        self.root = None;
        std::mem::take(&mut self.tasks)
    }
}

impl Host {
    pub fn shutdown_services(&mut self) -> Vec<JoinHandle<()>> {
        for ext in self.extensions.values_mut() {
            ext.stop_service("onStop");
        }
        self.runtime.drain()
    }
}
impl Extension {
    pub fn stop_service(&mut self, event: &'static str) {
        if let Some(w) = self.worker.take() {
            w.stopping(event);
        }
    }
}

fn send_event(p: &Process, event: &str, id: &str) {
    if let Ok(link) = p.endpoint.connect() {
        let _ = transport::call(
            link,
            "lifecycle",
            &json!({"event":event,"id":id}),
            Duration::from_millis(450),
        );
    }
}

fn supervise(
    root: &Path,
    id: &str,
    spec: &Service,
    shared: &Arc<Shared>,
    stop: mpsc::Receiver<&'static str>,
    first: &'static str,
) {
    let mut failures = 0;
    let mut event = first;
    loop {
        if !matches!(stop.try_recv(), Err(mpsc::TryRecvError::Empty)) {
            shared.set(State::Stopped);
            return;
        }
        let mut process = match Process::spawn(root, id, spec) {
            Ok(p) => p,
            Err(e) => {
                let reason = match e.kind() {
                    io::ErrorKind::NotFound => "missing_service_or_pin",
                    io::ErrorKind::PermissionDenied => "service_not_trusted",
                    _ => "service_start_failed",
                };
                shared.set(State::Failed(reason));
                return;
            }
        };
        let bridge = match process.broker.take() {
            Some(socket) => {
                match super::interop::link::spawn(socket, id, Request(shared.clone())) {
                    Ok(link) => Some(link),
                    Err(_) => {
                        shared.set(State::Failed("interop_start_failed"));
                        return;
                    }
                }
            }
            None => None,
        };
        send_event(&process, event, id);
        shared.set(State::Active(process.endpoint.clone()));
        let start = Instant::now();
        let success = loop {
            let stop_event = match stop.recv_timeout(Duration::from_millis(300)) {
                Ok(event) => Some(event),
                Err(mpsc::RecvTimeoutError::Disconnected) => Some("onStop"),
                Err(mpsc::RecvTimeoutError::Timeout)
                    if !spec.autostart
                        && ffi::now().saturating_sub(shared.activity.load(Ordering::Acquire))
                            >= IDLE_MS =>
                {
                    Some("onStop")
                }
                _ => None,
            };
            if let Some(event) = stop_event {
                shared.set(State::Stopped);
                send_event(&process, event, id);
                process.stop(spec.stop_ms);
                return;
            }
            match process.exited() {
                Ok(Some(ok)) => break ok,
                Ok(None) => {}
                Err(_) => break false,
            }
        };
        drop(bridge);
        if start.elapsed() >= Duration::from_secs(60) {
            failures = 0;
        }
        if success || !spec.restart || failures == 3 {
            shared.set(State::Failed(if success {
                "service_exited"
            } else {
                "service_crashed"
            }));
            return;
        }
        shared.set(State::Boot);
        let backoff = Duration::from_millis(500 << failures);
        failures += 1;
        if !matches!(
            stop.recv_timeout(backoff),
            Err(mpsc::RecvTimeoutError::Timeout)
        ) {
            shared.set(State::Stopped);
            return;
        }
        event = "onStart";
    }
}
