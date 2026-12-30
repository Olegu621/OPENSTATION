use super::*;
use std::net::TcpListener;
use std::os::fd::FromRawFd;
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
fn error(result: &DialResult) -> &str {
    CStr::from_bytes_until_nul(&result.error)
        .unwrap()
        .to_str()
        .unwrap()
}
fn local() -> (TcpListener, u16) {
    let server = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    let port = server.local_addr().unwrap().port();
    (server, port)
}

fn set(port: u16, protocol: &str) {
    let value = serde_json::json!({"protocol":protocol,"port":port});
    proxy::event(b"init", value.to_string().as_bytes(), true).unwrap();
}

fn dial_service(id: u32, limit: i32, stop: Cancel) -> DialResult {
    // An override to an unusable, local-only endpoint. The original host
    // must be sent to the proxy without performing a DNS lookup.
    unsafe {
        os_tls_connect(
            c"127.0.0.2".as_ptr(),
            c"generativelanguage.googleapis.com".as_ptr(),
            443,
            limit,
            id,
            true,
            stop,
        )
    }
}
fn get_stream(result: DialResult) -> TcpStream {
    assert!(result.fd >= 0, "{}", error(&result));
    assert_eq!(result.peer, [0; 64]);
    let socket = unsafe { TcpStream::from_raw_fd(result.fd) };
    assert_ne!(
        unsafe { libc::fcntl(socket.as_raw_fd(), libc::F_GETFD) } & libc::FD_CLOEXEC,
        0
    );
    assert_ne!(
        unsafe { libc::fcntl(socket.as_raw_fd(), libc::F_GETFL) } & libc::O_NONBLOCK,
        0
    );
    socket
}

fn read_connect(s: &mut TcpStream) {
    s.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
    let head=b"CONNECT generativelanguage.googleapis.com:443 HTTP/1.1\r\nHost: generativelanguage.googleapis.com:443\r\n\r\n";
    let mut read = [0; 160];
    s.read_exact(&mut read[..head.len()]).unwrap();
    assert_eq!(&read[..head.len()], head);
}

