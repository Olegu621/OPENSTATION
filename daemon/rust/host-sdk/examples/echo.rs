//! Test fixture for the host. Uses only the inherited socket, no TCP listener.
#[cfg(any(target_os = "linux", target_os = "android"))]
mod fixture {
    use openstation_plugin_ipc::interop;
    use openstation_plugin_ipc::server::{Message, Service, Stream};
    use serde_json::{Value, json};
    use std::{fs, io, sync::Mutex};
    #[derive(Default)]
    pub struct Echo(Mutex<Value>);

    impl Service for Echo {
        fn action(&self, caller: &str, action: &str, args: Value) -> io::Result<Value> {
            if caller != "test-screen" || action != "next" {
                return Err(io::ErrorKind::PermissionDenied.into());
            }
            let event = interop::publish("changed", json!({"revision": 17}))?;
            Ok(
                json!({"caller":caller,"args":args,"sent":event["delivered"],
                "provider":std::process::id()}),
            )
        }
        fn post(&self, route: &str, params: Value) -> Value {
            let mut last = self.0.lock().unwrap();
            match route {
                "lifecycle" => {
                    *last = params;
                    json!({"accepted":true})
                }
                "agenda-fixture" => {
                    // Fixed fixture actions. A web client may never relay a
                    // plugin id, method, event name or caller from its input.
                    let run = || -> io::Result<Value> {
                        let calendar = interop::discover("test-calendar")?;
                        let denied =
                            interop::call_plugin("test-calendar", "erase", json!({})).unwrap_err();
                        let result =
                            interop::call_plugin("test-calendar", "next", json!({"days":2}))?;
                        let events = interop::events(0)?;
                        Ok(
                            json!({"calendar":calendar,"denied":denied.to_string(),"result":result,
                            "events":events,"caller":std::process::id()}),
                        )
                    };
                    run().unwrap_or_else(|e| json!({"error":e.to_string()}))
                }
                "burst-fixture" => {
                    for _ in 0..65 {
                        if let Err(e) = interop::dependencies() {
                            return json!({"error":e.to_string(), "pid":std::process::id()});
                        }
                    }
                    json!({"error":"missing_limit"})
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
