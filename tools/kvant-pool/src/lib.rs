//! Single-coordinator executor for the optional local model. Matrix rows are
//! disjoint. A dispatch never returns while a thread is still using its inputs.
use std::ffi::c_void;
use std::sync::atomic::{AtomicPtr, AtomicUsize, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

type Kernel = unsafe extern "C" fn(*mut c_void, u32, u32);
const STOP: usize = usize::MAX;

// Adjacent layers can be only a few microseconds apart. Spin very briefly
// before parking. An idle server has no timeout, polling or periodic wakeup.
#[derive(Default)]
struct Signal {
    value: AtomicUsize,
    waiting: AtomicUsize,
    lock: Mutex<()>,
    changed: Condvar,
}

impl Signal {
    fn wait_while(&self, predicate: impl Fn(usize) -> bool) -> usize {
        // A time bound keeps this independent of CPU frequency. Check in
        // blocks to avoid a clock read for each poll of the atomic.
        let start = Instant::now();
        loop {
            for _ in 0..128 {
                let v = self.value.load(Ordering::Acquire);
                if !predicate(v) {
                    return v;
                }
                std::hint::spin_loop();
            }
            if start.elapsed() >= Duration::from_micros(800) {
                break;
            }
        }
        let mut guard = self.lock.lock().unwrap_or_else(|e| e.into_inner());
        // Pair these operations with publish: either the waiter sees the
        // new value, or the publisher sees a waiter and takes the mutex.
        self.waiting.fetch_add(1, Ordering::SeqCst);
        let value = loop {
            let v = self.value.load(Ordering::SeqCst);
            if !predicate(v) {
                break v;
            }
            guard = self.changed.wait(guard).unwrap_or_else(|e| e.into_inner());
        };
        self.waiting.fetch_sub(1, Ordering::SeqCst);
        value
    }

    fn notify(&self) {
        if self.waiting.load(Ordering::SeqCst) != 0 {
            let _guard = self.lock.lock().unwrap_or_else(|e| e.into_inner());
            self.changed.notify_all();
        }
    }

    fn publish(&self, value: usize) {
        self.value.store(value, Ordering::SeqCst);
        self.notify();
    }
}

struct Batch {
    kernel: Kernel,
    input: AtomicPtr<c_void>,
    width: AtomicUsize,
    generation: Signal,
    remaining: Signal,
}

impl Batch {
    fn run(&self, lane: u32) {
        // SAFETY: dispatch publishes one job at a time and waits for every
        // lane. The callback may only write the rows owned by this lane.
        unsafe {
            (self.kernel)(
                self.input.load(Ordering::Relaxed),
                lane,
                self.width.load(Ordering::Relaxed) as u32,
            );
        }
    }

    fn worker(&self, lane: u32) {
        let mut seen = 0;
        loop {
            seen = self.generation.wait_while(|v| v == seen);
            if seen == STOP {
                return;
            }
            self.run(lane);
            // The final decrement joins all previous writes before waking
            // the caller, including writes by workers that finished earlier.
            if self.remaining.value.fetch_sub(1, Ordering::SeqCst) == 1 {
                self.remaining.notify();
            }
        }
    }
}

pub struct Pool {
    batch: Arc<Batch>,
    handles: Vec<JoinHandle<()>>,
    generation: usize,
}

impl Pool {
    fn new(width: u32, kernel: Kernel) -> Self {
        let batch = Arc::new(Batch {
            kernel,
            input: AtomicPtr::new(std::ptr::null_mut()),
            width: AtomicUsize::new(1),
            generation: Signal::default(),
            remaining: Signal::default(),
        });
        let mut handles = Vec::new();
        // Keep thread creation failure recoverable. The coordinator always
        // participates, including when it must handle every row by itself.
        for lane in 1..width.clamp(1, 8) {
            let state = Arc::clone(&batch);
            let worker = thread::Builder::new().name(format!("kv.matrix{lane}"));
            let Ok(handle) = worker.spawn(move || state.worker(lane)) else {
                break;
            };
            handles.push(handle);
        }
        batch.width.store(handles.len() + 1, Ordering::Relaxed);
        Self {
            batch,
            handles,
            generation: 0,
        }
    }

    unsafe fn dispatch(&mut self, input: *mut c_void) {
        self.batch.input.store(input, Ordering::Relaxed);
        self.batch
            .remaining
            .value
            .store(self.handles.len(), Ordering::Relaxed);
        self.generation = if self.generation == STOP - 1 {
            1
        } else {
            self.generation + 1
        };
        self.batch.generation.publish(self.generation);
        self.batch.run(0);
        self.batch.remaining.wait_while(|v| v != 0);
        self.batch
            .input
            .store(std::ptr::null_mut(), Ordering::Relaxed);
    }
}

impl Drop for Pool {
    fn drop(&mut self) {
        self.batch.generation.publish(STOP);
        for worker in self.handles.drain(..) {
            let _ = worker.join();
        }
    }
}

/// # Safety
/// The kernel must stay callable from all lanes until destroy, and never unwind.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_kv_create(width: u32, kernel: Kernel) -> *mut Pool {
    Box::into_raw(Box::new(Pool::new(width, kernel)))
}

/// # Safety
/// Pass a live pool with exclusive coordinator access. Input must remain valid
/// until return. The callback reads only immutable shared data and writes only
/// its partition. It must not re-enter the pool.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_kv_run(pool: *mut Pool, input: *mut c_void) {
    // SAFETY: dispatch is synchronous and the caller owns this pool.
    unsafe { (*pool).dispatch(input) };
}

/// # Safety
/// Pass a pointer returned by create once, after all dispatch calls, or null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_kv_destroy(pool: *mut Pool) {
    if !pool.is_null() {
        // SAFETY: unique ownership returns to Rust. Drop wakes and joins workers.
        drop(unsafe { Box::from_raw(pool) });
    }
}

#[cfg(test)]
mod tests;
