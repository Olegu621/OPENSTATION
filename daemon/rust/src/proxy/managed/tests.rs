use super::*;
use std::sync::mpsc;

#[test]
fn edits_keep_one_worker_and_reject_even_a_late_success() {
    let c = Control::default();
    let mut profile = Settings::default();
    let (send, recv) = mpsc::channel();
    c.submit(1, Some(&profile), |shared| send.send(shared).is_ok());
    let w = recv.recv().unwrap();
    assert_eq!(w.next().unwrap().0, 1);
    let initial = Report {
        auth: Some(Arc::from("first")),
        count: 3,
        ..Report::default()
    };
    assert!(w.publish(1, initial.clone()));
    assert_eq!(c.status().count, 3);
    for rev in 2..=900 {
        profile.port = 10000 + rev as u16;
        c.submit(rev, Some(&profile), |_| panic!("second worker"));
    }
    assert!(c.status().auth.is_none());
    assert!(!w.current(1));
    assert!(!w.publish(1, initial));
    assert!(!w.wait(1, Duration::from_secs(60)));
    let (r, s) = w.next().unwrap();
    assert_eq!((r, s.port), (900, 10900));
    let failure = Report {
        error: Some("offline"),
        retry: 30,
        ..Report::default()
    };
    assert!(w.publish(r, failure));
    assert_eq!(c.status().retry, 30);
    c.request(901, None);
    assert!(!w.wait(r, Duration::from_secs(60)));
    assert!(w.next().is_none());
    assert!(!w.lock().running);
    assert!(c.status().error.is_none());
    c.submit(902, Some(&s), |_| false);
    assert!(c.status().error.is_some());
    assert!(!w.lock().running);
}

#[test]
fn disable_interrupts_retry_and_closes_the_worker() {
    let c = Control::default();
    let (send, recv) = mpsc::channel();
    let (end, done) = mpsc::channel();
    c.submit(31, Some(&Settings::default()), |w| {
        std::thread::spawn(move || {
            let r = w.next().unwrap().0;
            send.send(r).unwrap();
            assert!(!w.wait(r, Duration::from_secs(60)));
            assert!(w.next().is_none());
            end.send(()).unwrap();
        });
        true
    });
    assert_eq!(recv.recv_timeout(Duration::from_secs(2)).unwrap(), 31);
    drop(c);
    done.recv_timeout(Duration::from_secs(2)).unwrap();
    assert_eq!(
        [1, 2, 3, 4, 5, 6, 10000].map(delay),
        [15, 30, 60, 120, 240, 300, 300]
    );
}
