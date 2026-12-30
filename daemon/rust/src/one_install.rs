//! Android 6 PackageInstaller for Station One. A private APK is never
//! exposed to DefContainer. Stream a pinned handle into one session,
//! commit at most once and keep the original failure on abandon.
//! Based on the device report and scenarios in OPENSTATION#77.
use std::time::{Duration, Instant};

#[derive(Debug, Default)]
struct Reply {
    code: i32,
    timed_out: bool,
    output: Vec<u8>,
}
impl Reply {
    fn error(msg: &str) -> Self {
        Self {
            code: -1,
            timed_out: false,
            output: msg.as_bytes().to_vec(),
        }
    }
    fn good(&self) -> bool {
        self.code == 0 && !self.timed_out
    }
    fn last(&self) -> &[u8] {
        self.output
            .rsplit(|v| *v == b'\n' || *v == b'\r')
            .find(|s| !s.is_empty())
            .unwrap_or_default()
    }
    fn session(&self) -> Option<&str> {
        let id = self
            .last()
            .strip_prefix(b"Success: created install session [")?
            .strip_suffix(b"]")?;
        if id.len() > 10 || id.first() == Some(&b'0') || !id.iter().all(u8::is_ascii_digit) {
            return None;
        }
        let s = std::str::from_utf8(id).ok()?;
        s.parse::<i32>().ok().filter(|n| *n > 0).map(|_| s)
    }
}
fn install(
    mut run: impl FnMut(&[&str], i32, u32) -> Reply,
    fd: i32,
    sz: u64,
    package: &str,
    deadline: Instant,
) -> Result<Reply, Reply> {
    if fd < 0
        || sz < 256
        || package.len() > 255
        || !package
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || b"_.".contains(&c))
    {
        return Err(Reply::error("Invalid package or APK size"));
    }
    let size = sz.to_string();
    let mut call = |args: &[&str], input| {
        let left = deadline.saturating_duration_since(Instant::now());
        let limit = match args[0] {
            "install-abandon" => 5,
            _ if left.is_zero() => {
                return Reply {
                    timed_out: true,
                    ..Reply::error("APK install timed out")
                };
            }
            kind => left
                .as_secs_f64()
                .ceil()
                .min(if kind == "path" { 8.0 } else { 300.0 }) as u32,
        };
        run(args, input, limit)
    };
    let create = call(
        &[
            "install-create",
            "--user",
            "0",
            "-r",
            "-g",
            "-d",
            "-S",
            &size,
        ],
        -1,
    );
    let Some(s) = create.session() else {
        return Err(create);
    };
    let id = s.to_owned();
    let tx = (|| {
        if !create.good() {
            return Err(create);
        }
        let write = call(&["install-write", "-S", &size, &id, "base.apk", "-"], fd);
        if !write.good() || write.last() != format!("Success: streamed {size} bytes").as_bytes() {
            return Err(write);
        }
        let commit = call(&["install-commit", &id], -1);
        if !commit.good() || commit.last() != b"Success" {
            return Err(commit);
        }
        Ok(commit)
    })();
    if tx.is_err() {
        let _ = call(&["install-abandon", &id], -1);
        return tx;
    }
    if !package.is_empty() {
        let result = call(&["path", package], -1);
        if !result.good()
            || !result.output.split(|&v| v == b'\n').any(|line| {
                let line = line.strip_suffix(b"\r").unwrap_or(line);
                line.starts_with(b"package:/") && line.ends_with(b".apk") && !line.contains(&0)
            })
        {
            return Err(Reply {
                timed_out: result.timed_out,
                ..Reply::error("pm reported success but the package is missing")
            });
        }
    }
    tx
}

#[cfg(target_os = "android")]
mod android {
    use super::*;
    use std::{
        ffi::{CStr, CString, OsStr, c_char},
        fs::OpenOptions,
        os::{
            fd::AsRawFd,
            unix::{
                ffi::OsStrExt,
                fs::{MetadataExt, OpenOptionsExt},
            },
        },
    };

