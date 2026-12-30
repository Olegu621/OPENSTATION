//! Test fixture for the host. Uses only the inherited socket, no TCP listener.
#[cfg(any(target_os = "linux", target_os = "android"))]
mod fixture {
    use openstation_plugin_ipc::server::{Message, Service, Stream};
    use serde_json::{Value, json};
    use std::{fs, io, sync::Mutex};
    #[derive(Default)]
    pub struct Echo(Mutex<Value>);

    impl Service for Echo {
        fn post(&self, route: &str, params: Value) -> Value {
            let mut last = self.0.lock().unwrap();
            match route {
                "lifecycle" => {
                    *last = params;
                    json!({"accepted":true})
                }
                "status" => {
                    let info = fs::read_to_string("/proc/self/status").unwrap_or_default();
                    let field = |key| {
                        info.lines()
                            .find_map(|s| s.strip_prefix(key))
                            .unwrap_or_default()
                            .trim()
                    };
                    json!({"pid":std::process::id(), "event":*last, "params":params,
                        "uid":unsafe {libc::getuid()}, "gid":unsafe{libc::getgid()},
                        "nnp":unsafe {libc::prctl(libc::PR_GET_NO_NEW_PRIVS,0,0,0,0)},
                        "inheritedTestFd":unsafe{libc::fcntl(77, libc::F_GETFD)} >= 0,
                        "caps":field("CapEff:"), "groups":field("Groups:")})
                }
                _ => json!({"error":"unsupported"}),
            }
        }
        fn stream(&self, route: &str, params: Value, socket: &mut Stream) -> io::Result<()> {
            let meta = json!({"route":route, "params":params});
            socket
                .send(Message::Text(meta.to_string()))
                .map_err(io::Error::other)?;
            while let Ok(msg) = socket.read() {
                match msg {
                    Message::Binary(_) | Message::Text(_) => {
                        socket.send(msg).map_err(io::Error::other)?
                    }
                    Message::Close(_) => break,
                    _ => {}
                }
            }
            Ok(())
        }
    }
}

#[cfg(any(target_os = "linux", target_os = "android"))]
fn main() -> std::io::Result<()> {
    openstation_plugin_ipc::server::run(fixture::Echo::default())
}
#[cfg(not(any(target_os = "linux", target_os = "android")))]
fn main() {
    eprintln!("This example requires a Plugin Host on Linux or Android.");
}
