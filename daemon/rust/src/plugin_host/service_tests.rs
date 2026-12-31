//! Device fixture. Build host-sdk/examples/echo.rs for the device and place
//! the result as echo37 beside this test executable in a private directory.
//! Run as the host UID (0) with --include-ignored plugin_host:: on that device.
use super::*;
use sha2::{Digest, Sha256};
use std::fs;
use std::io::{Cursor, ErrorKind};
use std::net::{Ipv4Addr, TcpListener, TcpStream};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::fs::{DirBuilderExt, PermissionsExt};
use std::path::PathBuf;
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};
use tungstenite::{Message, WebSocket, protocol::Role};

const ID: &str = "test-screen";
struct Files(PathBuf);
impl Files {
    fn new() -> Self {
        let home = std::env::current_exe().unwrap();
        let parent = home.parent().unwrap();
        let root = parent.join(format!("test-host-{}", std::process::id()));
        fs::DirBuilder::new().mode(0o700).create(&root).unwrap();
        let files = Self(root);
        for dir in ["trusted", "installed", "installed/test-screen"] {
            fs::DirBuilder::new()
                .mode(0o700)
                .create(files.0.join(dir))
                .unwrap();
        }
        fs::copy(parent.join("echo37"), files.binary()).expect("echo37 fixture required");
        fs::set_permissions(files.binary(), fs::Permissions::from_mode(0o644)).unwrap();
        files
    }
    fn binary(&self) -> PathBuf {
        self.0.join("installed/test-screen/test-server")
    }
    fn pin(&self) -> PathBuf {
        self.0.join("trusted/test-screen.sha256")
    }
    fn contract(&self) -> Contract {
        let digest = Sha256::digest(fs::read(self.binary()).unwrap());
        let mut m = manifest();
        m["files"][0]["sha256"] = json!(format!("{digest:x}"));
        m["pluginHost"]["service"]["http"] = json!(["status"]);
        m["pluginHost"]["service"]["websocket"] = json!(["video"]);
        Contract::parse(&m).unwrap()
    }
    fn close(&self) {
        let threads = {
            let mut s = ffi::host();
            s.transition(REMOVE, ID, None, false);
            let threads = s.shutdown_services();
            *s = Host::default();
            threads
        };
        for thread in threads {
            thread.join().unwrap();
        }
    }
}
impl Drop for Files {
    fn drop(&mut self) {
        self.close();
        let _ = fs::remove_file(self.0.join("installed/test-calendar/test-server"));
        let _ = fs::remove_file(self.0.join("trusted/test-calendar.sha256"));
        let _ = fs::remove_dir(self.0.join("installed/test-calendar"));
        for path in [self.pin(), self.binary()] {
            let _ = fs::remove_file(path);
        }
        for dir in ["installed/test-screen", "installed", "trusted", ""] {
            let _ = fs::remove_dir(self.0.join(dir));
        }
    }
}
fn start(join: &Value, buffered: &[Message]) -> (WebSocket<TcpStream>, JoinHandle<()>) {
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    let peer = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
    peer.set_read_timeout(Some(Duration::from_secs(3))).unwrap();
    peer.set_write_timeout(Some(Duration::from_secs(3)))
        .unwrap();
    let (server, _) = listener.accept().unwrap();
    // Exactly reproduce the HTTP worker passing multiple already-read frames.
    let mut memory = WebSocket::from_raw_socket(Cursor::new(Vec::new()), Role::Client, None);
    memory.send(Message::Text(join.to_string())).unwrap();
    for msg in buffered {
        memory.send(msg.clone()).unwrap();
    }
    let pre = std::mem::take(memory.get_mut().get_mut());
    let job = thread::spawn(move || stream::serve(server, &pre).unwrap());
    (WebSocket::from_raw_socket(peer, Role::Client, None), job)
}

fn receive(ws: &mut WebSocket<TcpStream>) -> Value {
    let msg = ws.read().unwrap();
    serde_json::from_slice(&msg.into_data()).unwrap()
}
fn call(req: Value) -> Reply {
    ffi::request(Some(req.to_string().as_bytes()), true)
}

