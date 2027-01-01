//! Build with cargo build --manifest-path desktop/Cargo.toml --release --locked.
//! The trusted host and owner credentials remain in the user's SSH profile.
#[cfg(test)]
#[path = "src/dashboard.rs"]
mod dashboard;
#[path = "desktop/src/portal.rs"]
mod portal;
#[path = "desktop/src/relay.rs"]
mod relay;
#[path = "desktop/src/release.rs"]
mod release;
#[path = "src/summary.rs"]
mod summary;
#[path = "desktop/src/view.rs"]
mod view;
use std::ffi::c_void;
use std::io::{self, IsTerminal, Read, Write};
use std::net::{SocketAddr, TcpListener, TcpStream};
use std::os::windows::{
    io::{AsRawHandle, FromRawHandle, OwnedHandle, RawHandle},
    process::CommandExt,
};
use std::process::{Child, Command, ExitCode, Stdio};
use std::sync::{OnceLock, mpsc};
use std::time::{Duration, Instant};
use std::{env, path::PathBuf, ptr, thread};

const PORT: u16 = 18443;
const URL: &str = "http://127.0.0.1:18443/";
const ADDRESS: ([u8; 4], u16) = ([127, 0, 0, 1], PORT);
static PRIVATE_PORT: OnceLock<u16> = OnceLock::new();
fn address() -> SocketAddr {
    SocketAddr::from((ADDRESS.0, PRIVATE_PORT.get().copied().unwrap_or(PORT)))
}
type Result<T> = std::result::Result<T, &'static str>;

// JOBOBJECT_EXTENDED_LIMIT_INFORMATION. Only LimitFlags is set.
#[repr(C)]
#[derive(Default)]
struct JobLimits {
    process_time: i64,
    job_time: i64,
    flags: u32,
    min_ws: usize,
    max_ws: usize,
    active: u32,
    affinity: usize,
    priority: u32,
    schedule: u32,
    counters: [u64; 6],
    memory: [usize; 4],
}
#[link(name = "kernel32")]
unsafe extern "system" {
    fn CreateJobObjectW(attrs: *const c_void, name: *const u16) -> RawHandle;
    fn SetInformationJobObject(
        job: RawHandle,
        class: i32,
        info: *const JobLimits,
        size: u32,
    ) -> i32;
    fn AssignProcessToJobObject(job: RawHandle, process: RawHandle) -> i32;
}
#[link(name = "iphlpapi")]
unsafe extern "system" {
    fn GetExtendedTcpTable(
        table: *mut u32,
        bytes: *mut u32,
        order: i32,
        af: u32,
        class: u32,
        reserved: u32,
    ) -> u32;
}
#[link(name = "shell32")]
unsafe extern "system" {
    fn ShellExecuteW(
        parent: RawHandle,
        verb: *const u16,
        file: *const u16,
        args: *const u16,
        dir: *const u16,
        show: i32,
    ) -> isize;
}

// Check the owner of the actual listening socket before sending a request
// or launching the browser. Reject wildcard listeners and ambiguous ownership.
fn listener() -> Result<Option<u32>> {
    let err = "Windows не смогла проверить владельца локального порта.";
    let mut buffer = vec![0u32; 4096];
    for _ in 0..3 {
        let mut size = (buffer.len() * 4) as u32;
        // SAFETY: size covers the writable DWORD-aligned buffer. AF_INET,
        // TCP_TABLE_OWNER_PID_LISTENER yields a count then six DWORDs per row.
        match unsafe { GetExtendedTcpTable(buffer.as_mut_ptr(), &mut size, 0, 2, 3, 0) } {
            122 if size <= 4 * 1024 * 1024 => {
                buffer.resize((size as usize).div_ceil(4), 0);
                continue;
            }
            0 => {}
            _ => return Err(err),
        }
        let mut pid = None;
        let rows = buffer.get(1..1 + buffer[0] as usize * 6).ok_or(err)?;
        for r in rows.chunks_exact(6) {
            let ip = r[1].to_ne_bytes();
            if u16::from_be(r[2] as u16) == address().port() && (ip == ADDRESS.0 || ip == [0; 4]) {
                if ip != ADDRESS.0 || pid.is_some() {
                    return Err(
                        "Порт 18443 уже используется. Закройте другую панель и повторите запуск.",
                    );
                }
                pid = Some(r[5]);
            }
        }
        return Ok(pid);
    }
    Err(err)
}

