mod tcp;

use super::Pool;
use libc::{
    AI_NUMERICHOST, AI_NUMERICSERV, EAI_AGAIN, EAI_NONAME, addrinfo, freeaddrinfo, getaddrinfo,
};
use std::ffi::{CStr, c_char, c_int, c_void};
use std::net::IpAddr;
use std::ptr;
use std::sync::{Arc, OnceLock};
use std::time::Duration;

type Lookup = unsafe extern "C" fn(
    *const c_char,
    *const c_char,
    *const addrinfo,
    *mut *mut addrinfo,
) -> c_int;

fn shared() -> &'static Arc<Pool> {
    static POOL: OnceLock<Arc<Pool>> = OnceLock::new();
    POOL.get_or_init(|| Pool::new(Duration::from_secs(15)))
}

// The C++ callback is the sole reader of C++ atomic objects. These references
// only live for the duration of a synchronous FFI call, never in the worker.
#[repr(C)]
pub struct Cancel {
    stop: *const c_void,
    session: *const c_void,
    running: *const c_void,
    load: Option<unsafe extern "C" fn(*const c_void) -> bool>,
}

impl Cancel {
    fn enabled(&self) -> bool {
        !self.stop.is_null() || !self.session.is_null() || !self.running.is_null()
    }

    fn stopped(&self) -> bool {
        let Some(load) = self.load else {
            return self.enabled();
        };
        // SAFETY: the source atomics and reader are valid while the caller waits.
        unsafe {
            (!self.stop.is_null() && load(self.stop))
                || (!self.session.is_null() && load(self.session))
                || (!self.running.is_null() && !load(self.running))
        }
    }
}

#[derive(Clone, Copy)]
struct Filter {
    family: c_int,
    socket: c_int,
    protocol: c_int,
    flags: c_int,
}

impl Filter {
    fn query(&self, host: &CStr, port: &CStr, lookup: Lookup) -> (c_int, Addresses) {
        // SAFETY: addrinfo has only integers and nullable pointers. Do not copy
        // ai_addr, ai_canonname or ai_next from the caller.
        let mut hints: addrinfo = unsafe { std::mem::zeroed() };
        hints.ai_family = self.family;
        hints.ai_socktype = self.socket;
        hints.ai_protocol = self.protocol;
        hints.ai_flags = self.flags | AI_NUMERICSERV;
        let mut list = ptr::null_mut();
        // SAFETY: inputs are live for the duration of this call. The resolver
        // follows the libc getaddrinfo contract, including freeaddrinfo.
        let code = unsafe { lookup(host.as_ptr(), port.as_ptr(), &hints, &mut list) };
        if code != 0 {
            // POSIX does not specify *res on failure.
            return (code, Addresses(ptr::null_mut()));
        }
        if list.is_null() {
            return (EAI_NONAME, Addresses(list));
        }
        (0, Addresses(list))
    }
}

struct Addresses(*mut addrinfo);

// SAFETY: this is an exclusively owned libc allocation. It is never touched
// by the worker again once sent and freeaddrinfo is safe on either thread.
unsafe impl Send for Addresses {}

impl Addresses {
    fn into_raw(mut self) -> *mut addrinfo {
        std::mem::replace(&mut self.0, ptr::null_mut())
    }
}

