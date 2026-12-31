use super::*;
use std::cell::Cell;
use std::os::unix::fs::symlink;
use std::sync::atomic::{AtomicU32, Ordering};

struct Temp(PathBuf);
impl Temp {
    fn new() -> Self {
        static N: AtomicU32 = AtomicU32::new(0);
        let dir = std::env::temp_dir().join(format!(
            "os-pm-{}-{}",
            std::process::id(),
            N.fetch_add(1, Ordering::Relaxed)
        ));
        DirBuilder::new().mode(0o700).create(&dir).unwrap();
        let mut bytes = vec![0x71; 192_607];
        bytes[..4].copy_from_slice(b"PK\x03\x04");
        let p = dir.join("launcher.apk");
        fs::write(&p, &bytes).unwrap();
        fs::set_permissions(&p, Permissions::from_mode(0o600)).unwrap();
        let data = serde_json::json!({"version":"2.0.51",
            "files":{"launcher":{"fileName":"launcher.apk","size":bytes.len(),"sha256":format!("{:x}",Sha256::digest(&bytes))}}});
        fs::write(dir.join("manifest.json"), data.to_string()).unwrap();
        Self(dir)
    }
    fn apk(&self) -> Option<Apk> {
        Apk::from_trial(
            &self.0,
            &fs::read(self.0.join("manifest.json")).unwrap(),
            "2.0.51",
        )
    }
}
impl Drop for Temp {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

fn reply(code: i32, out: &str) -> io::Result<command::Reply> {
    Ok(command::Reply {
        code: Some(code),
        timeout: false,
        output: out.as_bytes().to_vec(),
    })
}

#[test]
fn trial_only_accepts_a_verified_unchanged_regular_package() {
    let t = Temp::new();
    let apk = t.apk().unwrap();
    let mut start = [0; 4];
    (&apk.file).read_exact(&mut start).unwrap();
    assert_eq!(&start, b"PK\x03\x04");
    let other = t.0.join("other.apk");
    fs::rename(&apk.path, &other).unwrap();
    symlink(&other, &apk.path).unwrap();
    assert!(t.apk().is_none());
    fs::remove_file(&apk.path).unwrap();
    fs::rename(&other, &apk.path).unwrap();
    fs::set_permissions(&apk.path, Permissions::from_mode(0o666)).unwrap();
    assert!(t.apk().is_none());
    fs::set_permissions(&apk.path, Permissions::from_mode(0o600)).unwrap();
    let f = OpenOptions::new().write(true).open(&apk.path).unwrap();
    f.write_all_at(b"x", apk.size - 1).unwrap();
    assert!(t.apk().is_none());
}

#[test]
fn install_pins_input_and_only_uses_the_package_reported_for_user_zero() {
    let t = Temp::new();
    let apk = t.apk().unwrap();
    let dest = t.0.join("active base.apk");
    let path = format!(
        "ignore\npackage:/no/split_config.apk\npackage:{}\r\n",
        dest.display()
    );
    let calls = Cell::new(0);
    install_with(
        &apk,
        false,
        &t.0,
        |args, input, budget| {
            calls.set(calls.get() + 1);
            if let Some(mut file) = input {
                assert_eq!(args, ["install", "--user", "0", "-r", "-S", "192607"]);
                assert!(budget <= INSTALL_TIME);
                fs::rename(&apk.path, t.0.join("moved")).unwrap();
                fs::write(&apk.path, b"do not use").unwrap();
                let mut active = File::create(&dest).unwrap();
                assert_eq!(io::copy(&mut file, &mut active).unwrap(), apk.size);
                return reply(1, "binder lost");
            }
            assert_eq!(args, ["path", "--user", "0", PACKAGE]);
            assert!(budget <= QUERY_TIME);
            reply(0, &path)
        },
        |_| panic!(),
    )
    .unwrap();
    assert_eq!(calls.get(), 3); // preflight query, install and verification
    assert!(!apk.installed(format!("{} \n", dest.display()).as_bytes()));
    let file = OpenOptions::new().write(true).open(&dest).unwrap();
    file.write_all_at(b"x", apk.size - 1).unwrap();
    assert!(!apk.installed(path.as_bytes()));
    let result = install_with(
        &apk,
        false,
        &t.0,
        |args, _, _| {
            if args[0] == "install" {
                reply(0, "Success")
            } else {
                reply(0, &path)
            }
        },
        |_| {},
    );
    assert_eq!(result, Err(Failure::Unverified));
}

#[test]
fn retry_after_daemon_rollback_does_not_replace_an_identical_launcher() {
    let t = Temp::new();
    let apk = t.apk().unwrap();
    let active = t.0.join("base.apk");
    fs::copy(&apk.path, &active).unwrap();
    for legacy in [true, false] {
        let n = Cell::new(0);
        install_with(
            &apk,
            legacy,
            &t.0,
            |args, stdin, _| {
                assert!(stdin.is_none());
                assert_eq!(args[0], "path");
                n.set(n.get() + 1);
                reply(0, &format!("package:{}", active.display()))
            },
            |_| panic!("retry must not pause"),
        )
        .unwrap();
        assert_eq!(n.get(), 1);
    }
}

#[test]
fn marshmallow_uses_one_verified_copy_and_discards_it_on_every_exit() {
    for reject in [false, true] {
        let t = Temp::new();
        let apk = t.apk().unwrap();
        let dest = t.0.join("installed.apk");
        let outcome = install_with(
            &apk,
            true,
            &t.0,
            |args, input, _| {
                assert!(input.is_none());
                if args[0] == "install" {
                    assert_eq!(&args[..4], ["install", "--user", "0", "-r"]);
                    let staged = Path::new(args[4]);
                    assert_ne!(staged, apk.path);
                    assert!(apk.same(staged).unwrap());
                    assert_eq!(fs::metadata(staged).unwrap().mode() & 0o777, 0o644);
                    assert_eq!(
                        fs::metadata(staged.parent().unwrap()).unwrap().mode() & 0o777,
                        0o711
                    );
                    if reject {
                        return reply(1, "INSTALL_FAILED_VERSION_DOWNGRADE");
                    }
                    fs::copy(staged, &dest).unwrap();
                    return reply(0, "Success");
                }
                assert_eq!(args, ["path", PACKAGE]);
                reply(0, &format!("package:{}", dest.display()))
            },
            |_| {},
        );
        assert_eq!(outcome.is_err(), reject);
        assert!(fs::read_dir(&t.0).unwrap().all(|p| {
            !p.unwrap()
                .file_name()
                .to_string_lossy()
                .starts_with("openstation-pm-")
        }));
        assert_eq!(fs::metadata(&apk.path).unwrap().mode() & 0o777, 0o600);
    }
}

#[test]
fn replaced_path_cannot_be_submitted_for_modern_fallback() {
    let t = Temp::new();
    let apk = t.apk().unwrap();
    let result = install_with(
        &apk,
        false,
        &t.0,
        |args, input, _| {
            if args[0] == "install" {
                assert!(input.is_some());
                fs::rename(&apk.path, t.0.join("old")).unwrap();
                fs::write(&apk.path, vec![0; apk.size as usize]).unwrap();
            }
            reply(1, "unsupported")
        },
        |_| {},
    );
    assert_eq!(result, Err(Failure::File));
}

// Read-only smoke test. Never invoke install, grant or set-home on a real
// device. Exercise the exact binder command and byte check the updater uses.
#[cfg(target_os = "android")]
#[test]
#[ignore = "requires an existing OpenStation launcher"]
fn existing_launcher_matches_user_zero_on_the_device() {
    let reply = command::run(
        "/system/bin/pm",
        &["path", "--user", "0", PACKAGE],
        None,
        true,
        QUERY_TIME,
    )
    .unwrap();
    assert!(reply.success());
    let path = reply
        .output
        .split(|&v| v == b'\n')
        .find_map(|s| s.strip_prefix(b"package:"))
        .unwrap();
    let apk = Apk::new(Path::new(OsStr::from_bytes(path))).unwrap();
    assert!(apk.installed(&reply.output));
    assert!(apk.size > 256);
}