#[test]
#[ignore = "requires host UID and host-sdk echo37 fixture"]
fn device_two_services_interop_v1_and_revocation() {
    let _guard = ffi::TEST_LOCK.lock().unwrap();
    assert_eq!(unsafe { libc::getuid() }, 0);
    let files = Files::new();
    let digest = files.contract().service.unwrap().digest;
    let provider = "test-calendar";
    fs::DirBuilder::new()
        .mode(0o700)
        .create(files.0.join("installed/test-calendar"))
        .unwrap();
    fs::copy(
        files.binary(),
        files.0.join("installed/test-calendar/test-server"),
    )
    .unwrap();
    for id in [ID, provider] {
        let pin = files.0.join(format!("trusted/{id}.sha256"));
        fs::write(&pin, &digest).unwrap();
        fs::set_permissions(pin, fs::Permissions::from_mode(0o600)).unwrap();
    }
    let mut m = manifest();
    m["files"][0]["sha256"] = json!(digest);
    m["pluginHost"]["service"]["http"] = json!(["agenda-fixture", "burst-fixture"]);
    m["pluginHost"]["interop"] = json!({"version":1,"dependencies":{"test-calendar":{
        "minVersion":"1.0","actions":["next"],"events":["changed"]}}});
    let client = Contract::parse(&m).unwrap();
    m["id"] = json!(provider);
    m["pluginHost"]["service"]["http"] = json!([]);
    m["pluginHost"]["interop"] = json!({"version":1,"actions":{"next":[ID]},
        "publish":{"changed":[ID]}});
    let calendar = Contract::parse(&m).unwrap();
    let token = {
        let mut h = ffi::host();
        assert!(h.extensions.is_empty());
        h.runtime.root = Some(files.0.clone());
        h.transition(INSTALL, ID, Some(client), true);
        assert!(!h.extensions[ID].enabled);
        h.transition(INSTALL, provider, Some(calendar), true);
        login(&mut h, ffi::now())
    };
    let req = json!({"id":ID,"token":token,"op":"request","route":"agenda-fixture","params":{}});
    let mut spoof = req.clone();
    spoof["route"] = json!("host-action");
    spoof["params"] = json!({"caller":"test-screen","action":"erase"});
    assert_eq!(call(spoof).status, 403);
    let response = call(req.clone());
    assert_eq!(response.status, 200, "{}", response.body);
    let data = &response.body["result"];
    assert_eq!(data["calendar"]["actions"], json!(["next"]), "{data}");
    assert_eq!(data["denied"], "action_denied");
    assert_eq!(data["result"]["caller"], ID);
    assert_eq!(data["result"]["args"], json!({"days":2}));
    assert_ne!(data["caller"], data["result"]["provider"]);
    assert_eq!(data["result"]["sent"], 1);
    let event = &data["events"]["events"][0];
    assert_eq!(event["plugin_id"], provider);
    assert_eq!(event["topic"], "changed");
    assert_eq!(event["data"]["revision"], 17);
    let mut burst = req.clone();
    burst["route"] = json!("burst-fixture");
    let limited = call(burst);
    assert_eq!(limited.body["result"]["error"], "rate_limited");
    assert_eq!(limited.body["result"]["pid"], data["caller"]);
    std::thread::sleep(std::time::Duration::from_millis(1050));
    let resumed = call(req.clone());
    assert_eq!(resumed.body["result"]["caller"], data["caller"]);
    assert_eq!(resumed.body["result"]["result"]["sent"], 1);
    ffi::host().transition(DISABLE, provider, None, false);
    assert_eq!(call(req.clone()).status, 404);
    ffi::host().transition(ENABLE, provider, None, true);
    assert_eq!(call(req).status, 403);
    files.close();
}