    #[repr(C)]
    pub struct Request {
        path: *const c_char,
        package: *const c_char,
        bytes: u64,
        dev: u64,
        ino: u64,
        timeout: i32,
    }
    #[repr(C)]
    pub struct Buffer {
        code: i32,
        timed_out: u32,
        len: u32,
        data: [u8; 8192],
    }
    type Exec = unsafe extern "C" fn(*const *const c_char, u32, i32, u32, *mut Buffer);

    fn pinned(
        r: &Request,
        path: &OsStr,
        package: &str,
        exec: Exec,
        out: &mut Buffer,
    ) -> Result<Reply, Reply> {
        let file = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
            .open(path)
            .map_err(|_| Reply::error("Could not open private APK"))?;
        let meta = file
            .metadata()
            .map_err(|_| Reply::error("Could not inspect APK"))?;
        if !meta.is_file() || meta.dev() != r.dev || meta.ino() != r.ino || meta.len() != r.bytes {
            return Err(Reply::error("APK file changed before installation"));
        }
        let call = |args: &[&str], input, limit| {
            let Ok(c) = args
                .iter()
                .map(|arg| CString::new(*arg))
                .collect::<Result<Vec<_>, _>>()
            else {
                return Reply::error("Bad package argument");
            };
            let ptrs: Vec<_> = c.iter().map(|v| v.as_ptr()).collect();
            out.len = 0;
            out.timed_out = 0;
            out.code = -1;
            // SAFETY: all arguments live until the synchronous platform call completes.
            unsafe { exec(ptrs.as_ptr(), ptrs.len() as u32, input, limit, out) };
            Reply {
                code: out.code,
                timed_out: out.timed_out != 0,
                output: out.data[..(out.len as usize).min(out.data.len())].to_vec(),
            }
        };
        install(
            call,
            file.as_raw_fd(),
            r.bytes,
            package,
            Instant::now() + Duration::from_secs(r.timeout.clamp(30, 300) as u64),
        )
    }

