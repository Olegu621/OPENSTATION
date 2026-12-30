use super::*;
use std::io::{BufRead, BufReader};
use std::net::{Ipv4Addr, TcpListener};
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread;

const INFO: &[u8] = "{\"satellite\":{\"name\":\"Станция\"}}".as_bytes();

fn pair() -> (TcpStream, TcpStream) {
    let l = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    let client = TcpStream::connect(l.local_addr().unwrap()).unwrap();
    client.set_read_timeout(Some(BUDGET)).unwrap();
    client.set_nodelay(true).unwrap();
    (client, l.accept().unwrap().0)
}

fn line(input: &mut BufReader<TcpStream>) -> Value {
    let mut row = String::new();
    input.read_line(&mut row).unwrap();
    serde_json::from_str(&row).unwrap()
}

#[test]
fn periodic_metadata_polls_do_not_take_the_audio_connection() {
    let (mut original, mut active) = pair();
    for i in 0..4 {
        let (client, peer) = pair();
        let server = thread::spawn(move || admit(&peer, INFO, || true, BUDGET).unwrap_or(false));
        let mut input = BufReader::new(client);
        input
            .get_mut()
            .write_all(b"{\"type\":\"describe\"}\r\n{\"type\":\"ping\"}\n")
            .unwrap();
        let hdr = line(&mut input);
        assert_eq!(hdr["type"], "info");
        assert_eq!(hdr["data_length"], INFO.len());
        let mut body = vec![0; INFO.len()];
        input.read_exact(&mut body).unwrap();
        assert_eq!(body, INFO);
        assert_eq!(line(&mut input)["type"], "pong");
        drop(input);
        assert!(!server.join().unwrap());
        active.write_all(&[i; 640]).unwrap();
        let mut audio = [0; 640];
        original.read_exact(&mut audio).unwrap();
        assert_eq!(audio, [i; 640]);
    }
}

#[test]
fn replacement_preserves_pipelined_events_and_timeouts() {
    let (mut client, mut peer) = pair();
    peer.set_write_timeout(Some(Duration::from_secs(2)))
        .unwrap();
    let before = (peer.read_timeout().unwrap(), peer.write_timeout().unwrap());
    client
        .write_all(b"{\"type\":\"run-satellite\",\"data_length\":2}\n{}{\"type\":\"ping\"}\n")
        .unwrap();
    assert!(admit(&peer, INFO, || true, BUDGET).unwrap());
    assert_eq!(
        (peer.read_timeout().unwrap(), peer.write_timeout().unwrap()),
        before
    );
    let mut rest = [0; 16];
    peer.read_exact(&mut rest).unwrap();
    assert_eq!(&rest, b"{\"type\":\"ping\"}\n");
}

#[test]
fn segmented_reconnect_after_discovery() {
    let (mut client, peer) = pair();
    let server = thread::spawn(move || admit(&peer, INFO, || true, BUDGET));
    client
        .write_all(b"{\"type\":\"describe\"}\n{\"type\":\"run-sat")
        .unwrap();
    let mut input = BufReader::new(client);
    assert_eq!(line(&mut input)["type"], "info");
    input
        .get_mut()
        .write_all(b"ellite\",\"data_length\":2}\n{")
        .unwrap();
    thread::sleep(STOP_CHECK + Duration::from_millis(5));
    assert!(!server.is_finished());
    input.get_mut().write_all(b"}").unwrap();
    assert!(server.join().unwrap().unwrap());
}

#[test]
fn invalid_or_truncated_frames_never_take_over() {
    for request in [
        "{\"type\":\"detection\"}\n",
        "{\"type\":\"pause-satellite\"}\n",
        "{\"type\":\"run-satellite\",\"data_length\":-1}\n",
        "{\"type\":\"run-satellite\",\"data_length\":\"0\"}\n",
        "{\"type\":\"run-satellite\",\"data_length\":2}\n{",
        "{\"type\":\"run-satellite\",\"data_length\":2}\n[]",
        "{\"type\":\"run-satellite\",\"data\":false}\n",
        "{\"type\":\"run-satellite\",\"payload_length\":1}\nx",
        "{\"type\":\"run-satellite\",\"data_length\":1048576}\n",
        "{\"type\":\"run-satellite\"}",
        &" ".repeat(HEADER + 1),
        &"{\"type\":\"ping\"}\n".repeat(EVENTS + 1),
    ] {
        let (mut client, peer) = pair();
        client.write_all(request.as_bytes()).unwrap();
        client.shutdown(std::net::Shutdown::Write).unwrap();
        assert!(!admit(&peer, INFO, || true, BUDGET).unwrap_or(false));
        assert_eq!(peer.read_timeout().unwrap(), None);
        assert_eq!(peer.write_timeout().unwrap(), None);
    }
}

#[test]
fn stop_interrupts_partial_body() {
    let (mut client, peer) = pair();
    client
        .write_all(b"{\"type\":\"run-satellite\",\"data_length\":2}\n{")
        .unwrap();
    let active = AtomicBool::new(true);
    let t = Instant::now();
    thread::scope(|s| {
        let job = s.spawn(|| admit(&peer, INFO, || active.load(Ordering::Acquire), BUDGET));
        thread::sleep(Duration::from_millis(25));
        active.store(false, Ordering::Release);
        assert!(!job.join().unwrap().unwrap_or(false));
    });
    assert!(t.elapsed() < Duration::from_secs(1));
}

#[test]
fn whole_connection_budget_limits_drip_feed() {
    let (mut client, peer) = pair();
    let t = Instant::now();
    let job = thread::spawn(move || admit(&peer, INFO, || true, Duration::from_millis(170)));
    for b in b"{\"type\":\"run-satellite\"}\n" {
        if job.is_finished() || client.write_all(&[*b]).is_err() {
            break;
        }
        thread::sleep(Duration::from_millis(25));
    }
    assert!(!job.join().unwrap().unwrap_or(false));
    assert!(t.elapsed() < Duration::from_secs(2));
}