// One test owns the entire process-global FFI registry, including its
// disabled direct path. The other tests use only independent registries.
#[test]
fn connect_and_socks_on_loopback_never_retry_a_failed_tunnel_directly() {
    let (server, port) = local();
    set(port, "http");
    let generation = proxy::os_assistant_tunnel(false);
    assert_ne!(generation, 0);
    assert_eq!(proxy::os_assistant_tunnel(true), 0);
    let status = unsafe { CStr::from_ptr(proxy::os_proxy_dns_pause()) };
    let status: serde_json::Value = serde_json::from_slice(status.to_bytes()).unwrap();
    assert_eq!(status["code"], "local_proxy");
    assert_eq!(status["ok"], false);
    let worker = thread::spawn(move || {
        let (mut socket, _) = server.accept().unwrap();
        read_connect(&mut socket);
        for p in [
            b"HTTP/1.1 200 OK\r".as_slice(),
            b"\nX-Test: ok\r\n\r",
            b"\n\x16\x03\x03",
        ] {
            socket.write_all(p).unwrap();
            thread::sleep(Duration::from_millis(6));
        }
    });
    let mut socket = get_stream(dial_service(1, 2000, idle()));
    assert!(socket.nodelay().unwrap());
    worker.join().unwrap();
    let mut next = [0; 3];
    socket.read_exact(&mut next).unwrap();
    assert_eq!(next, [22, 3, 3]);
    drop(socket);
    let fail = dial_service(1, 500, idle());
    assert_eq!(fail.fd, -1);
    assert_eq!(error(&fail), Failure::Offline.message());

    let (server, port) = local();
    set(port, "socks5");
    assert_ne!(generation, proxy::os_assistant_tunnel(false));
    let worker = thread::spawn(move || {
        let (mut socket, _) = server.accept().unwrap();
        socket
            .set_read_timeout(Some(Duration::from_secs(2)))
            .unwrap();
        let mut req = [0; 128];
        socket.read_exact(&mut req[..3]).unwrap();
        assert_eq!(&req[..3], &[5, 1, 0]);
        socket.write_all(&[5, 0]).unwrap();
        let host = b"generativelanguage.googleapis.com";
        let n = host.len();
        socket.read_exact(&mut req[..n + 7]).unwrap();
        assert_eq!(&req[..5], &[5, 1, 0, 3, n as u8]);
        assert_eq!(&req[5..5 + n], host);
        assert_eq!(&req[n + 5..n + 7], &443u16.to_be_bytes());
        for v in [5, 0, 0, 1, 127, 0, 0, 1, 32, 1, 42] {
            socket.write_all(&[v]).unwrap();
        }
    });
    let mut socket = get_stream(dial_service(0, 2000, idle()));
    worker.join().unwrap();
    let mut next = [0];
    socket.read_exact(&mut next).unwrap();
    assert_eq!(next, [42]);
    drop(socket);

    let (server, port) = local();
    set(port, "http");
    let refused = thread::spawn(move || {
        let (mut socket, _) = server.accept().unwrap();
        read_connect(&mut socket);
        socket
            .write_all(b"HTTP/1.1 407 secret-string\r\n\r\n")
            .unwrap();
    });
    let fail = dial_service(0, 2000, idle());
    refused.join().unwrap();
    assert_eq!(fail.fd, -1);
    assert_eq!(error(&fail), Failure::Auth.message());
    assert!(
        !proxy::event(b"runtime", b"", false)
            .unwrap()
            .to_string()
            .contains("secret-string")
    );

    let (server, port) = local();
    set(port, "http");
    let stop = AtomicBool::new(false);
    unsafe extern "C" fn read_stop(ptr: *const std::ffi::c_void) -> bool {
        unsafe { &*ptr.cast::<AtomicBool>() }.load(Ordering::Acquire)
    }
    thread::scope(|scope| {
        scope.spawn(|| {
            let (mut socket, _) = server.accept().unwrap();
            read_connect(&mut socket);
            stop.store(true, Ordering::Release);
            assert_eq!(socket.read(&mut [0]).unwrap(), 0);
        });
        let before = Instant::now();
        let result = dial_service(
            1,
            3000,
            Cancel {
                stop: ptr::from_ref(&stop).cast(),
                load: Some(read_stop),
                ..idle()
            },
        );
        assert_eq!(result.fd, -1);
        assert_eq!(error(&result), "aborted");
        assert!(before.elapsed() < Duration::from_secs(1));
    });

    let before = Instant::now();
    let result = dial_service(1, 80, idle());
    assert_eq!(result.fd, -1);
    assert_eq!(error(&result), Failure::Timeout.message());
    assert!(before.elapsed() < Duration::from_secs(1));
    let (mut waiting, _) = server.accept().unwrap();
    read_connect(&mut waiting);
    assert_eq!(waiting.read(&mut [0]).unwrap(), 0);

    let changing = thread::spawn(move || {
        let (mut socket, _) = server.accept().unwrap();
        read_connect(&mut socket);
        proxy::event(b"stop", b"", false).unwrap();
        socket.write_all(b"HTTP/1.1 200 OK\r\n\r\n").unwrap();
    });
    let result = dial_service(0, 2000, idle());
    changing.join().unwrap();
    assert_eq!(proxy::os_assistant_tunnel(false), 0);
    assert!(proxy::os_proxy_dns_pause().is_null());
    assert_eq!(result.fd, -1);
    assert_eq!(error(&result), Failure::Changed.message());

    let (server, port) = local();
    let result = unsafe {
        os_tls_connect(
            c"127.0.0.1".as_ptr(),
            c"localhost".as_ptr(),
            i32::from(port),
            1500,
            0,
            false,
            idle(),
        )
    };
    assert!(result.fd >= 0);
    assert_eq!(
        CStr::from_bytes_until_nul(&result.peer).unwrap(),
        c"127.0.0.1"
    );
    drop(unsafe { TcpStream::from_raw_fd(result.fd) });
    drop(server.accept().unwrap());
}
