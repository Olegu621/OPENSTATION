//! One dedicated receive loop per opted-in service. It blocks while idle,
//! never holds the registry lock across service I/O, and stops on teardown.
use super::{
    VERSION,
    broker::{Plan, RESULT_LIMIT, Response},
};
use crate::plugin_host::{
    ffi,
    runtime::{Request, Result},
    transport,
};
use serde_json::{Value, json};
use std::io;
use std::net::Shutdown;
use std::os::unix::net::UnixDatagram;
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const REQUEST_LIMIT: usize = 8192;
const QUOTA: u32 = 32;

pub(in crate::plugin_host) struct Bridge {
    socket: UnixDatagram,
    task: Option<JoinHandle<()>>,
}

impl Drop for Bridge {
    fn drop(&mut self) {
        let _ = self.socket.shutdown(Shutdown::Both);
        if let Some(task) = self.task.take() {
            let _ = task.join();
        }
    }
}

pub(in crate::plugin_host) fn spawn(
    socket: UnixDatagram,
    id: &str,
    owner: Request,
) -> io::Result<Bridge> {
    let source = id.to_owned();
    let worker = socket.try_clone()?;
    worker.set_write_timeout(Some(Duration::from_millis(250)))?;
    let task = thread::Builder::new()
        .name("os.bus".into())
        .spawn(move || {
            let mut data = [0; REQUEST_LIMIT + 1];
            let mut since = Instant::now();
            let mut budget = QUOTA;
            loop {
                let n = match worker.recv(&mut data) {
                    Ok(0) => break,
                    Ok(n) => n,
                    Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                    Err(_) => break,
                };
                if since.elapsed() >= Duration::from_secs(1) {
                    since = Instant::now();
                    budget = QUOTA;
                }
                if n > REQUEST_LIMIT {
                    break;
                }
                let Ok(req) = serde_json::from_slice::<Value>(&data[..n]) else {
                    break;
                };
                let Some(sequence) = req["request"].as_u64() else {
                    break;
                };
                let mut answer = json!({"request":sequence, "version":VERSION});
                let result = if budget == 0 {
                    // Bound CPU use during a burst. Return an explicit failure
                    // instead of permanently stranding an otherwise healthy service.
                    thread::sleep(Duration::from_millis(25));
                    Err("rate_limited")
                } else {
                    budget -= 1;
                    handle(&owner, &source, &req)
                };
                match result {
                    Ok(value) if value.to_string().len() <= RESULT_LIMIT => {
                        answer["result"] = value
                    }
                    Ok(_) => answer["error"] = json!("result_too_large"),
                    Err(reason) => answer["error"] = json!(reason),
                }
                if worker.send(answer.to_string().as_bytes()).is_err() {
                    break;
                }
            }
            let _ = worker.shutdown(Shutdown::Both);
        })?;
    Ok(Bridge {
        socket,
        task: Some(task),
    })
}

fn handle(owner: &Request, caller: &str, req: &Value) -> Result<Value> {
    let (plan, target) = {
        let mut host = ffi::host();
        let worker = host.extensions.get(caller).and_then(|e| e.worker.as_ref());
        if !worker.is_some_and(|w| w.owns(owner)) {
            return Err("caller_revoked");
        }
        owner.touch();
        let plan = match host.message(caller, req)? {
            Response::Done(v) => return Ok(v),
            Response::Forward(p) => p,
        };
        let host = &mut *host;
        let runtime = &mut host.runtime;
        let target = host
            .extensions
            .get_mut(&plan.target)
            .ok_or("plugin_unavailable")
            .and_then(|ext| runtime.ensure(ext));
        (plan, target)
    };
    let result = target.and_then(|worker| forward(&plan, worker));
    ffi::host().finish(&plan, result)
}

fn forward(plan: &Plan, target: Request) -> Result<Value> {
    let socket = target.connect()?;
    // The target may have started on demand. Check both installations again
    // before sending anything across the boundary.
    if !ffi::host().current_call(plan) {
        return Err("call_revoked");
    }
    transport::call(socket, "host-action", &plan.payload, Duration::from_secs(2))
}
