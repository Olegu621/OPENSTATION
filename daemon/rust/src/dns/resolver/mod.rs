//! Bound libc lookups even if Android's netd never replies. A timed-out job
//! retains its slot until libc actually returns. No caller-owned state ever
//! goes to the worker. Reuse idle workers during a burst, then retire them.
#[cfg(any(target_os = "android", target_os = "linux"))]
mod ffi;
#[cfg(any(target_os = "android", target_os = "linux"))]
pub(crate) use ffi::lookup_addresses;
mod plan;
#[cfg(test)]
mod tests;

use std::collections::VecDeque;
use std::sync::{Arc, Condvar, Mutex, MutexGuard, mpsc};
use std::time::{Duration, Instant};

const CAPACITY: usize = 12;
const VERIFY_SLOTS: usize = 2;
const STOP_POLL: Duration = Duration::from_millis(25);
type Job = Box<dyn FnOnce() + Send>;

#[derive(Default)]
struct State {
    waiting: VecDeque<Job>,
    workers: usize,
    pending: usize,
    generation: u64,
    draining: usize,
}

struct Pool {
    state: Mutex<State>,
    changed: Condvar,
    idle: Duration,
}

impl Pool {
    fn new(idle: Duration) -> Arc<Self> {
        Arc::new(Self {
            state: Mutex::default(),
            changed: Condvar::new(),
            idle,
        })
    }

    fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(|e| e.into_inner())
    }

    fn worker(&self) {
        let mut state = self.lock();
        loop {
            if let Some(job) = state.waiting.pop_front() {
                drop(state);
                // The job releases its own slot before publishing the answer.
                job();
                state = self.lock();
                continue;
            }
            let (mut next, wait) = self
                .changed
                .wait_timeout(state, self.idle)
                .unwrap_or_else(|e| e.into_inner());
            if wait.timed_out() && next.waiting.is_empty() {
                next.workers -= 1;
                return;
            }
            state = next;
        }
    }

    fn submit(self: &Arc<Self>, verify: bool, make: impl FnOnce(u64) -> Job) -> bool {
        let mut state = self.lock();
        // Keep two slots reserved for checking a DNS change, including when
        // both the original and the replacement batches are still blocked.
        let limit = CAPACITY + state.draining.min(CAPACITY) + if verify { VERIFY_SLOTS } else { 0 };
        if state.pending >= limit {
            return false;
        }
        // Never enqueue behind an arbitrarily blocked syscall.
        if state.pending >= state.workers {
            let pool = Arc::clone(self);
            if std::thread::Builder::new()
                .name("os-dns".into())
                .stack_size(512 * 1024)
                .spawn(move || pool.worker())
                .is_err()
            {
                return false;
            }
            state.workers += 1;
        }
        let job = make(state.generation);
        state.pending += 1;
        state.waiting.push_back(job);
        drop(state);
        self.changed.notify_one();
        true
    }

    fn release(&self, generation: u64) {
        let mut state = self.lock();
        state.pending -= 1;
        if generation != state.generation {
            state.draining -= 1;
        }
    }

    fn recovered(&self) {
        let mut state = self.lock();
        if state.pending >= CAPACITY {
            state.generation = state.generation.wrapping_add(1);
            state.draining = state.pending;
        }
    }

    fn lookup<T: Send + 'static>(
        self: &Arc<Self>,
        timeout: Duration,
        verify: bool,
        cancelled: Option<&dyn Fn() -> bool>,
        work: impl FnOnce() -> T + Send + 'static,
    ) -> Option<T> {
        let deadline = Instant::now().checked_add(timeout)?;
        let stopped = || cancelled.is_some_and(|check| check());
        if timeout.is_zero() || stopped() {
            return None;
        }
        let (send, receive) = mpsc::sync_channel(1);
        let owner = Arc::clone(self);
        if !self.submit(verify, |generation| {
            Box::new(move || {
                let result = work();
                owner.release(generation);
                // Dropping a late answer here also releases its native resources.
                let _ = send.send(result);
            })
        }) {
            return None;
        }
        loop {
            let left = deadline.checked_duration_since(Instant::now())?;
            if stopped() {
                return None;
            }
            let slice = if cancelled.is_some() {
                left.min(STOP_POLL)
            } else {
                left
            };
            match receive.recv_timeout(slice) {
                Ok(value) if !stopped() && Instant::now() <= deadline => return Some(value),
                Err(mpsc::RecvTimeoutError::Timeout) => continue,
                _ => return None,
            }
        }
    }
}
