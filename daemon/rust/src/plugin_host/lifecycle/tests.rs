use super::*;
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::mpsc;
use std::time::{Duration, Instant};

#[test]
fn finished_lookups_and_uninstalls_hold_no_memory() {
    let lanes = Registry::new();
    for i in 0..25000 {
        let key = Key::new(1, format!("gone-{i}").as_bytes());
        lanes.enter(key);
        lanes.enter(key);
        assert!(lanes.leave(key));
        assert!(lanes.leave(key));
    }
    assert!(lanes.0.lock().unwrap().is_empty());
    assert!(!lanes.leave(Key::new(1, b"missing")));
}
#[test]
fn bounded_names_include_length_and_manager() {
    assert!(Key::new(1, b"xy") != Key::new(1, b"xy\0"));
    assert!(Key::new(1, b"same") != Key::new(2, b"same"));
    assert!(Key::new(1, &[1; 48]) != Key::new(1, &[2; 48]));
    assert!(Key::new(1, &[1; 49]) == Key::new(1, b""));
    assert!(Key::new(1, b"") != Key::new(1, &[0; 48]));
}
#[test]
fn queue_handoff_never_unlocks_another_thread_or_manager() {
    let lanes = Registry::new();
    let key = Key::new(2, b"alerts");
    let (tx, rx) = mpsc::channel();
    lanes.enter(key);
    lanes.enter(key);
    thread::scope(|s| {
        for n in 0..6 {
            let tx = tx.clone();
            let registry = &lanes;
            s.spawn(move || {
                assert!(!registry.leave(key));
                registry.enter(key);
                tx.send(n).unwrap();
                assert!(registry.leave(key));
            });
            let deadline = Instant::now() + Duration::from_secs(8);
            while lanes.0.lock().unwrap()[&key].queue.len() <= n {
                assert!(Instant::now() < deadline);
                thread::yield_now();
            }
        }
        let registry = &lanes;
        s.spawn(move || {
            for k in [Key::new(2, b"mqtt"), Key::new(3, b"alerts")] {
                registry.enter(k);
                assert!(registry.leave(k));
            }
        })
        .join()
        .unwrap();
        assert!(lanes.leave(key));
        assert!(rx.try_recv().is_err());
        assert!(lanes.leave(key));
        for n in 0..6 {
            assert_eq!(rx.recv_timeout(Duration::from_secs(8)).unwrap(), n);
        }
    });
    assert!(lanes.0.lock().unwrap().is_empty());
}
#[test]
fn ffi_many_threads_and_recursive_callbacks_do_not_overlap() {
    let in_use = AtomicU32::new(0);
    let visited = AtomicU32::new(0);
    let name = b"timer.widget";
    let enter = |on| {
        // SAFETY: name is static, the counter is alive for all the threads.
        unsafe {
            os_host_lifecycle(
                (&visited as *const AtomicU32).cast(),
                name.as_ptr(),
                name.len(),
                on,
            )
        }
    };
    thread::scope(|s| {
        for _ in 0..5 {
            s.spawn(|| {
                for _ in 0..300 {
                    assert!(enter(true));
                    assert_eq!(in_use.fetch_add(1, Ordering::Relaxed), 0);
                    assert!(enter(true));
                    thread::yield_now();
                    visited.fetch_add(1, Ordering::Relaxed);
                    assert!(enter(false));
                    assert_eq!(in_use.fetch_sub(1, Ordering::Relaxed), 1);
                    assert!(enter(false));
                }
            });
        }
    });
    assert_eq!(visited.load(Ordering::Relaxed), 1500);
    assert!(!enter(false));
}