#[test]
#[ignore = "requires host UID and host-sdk echo37 fixture"]
fn device_service_http_video_and_disconnect() {
    let _guard = ffi::TEST_LOCK.lock().unwrap();
    assert_eq!(
        unsafe { libc::getuid() },
        0,
        "fixture must start as the station host"
    );
    let files = Files::new();
    let contract = files.contract();
    let service = contract.service.as_ref().unwrap();
    let spawn = || process::Process::spawn(&files.0, ID, service);
    assert!(matches!(spawn(),Err(e) if e.kind()==ErrorKind::NotFound));
    fs::write(files.pin(), "00".repeat(32)).unwrap();
    assert!(matches!(spawn(),Err(e) if e.kind()==ErrorKind::PermissionDenied));
    fs::write(files.pin(), &service.digest).unwrap();
    fs::set_permissions(files.pin(), fs::Permissions::from_mode(0o600)).unwrap();
    fs::set_permissions(files.binary(), fs::Permissions::from_mode(0o666)).unwrap();
    assert!(matches!(spawn(),Err(e) if e.kind()==ErrorKind::PermissionDenied));
    fs::set_permissions(files.binary(), fs::Permissions::from_mode(0o644)).unwrap();

    let token = {
        let mut h = ffi::host();
        assert!(h.extensions.is_empty());
        h.runtime.root = Some(files.0.clone());
        h.transition(INSTALL, ID, Some(contract), true);
        login(&mut h, ffi::now())
    };
    let params = json!({"query":"фото","profile":"720p"});
    let req = json!({"id":ID,"token":token,"op":"request","route":"status","params":params});
    let mut wrong = req.clone();
    wrong["route"] = json!("lifecycle");
    assert_eq!(call(wrong).status, 403);
    assert!(ffi::host().extensions[ID].worker.is_none());
    // Deliberately duplicate a harmless non-CLOEXEC FD like an old library.
    let null = fs::File::open("/dev/null").unwrap();
    let raw = unsafe { libc::fcntl(null.as_raw_fd(), libc::F_DUPFD, 77) };
    assert_eq!(raw, 77);
    let inherited_test = unsafe { OwnedFd::from_raw_fd(raw) };
    let reply = call(req.clone());
    assert_eq!(
        unsafe { libc::fcntl(inherited_test.as_raw_fd(), libc::F_GETFD) },
        0
    );
    drop(inherited_test);
    assert_eq!(reply.status, 200, "{}", reply.body);
    let status = &reply.body["result"];
    assert_eq!(status["event"], json!({"event":"onInstall","id":ID}));
    assert_eq!(status["params"], params);
    assert_eq!(status["inheritedTestFd"], false);
    assert_eq!(status["uid"], 2000);
    assert_eq!(status["gid"], 2000);
    assert_eq!(status["nnp"], 1);
    assert_eq!(status["groups"], "");
    assert_eq!(status["caps"], "0000000000000000");
    let pid = status["pid"].as_u64().unwrap();
    assert_eq!(call(req.clone()).body["result"]["pid"], pid);
    let mut join = json!({"id":ID,"token":token,"route":"video","params":params});
    let (mut client, thread) = start(&join, &[]);
    assert_eq!(receive(&mut client)["error"], "lease_required");
    thread.join().unwrap();

    join["lease"] = begin(&mut ffi::host(), ffi::now(), &token);
    let first = Message::Binary(vec![1, 0, 0, 0, 1, 0x65, 0xaf, 0x46]);
    let second = Message::Text("stop".to_string());
    let (mut client, thread) = start(&join, &[first.clone(), second.clone()]);
    assert_eq!(
        receive(&mut client),
        json!({"route":"video","params":params})
    );
    assert_eq!(client.read().unwrap(), first);
    assert_eq!(client.read().unwrap(), second);
    let (mut duplicate, other) = start(&join, &[]);
    assert_eq!(receive(&mut duplicate)["error"], "already_streaming");
    other.join().unwrap();
    assert!(ffi::host().access.remaining(ffi::now()) > 0);
    let start_close = Instant::now();
    drop(client);
    thread.join().unwrap();
    assert_eq!(ffi::host().access.remaining(ffi::now()), 0);
    assert!(start_close.elapsed() < Duration::from_secs(2));
    println!(
        "uid=2000 gid=2000 caps=0 nnp=1, 2 buffered messages, lease released in {:?}",
        start_close.elapsed()
    );
    let (mut client, thread) = start(&join, &[]);
    assert_eq!(receive(&mut client)["error"], "session_expired");
    thread.join().unwrap();

    join["lease"] = begin(&mut ffi::host(), ffi::now(), &token);
    let (mut client, thread) = start(&join, &[]);
    assert_eq!(receive(&mut client)["route"], "video");
    ffi::host().transition(DISABLE, ID, None, false);
    thread.join().unwrap();
    assert_eq!(call(req).status, 404);
    assert_eq!(ffi::host().access.remaining(ffi::now()), 0);
    files.close();
    assert!(!PathBuf::from(format!("/proc/{pid}")).exists());
}