struct Tunnel {
    ssh: Child,
    _job: OwnedHandle,
}
impl Drop for Tunnel {
    fn drop(&mut self) {
        let _ = self.ssh.kill();
        let _ = self.ssh.wait();
    }
}
impl Tunnel {
    fn start() -> Result<Self> {
        // A previous admin session may be open on the owner's PC. Do not send
        // anything to that socket or close it. Use a new verified SSH child.
        // Only the canonical port supports direct browser management (Origin).
        if listener()?.is_some() {
            let err = "Не удалось выделить отдельный порт для сводки.";
            let socket = TcpListener::bind(SocketAddr::from((ADDRESS.0, 0))).map_err(|_| err)?;
            PRIVATE_PORT
                .set(socket.local_addr().map_err(|_| err)?.port())
                .map_err(|_| err)?;
            eprintln!("Порт управления занят. Открываю только сводку в отдельном сеансе.");
        }
        let job_error = "Не удалось настроить автоматическое закрытие SSH.";
        // SAFETY: unnamed private job with the current security descriptor.
        let raw = unsafe { CreateJobObjectW(ptr::null(), ptr::null()) };
        if raw.is_null() {
            return Err(job_error);
        }
        // SAFETY: newly created, valid job handle, owned only here.
        let job = unsafe { OwnedHandle::from_raw_handle(raw) };
        // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE also covers closing the console
        // with the X button or Ctrl+C, which bypasses Rust destructors.
        let limits = JobLimits {
            flags: 0x2000,
            ..Default::default()
        };
        // SAFETY: class 9 takes a pointer to the repr(C) extended limits above.
        if unsafe { SetInformationJobObject(raw, 9, &limits, size_of::<JobLimits>() as u32) } == 0 {
            return Err(job_error);
        }
        let path = PathBuf::from(env::var_os("ProgramFiles").ok_or("Не найдена папка программ.")?)
            .join("Git/usr/bin/ssh.exe");
        let ssh = Command::new(path)
            .args([
                "-N",
                "-T",
                "-o",
                "ConnectTimeout=12",
                "-o",
                "StrictHostKeyChecking=yes",
                "-o",
                "BatchMode=yes",
                "-o",
                "ForwardAgent=no",
                "-o",
                "KexAlgorithms=mlkem768x25519-sha256",
                "-o",
                "HostKeyAlgorithms=ssh-mldsa44-ed25519",
                "-o",
                "PubkeyAcceptedAlgorithms=ssh-mldsa44-ed25519",
                "-o",
                "ControlPath=none",
                "-o",
                "ForkAfterAuthentication=no",
                "-o",
                "GatewayPorts=no",
                "-o",
                "ExitOnForwardFailure=yes",
                "-o",
                "ServerAliveInterval=20",
                "-o",
                "ServerAliveCountMax=3",
                "-L",
                &format!("{}:127.0.0.1:18443", address()),
                "kyonix",
            ])
            .creation_flags(0x08000000) // CREATE_NO_WINDOW
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()
            .map_err(|_| "Не удалось запустить SSH из Git for Windows.")?;
        let tunnel = Self { ssh, _job: job };
        // SAFETY: both handles are alive until the tunnel drops.
        if unsafe { AssignProcessToJobObject(raw, tunnel.ssh.as_raw_handle()) } == 0 {
            return Err(job_error);
        }
        Ok(tunnel)
    }
    fn check(&mut self) -> Result<bool> {
        if !matches!(self.ssh.try_wait(), Ok(None)) {
            return Err(
                "Соединение с OpenGemini закрыто. Проверьте сеть и доступ к профилю SSH владельца.",
            );
        }
        match listener()? {
            Some(pid) if pid == self.ssh.id() => Ok(true),
            None => Ok(false),
            Some(_) => Err("Порт занят другой программой. Подключение отменено."),
        }
    }
}

