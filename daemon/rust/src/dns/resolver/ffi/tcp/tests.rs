use super::*;
use std::io::{Read, Write};
use std::net::TcpListener;
use std::ptr;
use std::sync::atomic::{AtomicBool, Ordering};
use std::thread;

fn idle() -> Cancel {
    Cancel {
        stop: ptr::null(),
        session: ptr::null(),
        running: ptr::null(),
        load: None,
    }
}

fn listener() -> TcpListener {
    TcpListener::bind(("127.0.0.1", 0)).unwrap()
}

// A full local accept queue holds the next handshake open. No DNS, Wi-Fi,
// test endpoints outside this process or firewall configuration are needed.
fn congested() -> (TcpListener, TcpStream) {
    let queue = listener();
    assert_eq!(unsafe { libc::listen(queue.as_raw_fd(), 0) }, 0);
    let held =
        TcpStream::connect_timeout(&queue.local_addr().unwrap(), Duration::from_secs(2)).unwrap();
    (queue, held)
}

fn error(result: &DialResult) -> &str {
    CStr::from_bytes_until_nul(&result.error)
        .unwrap()
        .to_str()
        .unwrap()
}

#[test]
fn profiles_keep_socket_contracts_and_return_the_connected_peer() {
    let server = listener();
    let port = server.local_addr().unwrap().port();
    for id in 0..5 {
        let response =
            unsafe { os_tcp_connect(c"127.0.0.1".as_ptr(), port.into(), 1000, id, idle()) };
        assert!(response.fd >= 0, "profile {id} {}", error(&response));
        let stream = unsafe { TcpStream::from_raw_fd(response.fd) };
        assert_eq!(
            CStr::from_bytes_until_nul(&response.peer).unwrap(),
            c"127.0.0.1"
        );
        assert!(error(&response).is_empty());
        assert_ne!(
            unsafe { libc::fcntl(stream.as_raw_fd(), libc::F_GETFD) } & libc::FD_CLOEXEC,
            0
        );
        let nonblock =
            unsafe { libc::fcntl(stream.as_raw_fd(), libc::F_GETFL) } & libc::O_NONBLOCK != 0;
        assert_eq!(nonblock, id != 4);
        assert_eq!(stream.nodelay().unwrap(), matches!(id, 1 | 2));
        let timeout = if id == 4 {
            Some(Duration::from_secs(3))
        } else {
            None
        };
        assert_eq!(stream.read_timeout().unwrap(), timeout);
        assert_eq!(stream.write_timeout().unwrap(), timeout);
        drop(server.accept().unwrap());
    }
}

#[test]
fn mqtt_gets_the_whole_ack_with_a_split_reply() {
    let server = listener();
    let port = server.local_addr().unwrap().port();
    let packet = [
        16, 15, 0, 4, b'M', b'Q', b'T', b'T', 4, 2, 0, 30, 0, 3, b'l', b'a', b'b',
    ];
    let reply = thread::spawn(move || {
        let (mut client, _) = server.accept().unwrap();
        let mut connect = [0; 17];
        client.read_exact(&mut connect).unwrap();
        assert_eq!(connect, packet);
        client.write_all(&[32, 2]).unwrap();
        thread::sleep(Duration::from_millis(40));
        client.write_all(&[0, 0]).unwrap();
    });
    let result = dial(
        Profile::Mqtt,
        c"127.0.0.1",
        port,
        Duration::from_secs(2),
        &idle(),
    );
    assert!(result.fd >= 0, "{}", error(&result));
    let mut stream = unsafe { TcpStream::from_raw_fd(result.fd) };
    stream.write_all(&packet).unwrap();
    let mut ack = [0u8; 4];
    let n = unsafe {
        libc::recv(
            stream.as_raw_fd(),
            ack.as_mut_ptr().cast(),
            ack.len(),
            libc::MSG_WAITALL,
        )
    };
    assert_eq!(n, 4);
    assert_eq!(ack, [32, 2, 0, 0]);
    reply.join().unwrap();
}

#[test]
fn stalled_first_route_does_not_consume_the_connection_timeout() {
    let (queue, _held) = congested();
    let server = listener();
    let addresses = [queue.local_addr().unwrap(), server.local_addr().unwrap()];
    let began = Instant::now();
    let socket = race(
        Profile::Radio,
        &addresses,
        began + Duration::from_secs(3),
        &idle(),
        start,
    )
    .unwrap();
    let elapsed = began.elapsed();
    assert_eq!(socket.peer_addr().unwrap(), addresses[1]);
    assert!(elapsed < Duration::from_secs(1));
    println!("radio second address after {} ms", elapsed.as_millis());
}

#[test]
fn one_deadline_for_all_stalled_routes() {
    let (queue, _held) = congested();
    let addresses = [queue.local_addr().unwrap(); 8];
    let began = Instant::now();
    let mut launched = 0;
    let err = race(
        Profile::Gateway,
        &addresses,
        began + Duration::from_millis(180),
        &idle(),
        |addr| {
            launched += 1;
            start(addr)
        },
    )
    .unwrap_err();
    let elapsed = began.elapsed();
    assert_eq!(err.raw_os_error(), Some(libc::ETIMEDOUT));
    assert_eq!(launched, WIDTH);
    assert!(elapsed >= Duration::from_millis(165) && elapsed < Duration::from_millis(700));
    println!(
        "gateway deadline {} ms, {launched} handshakes",
        elapsed.as_millis()
    );
}

#[test]
fn voice_probe_is_cancelled_during_poll_and_no_more_addresses_start() {
    let (queue, _held) = congested();
    let stop = AtomicBool::new(false);
    unsafe extern "C" fn read_stop(ptr: *const std::ffi::c_void) -> bool {
        unsafe { &*ptr.cast::<AtomicBool>() }.load(Ordering::Acquire)
    }
    let cancel = Cancel {
        session: ptr::from_ref(&stop).cast(),
        load: Some(read_stop),
        ..idle()
    };
    let addr = queue.local_addr().unwrap();
    thread::scope(|scope| {
        let mut opened = 0;
        let began = Instant::now();
        scope.spawn(|| {
            thread::sleep(Duration::from_millis(40));
            stop.store(true, Ordering::Release);
        });
        let result = race(
            Profile::Voice,
            &[addr; 8],
            began + Duration::from_secs(3),
            &cancel,
            |target| {
                opened += 1;
                start(target)
            },
        );
        let elapsed = began.elapsed();
        assert_eq!(result.unwrap_err().raw_os_error(), Some(libc::ECANCELED));
        assert_eq!(opened, 1);
        assert!(elapsed < Duration::from_millis(500));
        println!("cancel during TCP poll after {} ms", elapsed.as_millis());
    });
}

#[test]
fn invalid_arguments_and_cancellation_never_return_a_socket() {
    let endpoint = c"127.0.0.1".as_ptr();
    for (host, port, ms, mode) in [
        (endpoint, 0, 1, 1),
        (endpoint, 65536, 1, 0),
        (endpoint, 443, 0, 2),
        (endpoint, 80, 30, 7),
        (ptr::null(), 80, 100, 1),
    ] {
        let response = unsafe { os_tcp_connect(host, port, ms, mode, idle()) };
        assert_eq!(response.fd, -1);
        assert!(!error(&response).is_empty());
    }
    let running = AtomicBool::new(false);
    let stopped = Cancel {
        running: ptr::from_ref(&running).cast(),
        ..idle()
    };
    let result = unsafe { os_tcp_connect(endpoint, 1883, 1000, 4, stopped) };
    assert_eq!(result.fd, -1);
    assert_eq!(error(&result), "aborted");
}