impl Drop for Addresses {
    fn drop(&mut self) {
        if !self.0.is_null() {
            // SAFETY: only a successful native lookup creates a non-null list.
            unsafe { freeaddrinfo(self.0) };
        }
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn os_dns_resolver_count(index: u32) -> u32 {
    let state = shared().lock();
    match index {
        0 => state.pending as u32,
        1 => state.draining as u32,
        2 => state.workers as u32,
        _ => 0,
    }
}

/// # Safety
/// Names must be NUL-terminated. Non-null options and cancellation flags
/// must stay valid until return. 'out' receives a libc-owned result on
/// success. If supplied, lookup must be a process-lifetime libc-compatible
/// callback, safe to execute on a worker even after a timeout.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_dns_resolve(
    host: *const c_char,
    port: *const c_char,
    hints: *const addrinfo,
    out: *mut *mut addrinfo,
    timeout_ms: c_int,
    lookup: Option<Lookup>,
    verify: bool,
    cancel: Cancel,
) -> c_int {
    if out.is_null() {
        return EAI_NONAME;
    }
    unsafe { *out = ptr::null_mut() };
    if host.is_null() || port.is_null() || hints.is_null() {
        return EAI_NONAME;
    }
    let (host, port, hints) = unsafe { (CStr::from_ptr(host), CStr::from_ptr(port), &*hints) };
    let filter = Filter {
        family: hints.ai_family,
        socket: hints.ai_socktype,
        protocol: hints.ai_protocol,
        flags: hints.ai_flags,
    };
    let timeout = Duration::from_millis(timeout_ms.max(0) as u64);
    match filter.resolve(host, port, timeout, lookup, verify, &cancel) {
        Ok(list) => {
            unsafe { *out = list.into_raw() };
            0
        }
        Err(code) => code,
    }
}

impl Filter {
    fn resolve(
        mut self,
        host: &CStr,
        port: &CStr,
        timeout: Duration,
        lookup: Option<Lookup>,
        verify: bool,
        cancel: &Cancel,
    ) -> Result<Addresses, c_int> {
        if host.to_bytes().is_empty()
            || !port.to_bytes().iter().all(u8::is_ascii_digit)
            || !port.to_str().is_ok_and(|s| s.parse::<u16>().is_ok())
        {
            return Err(EAI_NONAME);
        }
        if timeout.is_zero() || cancel.stopped() {
            return Err(EAI_AGAIN);
        }
        let numeric = host.to_str().is_ok_and(|s| s.parse::<IpAddr>().is_ok());
        let (code, list) = if numeric {
            self.flags |= AI_NUMERICHOST;
            self.query(host, port, getaddrinfo)
        } else {
            let stopped = || cancel.stopped();
            let deadline = std::time::Instant::now() + timeout;
            // Only retry a completed EAI_AGAIN. Never submit replacement work
            // for a saturated pool, a blocked libc call or a cancelled turn.
            let query = || {
                let (host, port) = (host.to_owned(), port.to_owned());
                shared()
                    .lookup(
                        deadline.saturating_duration_since(std::time::Instant::now()),
                        verify,
                        cancel.enabled().then_some(&stopped),
                        move || self.query(&host, &port, lookup.unwrap_or(getaddrinfo)),
                    )
                    .ok_or(EAI_AGAIN)
            };
            let first = query()?;
            if first.0 != EAI_AGAIN
                || verify
                || deadline.saturating_duration_since(std::time::Instant::now())
                    < Duration::from_millis(400)
            {
                first
            } else {
                drop(first);
                for _ in 0..6 {
                    if stopped() {
                        return Err(EAI_AGAIN);
                    }
                    std::thread::sleep(super::STOP_POLL);
                }
                if stopped() {
                    return Err(EAI_AGAIN);
                }
                query()?
            }
        };
        if cancel.stopped() {
            return Err(EAI_AGAIN);
        }
        if code == 0 {
            if verify && !numeric {
                shared().recovered();
            }
            Ok(list)
        } else {
            Err(code)
        }
    }
}

/// A single bounded lookup shared with optional service clients. Never spawn
/// one unbounded resolver thread per URL, and never retry a hostname after
/// the caller has validated this set of IPs.
pub(crate) fn lookup_addresses(
    name: &str,
    port: u16,
    timeout: Duration,
    cancelled: Option<&dyn Fn() -> bool>,
) -> Option<Vec<std::net::SocketAddr>> {
    use std::net::ToSocketAddrs;
    if let Ok(ip) = name.parse::<IpAddr>() {
        return Some(vec![std::net::SocketAddr::new(ip, port)]);
    }
    let name = name.to_owned();
    shared().lookup(timeout, false, cancelled, move || {
        let answers = (name.as_str(), port).to_socket_addrs().ok()?;
        let all: Vec<_> = answers.take(33).collect();
        (1..=32).contains(&all.len()).then_some(all)
    })?
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::time::Instant;

    unsafe extern "C" fn load(flag: *const c_void) -> bool {
        unsafe { &*flag.cast::<AtomicBool>() }.load(Ordering::Acquire)
    }

    fn flags(running: &AtomicBool) -> Cancel {
        Cancel {
            running: ptr::from_ref(running).cast(),
            stop: ptr::null(),
            session: ptr::null(),
            load: Some(load),
        }
    }

    unsafe extern "C" fn reject(
        _: *const c_char,
        _: *const c_char,
        _: *const addrinfo,
        _: *mut *mut addrinfo,
    ) -> c_int {
        EAI_AGAIN
    }

    #[test]
    fn transient_error_retries_once_but_a_missing_name_does_not() {
        use std::sync::atomic::AtomicUsize;
        static N: AtomicUsize = AtomicUsize::new(0);
        unsafe extern "C" fn again_then_ok(
            _: *const c_char,
            port: *const c_char,
            hints: *const addrinfo,
            out: *mut *mut addrinfo,
        ) -> c_int {
            match N.fetch_add(1, Ordering::SeqCst) {
                0 => EAI_AGAIN,
                1 => unsafe { getaddrinfo(c"127.0.0.1".as_ptr(), port, hints, out) },
                _ => EAI_NONAME,
            }
        }
        let running = AtomicBool::new(true);
        let filter = Filter {
            family: libc::AF_INET,
            socket: libc::SOCK_STREAM,
            protocol: libc::IPPROTO_TCP,
            flags: 0,
        };
        let attempt = || {
            filter.resolve(
                c"station.invalid",
                c"443",
                Duration::from_secs(2),
                Some(again_then_ok),
                false,
                &flags(&running),
            )
        };
        assert!(attempt().is_ok());
        assert_eq!(N.load(Ordering::SeqCst), 2);
        assert!(matches!(attempt(), Err(EAI_NONAME)));
        assert_eq!(N.load(Ordering::SeqCst), 3);
    }

    #[test]
    fn numeric_bypasses_blocked_resolver_and_rejects_bad_ports() {
        let running = AtomicBool::new(true);
        let mut hints = unsafe { std::mem::zeroed::<addrinfo>() };
        hints.ai_socktype = libc::SOCK_STREAM;
        let mut list = ptr::null_mut();
        for (host, family) in [(c"127.0.0.1", libc::AF_INET), (c"::1", libc::AF_INET6)] {
            let code = unsafe {
                os_dns_resolve(
                    host.as_ptr(),
                    c"443".as_ptr(),
                    &hints,
                    &mut list,
                    500,
                    Some(reject),
                    false,
                    flags(&running),
                )
            };
            assert_eq!(code, 0);
            let answer = Addresses(list);
            assert_eq!(unsafe { (*answer.0).ai_family }, family);
            assert_eq!(unsafe { (*answer.0).ai_socktype }, libc::SOCK_STREAM);
        }
        for port in [c"65536", c"-1", c"0x50", c"http", c""] {
            let code = unsafe {
                os_dns_resolve(
                    c"127.0.0.1".as_ptr(),
                    port.as_ptr(),
                    &hints,
                    &mut list,
                    500,
                    None,
                    false,
                    flags(&running),
                )
            };
            assert_eq!(code, EAI_NONAME);
            assert!(list.is_null());
        }
    }

    static ENTERED: AtomicBool = AtomicBool::new(false);
    static FINISHED: AtomicBool = AtomicBool::new(false);

    unsafe extern "C" fn stalled(
        _: *const c_char,
        port: *const c_char,
        hints: *const addrinfo,
        out: *mut *mut addrinfo,
    ) -> c_int {
        ENTERED.store(true, Ordering::Release);
        std::thread::sleep(Duration::from_millis(450));
        let code = unsafe { getaddrinfo(c"127.0.0.1".as_ptr(), port, hints, out) };
        FINISHED.store(true, Ordering::Release);
        code
    }

    #[test]
    fn stopping_mqtt_cancels_running_lookup_and_drops_late_answer() {
        let running = AtomicBool::new(true);
        std::thread::scope(|scope| {
            let switch = scope.spawn(|| {
                let deadline = Instant::now() + Duration::from_secs(2);
                while !ENTERED.load(Ordering::Acquire) && Instant::now() < deadline {
                    std::thread::sleep(Duration::from_millis(1));
                }
                running.store(false, Ordering::Release);
            });
            let hints = unsafe { std::mem::zeroed::<addrinfo>() };
            let mut list = ptr::null_mut();
            let start = Instant::now();
            let code = unsafe {
                os_dns_resolve(
                    c"local.invalid".as_ptr(),
                    c"1883".as_ptr(),
                    &hints,
                    &mut list,
                    3000,
                    Some(stalled),
                    false,
                    flags(&running),
                )
            };
            assert_eq!(code, EAI_AGAIN);
            assert!(list.is_null());
            switch.join().unwrap();
            assert!(ENTERED.load(Ordering::Acquire));
            let elapsed = start.elapsed();
            assert!(!FINISHED.load(Ordering::Acquire));
            println!("MQTT stop latency {} ms", elapsed.as_millis());
        });
        let deadline = Instant::now() + Duration::from_secs(2);
        while !FINISHED.load(Ordering::Acquire) && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(1));
        }
        assert!(FINISHED.load(Ordering::Acquire));
    }
}