fn dashboard() -> io::Result<bool> {
    let mut stream = TcpStream::connect_timeout(&address(), Duration::from_secs(2))?;
    stream.set_write_timeout(Some(Duration::from_secs(3)))?;
    stream.set_read_timeout(Some(Duration::from_secs(6)))?;
    stream.write_all(b"GET / HTTP/1.1\r\nHost: 127.0.0.1:18443\r\nConnection: close\r\n\r\n")?;
    let mut page = String::new();
    stream.take(1024 * 1024).read_to_string(&mut page)?;
    Ok(page.starts_with("HTTP/1.1 200 OK\r\n")
        && page.contains("<title>Доступ к Gemini · OpenGemini</title>")
        && page.contains("</html>"))
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Action {
    Open,
    Check,
    Snapshot,
}
fn run(action: Action) -> Result<()> {
    let check = action == Action::Check;
    eprintln!("OpenStation  ·  Панель администратора\nПодключаюсь к OpenGemini…");
    let mut tunnel = Tunnel::start()?;
    let release_rx = release::start();
    let until = Instant::now() + Duration::from_secs(18);
    while !tunnel.check()? {
        if Instant::now() >= until {
            return Err("Время подключения истекло.");
        }
        thread::sleep(Duration::from_millis(120));
    }
    if (check && !dashboard().unwrap_or(false)) || !tunnel.check()? {
        return Err("Панель OpenGemini не ответила или прислала неожиданную страницу.");
    }
    let stats = relay::fetch(tunnel.ssh.id()).ok_or("Не удалось прочитать сводку OpenGemini.")?;
    let wait = if action == Action::Open {
        Duration::from_millis(650)
    } else {
        Duration::from_secs(15)
    };
    let (downloads, pending) = match release_rx.recv_timeout(wait) {
        Ok(v) => (v, None),
        Err(mpsc::RecvTimeoutError::Timeout) => (None, Some(release_rx)),
        Err(_) => (None, None),
    };
    if !tunnel.check()? {
        return Err("Потеряно подключение к OpenGemini.");
    }
    if action == Action::Snapshot {
        let html = view::render(&stats, downloads.as_ref(), view::Mode::Snapshot, false);
        drop(tunnel);
        io::stdout()
            .write_all(html.as_bytes())
            .map_err(|_| "Не удалось сохранить сводку.")?;
        return Ok(());
    }
    if check {
        let t = stats.totals;
        println!(
            "Регистрации {} · в сети {} · не в сети {} · подключены {} · сеансов {} · разбивка {}",
            t.registrations,
            t.online,
            t.granted - t.online,
            t.active,
            t.sessions,
            if stats.breakdown {
                "доступна"
            } else {
                "временно недоступна"
            }
        );
        if let Some(rev) = &downloads {
            let [max, one, midi] = rev
                .downloads
                .map(|n| n.map(|v| v.to_string()).unwrap_or_else(|| "—".into()));
            println!(
                "Загрузки v{} · Max {max} · One {one} · Midi {midi}",
                rev.version
            );
        } else {
            println!("Счётчики загрузок временно недоступны.")
        }
    }
    let desk = portal::Portal::start(tunnel.ssh.id(), stats, downloads, pending)?;
    if !desk.test().unwrap_or(false) {
        return Err("Локальная сводка не ответила.");
    }
    if check {
        drop(desk);
        drop(tunnel);
        if listener()?.is_some() {
            return Err("Порт сводки остался занят после проверки.");
        }
        println!("Обе страницы ответили HTTP 200. Сводка и туннель закрыты.");
        return Ok(());
    }
    let local = desk.url();
    let url: Vec<u16> = local.encode_utf16().chain([0]).collect();
    // SAFETY: NUL-terminated loopback URL built from our own listening socket.
    let opened = unsafe {
        ShellExecuteW(
            ptr::null_mut(),
            ptr::null(),
            url.as_ptr(),
            ptr::null(),
            ptr::null(),
            1,
        )
    };
    if opened <= 32 {
        println!("Браузер не открылся. Скопируйте адрес вручную.")
    }
    println!(
        "{local}\n\nПанель доступна, пока открыто это окно.\nЧтобы закрыть доступ, нажмите Enter или закройте окно."
    );
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        let _ = io::stdin().read_line(&mut String::new());
        let _ = tx.send(());
    });
    while let Err(mpsc::RecvTimeoutError::Timeout) = rx.recv_timeout(Duration::from_secs(2)) {
        if !tunnel.check()? {
            return Err("Соединение закрыто.");
        }
    }
    Ok(())
}
fn main() -> ExitCode {
    let action = match env::args_os().nth(1) {
        None => Action::Open,
        Some(arg) if arg == "--check" => Action::Check,
        Some(arg) if arg == "--snapshot" => Action::Snapshot,
        _ => {
            eprintln!("OpenStation-Admin.exe [--check | --snapshot]");
            return ExitCode::FAILURE;
        }
    };
    match run(action) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("{e}");
            if action == Action::Open && io::stdin().is_terminal() {
                eprintln!("Нажмите Enter, чтобы выйти.");
                let _ = io::stdin().read_line(&mut String::new());
            }
            ExitCode::FAILURE
        }
    }
}
