use super::*;
use crate::stereo::tests::pcm;
use std::net::UdpSocket;
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::sync::atomic::{AtomicI32, Ordering};
use std::sync::mpsc;
use std::thread;

const TIMEOUT: Duration = Duration::from_secs(3);

fn event() -> OwnedFd {
    let fd = unsafe { libc::eventfd(0, libc::EFD_CLOEXEC | libc::EFD_NONBLOCK) };
    assert!(fd >= 0);
    unsafe { OwnedFd::from_raw_fd(fd) }
}

fn signal(fd: &OwnedFd) {
    let msg = u64::to_ne_bytes(1);
    assert_eq!(
        unsafe { libc::write(fd.as_raw_fd(), msg.as_ptr().cast(), msg.len()) },
        8
    );
}

#[test]
fn live_udp_stream_survives_delay_change_and_stop_without_rebinding() {
    let sender = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    let socket = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    sender.connect(socket.local_addr().unwrap()).unwrap();
    let wake = event();
    let delay = AtomicI32::new(120);
    let (stats_tx, stats) = mpsc::channel();
    let (audio_tx, audio) = mpsc::channel();
    let start = Instant::now();
    thread::scope(|s| {
        let receiver = s.spawn(|| {
            receive(
                socket.as_raw_fd(),
                wake.as_raw_fd(),
                Some(Ipv4Addr::LOCALHOST),
                |n, lost| {
                    if n != 0 {
                        stats_tx.send((n, lost)).unwrap();
                    }
                    (start.elapsed() < TIMEOUT)
                        .then(|| u32::try_from(delay.load(Ordering::Acquire)).ok())
                        .flatten()
                },
                |pcm, rate| audio_tx.send((pcm.to_vec(), rate)).unwrap(),
            )
        });
        let mut too_big = pcm(0, 48000, &[77; 480]);
        too_big.extend([0u8; 100]);
        sender.send(&too_big).unwrap();
        sender.send(&pcm(1, 48000, &[-7, 42])).unwrap();
        assert_eq!(stats.recv_timeout(TIMEOUT).unwrap(), (1, 0));
        assert!(audio.try_recv().is_err());
        delay.store(0, Ordering::Release);
        signal(&wake);
        // No subsequent UDP traffic is needed to release queued samples.
        assert_eq!(audio.recv_timeout(TIMEOUT).unwrap(), (vec![-7, 42], 48000));
        sender.send(&pcm(1, 48000, &[123])).unwrap();
        sender.send(&pcm(4, 16000, &[313])).unwrap();
        assert_eq!(stats.recv_timeout(TIMEOUT).unwrap(), (1, 2));
        assert_eq!(audio.recv_timeout(TIMEOUT).unwrap(), (vec![313], 16000));
        delay.store(120, Ordering::Release);
        signal(&wake);
        sender.send(&pcm(5, 48000, &[88])).unwrap();
        assert_eq!(stats.recv_timeout(TIMEOUT).unwrap(), (1, 0));
        delay.store(-1, Ordering::Release);
        signal(&wake);
        receiver.join().unwrap().unwrap();
        assert!(audio.try_recv().is_err());
    });
    assert_eq!(sender.peer_addr().unwrap(), socket.local_addr().unwrap());
}

#[test]
fn foreign_peer_cannot_advance_stream() {
    let sender = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    let socket = UdpSocket::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    let wake = event();
    sender
        .send_to(&pcm(91, 48000, &[33]), socket.local_addr().unwrap())
        .unwrap();
    receive(
        socket.as_raw_fd(),
        wake.as_raw_fd(),
        Some(Ipv4Addr::new(127, 0, 0, 2)),
        |n, lost| {
            assert_eq!((n, lost), (0, 0));
            None
        },
        |_, _| panic!("unpaired audio"),
    )
    .unwrap();
}