    /// # Safety
    /// Pointers and NUL-terminated strings are borrowed for this call. The
    /// caller provides a writable buffer and a synchronous pm adapter.
    #[unsafe(no_mangle)]
    pub unsafe extern "C" fn os_one_install(
        r: *const Request,
        exec: Option<Exec>,
        out: *mut Buffer,
    ) -> i32 {
        if r.is_null() || out.is_null() {
            return 0;
        }
        let Some(exec) = exec else { return 0 };
        // SAFETY: buffers are disjoint by request ABI.
        let (r, out) = unsafe { (&*r, &mut *out) };
        if r.path.is_null() || r.package.is_null() {
            return 0;
        }
        // SAFETY: both strings are non-null, borrowed from the caller.
        let (path, package) = unsafe { (CStr::from_ptr(r.path), CStr::from_ptr(r.package)) };
        let Ok(package) = package.to_str() else {
            return 0;
        };
        let reply = pinned(r, OsStr::from_bytes(path.to_bytes()), package, exec, out);
        let ok = reply.is_ok();
        let reply = reply.unwrap_or_else(|e| e);
        let len = out.data.len().min(reply.output.len());
        out.data[..len].copy_from_slice(&reply.output[..len]);
        out.len = len as u32;
        out.code = reply.code;
        out.timed_out = u32::from(reply.timed_out);
        i32::from(ok)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn res(msg: &str) -> Reply {
        Reply {
            output: msg.as_bytes().to_vec(),
            ..Reply::default()
        }
    }
    fn good(i: usize) -> Reply {
        res([
            "warning\nSuccess: created install session [123]\r\n",
            "Success: streamed 4096 bytes\n",
            "Success\n",
            "package:/data/app/sample/base.apk\n",
        ][i])
    }
    fn simulate(fail: Option<(usize, Reply)>) -> (Result<Reply, Reply>, Vec<String>) {
        let mut calls = Vec::new();
        let mut fail = fail;
        let result = install(
            |args, fd, limit| {
                assert_eq!(fd, if args[0] == "install-write" { 33 } else { -1 });
                assert!((1..=60).contains(&limit));
                let i = calls.len();
                calls.push(args.join(" "));
                if args[0] == "install-abandon" {
                    assert_eq!(limit, 5);
                    return Reply::error("abandon error");
                }
                if fail.as_ref().is_some_and(|(at, _)| *at == i) {
                    fail.take().unwrap().1
                } else {
                    good(i)
                }
            },
            33,
            4096,
            "org.sample",
            Instant::now() + Duration::from_secs(60),
        );
        (result, calls)
    }
    #[test]
    fn private_file_goes_only_to_the_write_step() {
        let (r, c) = simulate(None);
        assert!(r.is_ok());
        assert_eq!(
            c,
            [
                "install-create --user 0 -r -g -d -S 4096",
                "install-write -S 4096 123 base.apk -",
                "install-commit 123",
                "path org.sample"
            ]
        );
    }
    #[test]
    fn untrusted_session_number_is_never_an_argument() {
        for id in [
            "",
            "0",
            "00",
            "001",
            "-1",
            "1;echo",
            "1 2",
            "2147483648",
            "55555555555",
            "19] [1",
        ] {
            let (r, c) = simulate(Some((
                0,
                res(&format!("Success: created install session [{id}]")),
            )));
            assert!(r.is_err() && c.len() == 1)
        }
        assert_eq!(
            res("Success: created install session [2147483647]").session(),
            Some("2147483647")
        );
        assert_eq!(
            res("Failure: Success: created install session [12]").session(),
            None
        )
    }
    #[test]
    fn truncated_or_failed_write_abandons_session() {
        for message in [
            "Success: streamed 4095 bytes",
            "Success: streamed 4096 bytes\nFailure",
            "Success",
            "Failure",
        ] {
            let (r, c) = simulate(Some((1, res(message))));
            assert_eq!(c.last().unwrap(), "install-abandon 123");
            assert_eq!(r.unwrap_err().output, message.as_bytes());
            assert!(!c.iter().any(|a| a.starts_with("install-commit")));
        }
    }
    #[test]
    fn timeout_or_nonzero_exit_wins_over_success_text() {
        for pos in 0..3 {
            for timeout in [true, false] {
                let (r, c) = simulate(Some((
                    pos,
                    Reply {
                        timed_out: timeout,
                        code: if timeout { 0 } else { 1 },
                        ..good(pos)
                    },
                )));
                assert_eq!(r.unwrap_err().timed_out, timeout);
                assert_eq!(c.last().unwrap(), "install-abandon 123");
                assert!(c.iter().filter(|a| a.starts_with("install-commit")).count() <= 1);
            }
        }
        let (r, c) = simulate(Some((2, res("Failure [INSTALL_FAILED_INVALID_URI]"))));
        assert!(r.is_err());
        assert_eq!(c.len(), 4);
    }
    #[test]
    fn no_recommit_after_missing_registration() {
        let (r, c) = simulate(Some((3, res("Success"))));
        assert!(r.is_err());
        assert_eq!(c.last().unwrap(), "path org.sample");
        assert_eq!(c.len(), 4);
    }
    #[test]
    fn invalid_inputs_never_run_pm() {
        for (fd, bytes, pkg) in [
            (0, 1, "p"),
            (-1, 500, "a"),
            (9, 256, "--help"),
            (9, 256, "org.test;id"),
        ] {
            assert!(
                install(
                    |_, _, _| panic!(),
                    fd,
                    bytes,
                    pkg,
                    Instant::now() + Duration::from_secs(1)
                )
                .is_err()
            )
        }
        assert!(
            install(|_, _, _| panic!(), 4, 256, "sample", Instant::now())
                .unwrap_err()
                .timed_out
        );
    }
}
