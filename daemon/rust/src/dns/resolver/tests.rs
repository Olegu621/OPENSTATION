use super::*;
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread;

const LONG: Duration = Duration::from_secs(3);

fn wait_until(check: impl Fn() -> bool) {
    let end = Instant::now() + LONG;
    while !check() {
        assert!(Instant::now() < end, "worker did not make progress");
        thread::sleep(Duration::from_millis(2));
    }
}

#[test]
fn no_work_on_abort_or_expired_deadline() {
    let pool = Pool::new(LONG);
    assert_eq!(pool.lookup(Duration::ZERO, false, None, || 1), None);
    assert_eq!(pool.lookup(LONG, true, Some(&|| true), || 2), None);
    assert_eq!(pool.lock().workers, 0);
}

#[test]
fn cancel_is_read_only_on_waiting_thread_and_late_answer_is_freed() {
    struct Late(mpsc::Sender<()>);
    impl Drop for Late {
        fn drop(&mut self) {
            let _ = self.0.send(());
        }
    }
    let pool = Pool::new(LONG);
    let id = thread::current().id();
    let (begin, begun) = mpsc::channel();
    let (release, finish) = mpsc::channel();
    let (notify, dropped) = mpsc::channel();
    let cancelled = || {
        assert_eq!(id, thread::current().id());
        begun.try_recv().is_ok()
    };
    let start = Instant::now();
    let answer = pool.lookup(LONG, false, Some(&cancelled), move || {
        begin.send(()).unwrap();
        let _ = finish.recv();
        Late(notify)
    });
    assert!(answer.is_none());
    assert!(start.elapsed() < Duration::from_secs(1));
    assert_eq!(pool.lock().pending, 1);
    release.send(()).unwrap();
    dropped.recv_timeout(LONG).unwrap();
    assert_eq!(pool.lock().pending, 0);
}

#[test]
fn hung_lookups_stay_bounded_across_multiple_verified_switches() {
    let pool = Pool::new(LONG);
    let blocked = |verify| {
        let (unblock, hold) = mpsc::channel::<()>();
        assert!(pool.submit(verify, |generation| {
            let p = Arc::clone(&pool);
            Box::new(move || {
                let _ = hold.recv();
                p.release(generation);
            })
        }));
        unblock
    };
    let old: Vec<_> = (0..CAPACITY).map(|_| blocked(false)).collect();
    assert_eq!(pool.lookup(LONG, false, None, || 10), None);
    assert_eq!(pool.lookup(LONG, true, None, || 11), Some(11));
    assert_eq!(pool.lock().draining, 0);
    pool.recovered();
    let next: Vec<_> = (0..CAPACITY).map(|_| blocked(false)).collect();
    pool.recovered();
    assert_eq!(pool.lookup(LONG, false, None, || 12), None);
    let reserved: Vec<_> = (0..VERIFY_SLOTS).map(|_| blocked(true)).collect();
    assert_eq!(pool.lookup(LONG, true, None, || 13), None);
    assert_eq!(pool.lock().workers, 2 * CAPACITY + VERIFY_SLOTS);
    drop(reserved);
    drop(old);
    wait_until(|| pool.lock().pending == CAPACITY);
    assert_eq!(pool.lock().draining, CAPACITY);
    assert_eq!(pool.lookup(LONG, false, None, || 14), Some(14));
    drop(next);
    wait_until(|| pool.lock().pending == 0);
    assert_eq!(pool.lock().draining, 0);
}

#[test]
fn timed_out_work_does_not_delay_next_request() {
    let pool = Pool::new(LONG);
    let release = Arc::new(AtomicBool::new(false));
    let wait = Arc::clone(&release);
    let start = Instant::now();
    let answer = pool.lookup(Duration::from_millis(40), false, None, move || {
        wait_until(|| wait.load(Ordering::Acquire));
        1
    });
    assert_eq!(answer, None);
    assert!(start.elapsed() >= Duration::from_millis(35));
    assert_eq!(pool.lock().pending, 1);
    assert_eq!(pool.lookup(LONG, false, None, || 2), Some(2));
    release.store(true, Ordering::Release);
    wait_until(|| pool.lock().pending == 0);
}

#[test]
fn bursts_reuse_workers_and_retire_on_idle() {
    let pool = Pool::new(Duration::from_millis(250));
    let worker_id = || pool.lookup(LONG, false, None, || thread::current().id());
    let first = worker_id().unwrap();
    for _ in 0..50 {
        assert_eq!(worker_id(), Some(first));
    }
    assert_eq!(pool.lock().workers, 1);
    wait_until(|| pool.lock().workers == 0);
    assert_ne!(worker_id(), Some(first));
}
