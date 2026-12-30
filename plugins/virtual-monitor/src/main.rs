//! VirtualMonitor is an optional service, never loaded in openstationd.
#[cfg(any(target_os = "android", target_os = "linux"))]
mod capture;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod metrics;
#[cfg(any(target_os = "android", target_os = "linux"))]
mod station {
    use super::{capture::Capture, metrics::Monitor};
    use openstation_plugin_ipc::server::{self, Message, Service, Stream};
    use openstation_virtual_monitor::Profile;
    use serde_json::{Value, json};
    use std::{env, io};
    #[derive(Default)]
    struct App {
        capture: Capture,
        monitor: Monitor,
    }
    impl Service for App {
        fn post(&self, path: &str, args: Value) -> Value {
            match path {
                "lifecycle" => {
                    if matches!(
                        args["event"].as_str(),
                        Some("onDisable" | "onStop" | "onUpdate" | "onUninstall")
                    ) {
                        self.capture.stop();
                    }
                    json!({"ok":true})
                }
                "status" => {
                    json!({"ok":true,"version":env!("CARGO_PKG_VERSION"),"streaming":self.capture.active(),
                    "profiles":Profile::ALL.map(|p|json!({"id":p.id,"width":p.width,"height":p.height,"bitrate":p.bitrate}))})
                }
                "system" => self.monitor.snapshot(args["full"] == true),
                _ => json!({"ok":false,"error":"unknown_route"}),
            }
        }
        fn stream(&self, path: &str, args: Value, sock: &mut Stream) -> io::Result<()> {
            match path {
                "video" => self.capture.video(args, sock),
                _ => sock
                    .send(Message::Text(
                        json!({"type":"error","code":"unknown_route"}).to_string(),
                    ))
                    .map_err(io::Error::other),
            }
        }
        fn stopping(&self) {
            self.capture.stop();
        }
    }
    pub fn run() -> io::Result<()> {
        // This is a companion to a pinned host service, never a stand-alone
        // network daemon. Refuse an interactive root or unprivileged start.
        let identity = unsafe {
            libc::getuid() == 2000
                && libc::geteuid() == 2000
                && libc::getgid() == 2000
                && libc::getegid() == 2000
                && libc::getgroups(0, std::ptr::null_mut()) == 0
                && libc::prctl(libc::PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1
        };
        if !identity
            || env::var("OPENSTATION_HOST_API").as_deref() != Ok("4")
            || env::var("OPENSTATION_PLUGIN_ID").as_deref() != Ok("virtual-monitor")
        {
            return Err(io::ErrorKind::PermissionDenied.into());
        }
        server::run(App::default())
    }
}
#[cfg(any(target_os = "android", target_os = "linux"))]
fn main() -> std::io::Result<()> {
    station::run()
}
#[cfg(not(any(target_os = "android", target_os = "linux")))]
fn main() -> std::io::Result<()> {
    Err(std::io::ErrorKind::Unsupported.into())
}
