//! Choose a glibc child for the *vendor library*, not the musl daemon's pointer width.
//! 2.0.47 checks midi_alice_wake for ELF32/EM_ARM. Keep that file for armhf
//! users, and provision the other ABI from the same verified daemon update.
#[path = "../midi-wake/abi.rs"]
mod abi;
use abi::{Abi, LIB_DIRS};
use std::path::{Path, PathBuf};

#[derive(Debug, PartialEq, Eq)]
struct Backend {
    abi: Abi,
    library: PathBuf,
    loader: PathBuf,
}

impl Abi {
    fn loaders(self) -> &'static [&'static str] {
        match self {
            Self::Aarch64 => &[
                "/lib/ld-linux-aarch64.so.1",
                "/lib64/ld-linux-aarch64.so.1",
                "/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1",
            ],
            Self::ArmHf => &[
                "/lib/ld-linux-armhf.so.3",
                "/lib32/ld-linux-armhf.so.3",
                "/lib/arm-linux-gnueabihf/ld-linux-armhf.so.3",
            ],
        }
    }

    fn search_path(self, library: &Path) -> Vec<PathBuf> {
        let defaults: &[&str] = match self {
            Self::Aarch64 => &[
                "/system/vendor/quasar/libs64",
                "/system/vendor/quasar/lib64",
                "/system/vendor/quasar/libs",
                "/lib/aarch64-linux-gnu",
                "/usr/lib/aarch64-linux-gnu",
                "/lib64",
                "/usr/lib64",
                "/usr/lib",
                "/lib",
            ],
            Self::ArmHf => &[
                "/system/vendor/quasar/libs",
                "/system/vendor/quasar/lib32",
                "/lib/arm-linux-gnueabihf",
                "/usr/lib/arm-linux-gnueabihf",
                "/lib32",
                "/usr/lib32",
                "/usr/lib",
                "/lib",
            ],
        };
        std::iter::once(library.to_owned())
            .chain(defaults.iter().map(PathBuf::from).filter(|p| p != library))
            .collect()
    }
}

fn choose(root: &Path, preferred: Option<&Path>, force: Option<Abi>) -> Result<Backend, String> {
    let board = |name: &str| root.join(name.trim_start_matches('/'));
    let dirs: Vec<_> = preferred
        .filter(|p| p.is_absolute())
        .map(Path::to_owned)
        .into_iter()
        .chain(LIB_DIRS.iter().map(|name| board(name)))
        .collect();
    let mut have_loader = false;
    for abi in [Abi::Aarch64, Abi::ArmHf] {
        if force.is_some_and(|want| want != abi) {
            continue;
        }
        let Some(loader) = abi
            .loaders()
            .iter()
            .map(|name| board(name))
            .find(|path| Abi::from_elf(path) == Some(abi))
        else {
            continue;
        };
        have_loader = true;
        if let Some(dir) = dirs.iter().find(|dir| abi.library(dir).is_some()) {
            return Ok(Backend {
                abi,
                library: dir.clone(),
                loader,
            });
        }
    }
    Err(if have_loader {
        "Миди не нашла штатную библиотеку распознавания libyandex_evil.so для доступной архитектуры."
    } else {
        "Миди не нашла системный загрузчик glibc для aarch64 или armhf."
    }.into())
}

#[cfg(unix)]
fn provision(dir: &Path, image: &[u8]) -> std::io::Result<PathBuf> {
    use std::{
        fs,
        io::{self, Write},
        os::unix::fs::{MetadataExt, OpenOptionsExt, PermissionsExt},
    };
    let target = dir.join("midi_alice_wake_aarch64");
    let parent = dir.metadata()?;
    if !parent.is_dir() || parent.mode() & 0o002 != 0 {
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            "небезопасный каталог помощника",
        ));
    }
    if let Ok(meta) = target.symlink_metadata() {
        if !meta.is_file() || meta.nlink() != 1 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "путь помощника занят",
            ));
        }
        if meta.mode() & 0o7777 == 0o755
            && meta.len() == image.len() as u64
            && fs::read(&target).is_ok_and(|bytes| bytes == image)
        {
            return Ok(target);
        }
    }
    // A crash cannot replace a working child with a partial write.
    let mut tmp = dir.join(format!(".midi-wake-{}", std::process::id()));
    let mut file = (0..16)
        .find_map(|i| {
            tmp.set_extension(i.to_string());
            match fs::OpenOptions::new()
                .write(true)
                .create_new(true)
                .mode(0o600)
                .open(&tmp)
            {
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => None,
                result => Some(result),
            }
        })
        .ok_or_else(|| {
            io::Error::new(
                io::ErrorKind::AlreadyExists,
                "временный файл помощника занят",
            )
        })??;
    let installed = (|| {
        file.write_all(image)?;
        file.set_permissions(fs::Permissions::from_mode(0o755))?;
        file.sync_all()?;
        drop(file);
        fs::rename(&tmp, &target)
    })();
    if installed.is_err() {
        let _ = fs::remove_file(tmp);
    }
    installed?;
    Ok(target)
}

#[cfg(all(feature = "midi-wake", target_os = "linux", target_arch = "aarch64"))]
mod launch {
    use super::*;
    use std::{
        env, fs,
        os::fd::IntoRawFd,
        process::{Command, Stdio},
    };

    const ARM64: &[u8] = include_bytes!(env!("OPENSTATION_MIDI_WAKE64"));
    fn start() -> Result<(i32, i32, i32, &'static str), String> {
        let custom = env::var_os("OPENSTATION_MIDI_WAKE_HELPER")
            .filter(|p| !p.is_empty())
            .map(PathBuf::from);
        let force=custom.as_ref().map(|p|{
            Abi::from_elf(p).filter(|_|p.is_absolute())
                .ok_or("OPENSTATION_MIDI_WAKE_HELPER должен указывать на исполняемый файл ARM для Linux.")
        }).transpose()?;
        let preferred = env::var_os("OPENSTATION_YEVIL_DIR").map(PathBuf::from);
        let backend = choose(Path::new("/"), preferred.as_deref(), force)?;
        let dir = ["/data/openstation", "/data/local/openstation"]
            .iter()
            .map(Path::new)
            .find(|dir| dir.join("midi_alice_wake").is_file())
            .unwrap_or(Path::new("/data/openstation"));
        let helper = match custom {
            Some(path) => path,
            None if backend.abi == Abi::Aarch64 => provision(dir, ARM64)
                .map_err(|e| format!("Не удалось установить помощника Миди для aarch64. {e}"))?,
            None => dir.join("midi_alice_wake"),
        };
        if Abi::from_elf(&helper) != Some(backend.abi) {
            return Err(format!(
                "Нет совместимого помощника Миди в {}",
                helper.display()
            ));
        }
        let paths = env::join_paths(backend.abi.search_path(&backend.library))
            .map_err(|e| e.to_string())?;
        let log = dir.join("midi_alice_wake.log");
        let stderr = if log.symlink_metadata().is_ok_and(|m| !m.is_file()) {
            Stdio::null()
        } else {
            fs::OpenOptions::new()
                .append(true)
                .create(true)
                .open(log)
                .map(Stdio::from)
                .unwrap_or_else(|_| Stdio::null())
        };
        let mut cmd = if backend.loader == Path::new(backend.abi.loaders()[0]) {
            Command::new(&helper)
        } else {
            let mut cmd = Command::new(backend.loader);
            cmd.arg(&helper);
            cmd
        };
        let mut child = cmd
            .env("OPENSTATION_YEVIL_DIR", &backend.library)
            .env("LD_LIBRARY_PATH", paths)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(stderr)
            .spawn()
            .map_err(|e| format!("Не удалось запустить {}. {e}", helper.display()))?;
        let (Some(input), Some(output)) = (child.stdin.take(), child.stdout.take()) else {
            let _ = child.kill();
            let _ = child.wait();
            return Err("Не удалось открыть аудиоканал Миди.".into());
        };
        let name = if backend.abi == Abi::Aarch64 {
            "aarch64"
        } else {
            "armhf"
        };
        // The existing reader takes responsibility for waitpid. Both pipe ends
        // were created close-on-exec before fork, including on concurrent starts.
        Ok((
            child.id() as i32,
            input.into_raw_fd(),
            output.into_raw_fd(),
            name,
        ))
    }

    /// # Safety
    /// The caller provides two distinct writable descriptors and a separate
    /// buffer of at least len bytes for a NUL-terminated ABI name or diagnostic.
    #[unsafe(no_mangle)]
    pub unsafe extern "C" fn os_midi_wake_start(
        input: *mut i32,
        output: *mut i32,
        msg: *mut u8,
        len: usize,
    ) -> i32 {
        if input.is_null() || output.is_null() || msg.is_null() || len == 0 {
            return -1;
        }
        let (pid, detail) = match start() {
            Ok((pid, tx, rx, name)) => {
                unsafe {
                    input.write(tx);
                    output.write(rx);
                }
                (pid, name.to_owned())
            }
            Err(err) => (-1, err),
        };
        let mut n = detail.len().min(len - 1);
        while !detail.is_char_boundary(n) {
            n -= 1;
        }
        unsafe {
            std::ptr::copy_nonoverlapping(detail.as_ptr(), msg, n);
            msg.add(n).write(0);
        }
        pid
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        fs,
        sync::atomic::{AtomicU32, Ordering},
    };
    struct Root(PathBuf);
    impl Root {
        fn new() -> Self {
            static NEXT: AtomicU32 = AtomicU32::new(0);
            let name = format!(
                "midi-abi-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            );
            let dir = if cfg!(target_os = "android") {
                PathBuf::from(".")
            } else {
                std::env::temp_dir()
            };
            let path = dir.join(name);
            #[cfg(unix)]
            {
                use std::os::unix::fs::DirBuilderExt;
                fs::DirBuilder::new().mode(0o700).create(&path).unwrap();
            }
            #[cfg(not(unix))]
            fs::create_dir(&path).unwrap();
            Self(path)
        }
        fn elf(&self, rel: &str, abi: Abi) -> PathBuf {
            let target = self.0.join(rel.trim_start_matches('/'));
            let mut data = [0u8; 20];
            data[..7].copy_from_slice(b"\x7fELF\x02\x01\x01");
            data[16] = 3;
            data[18] = 183;
            if abi == Abi::ArmHf {
                data[4] = 1;
                data[18] = 40;
            }
            fs::create_dir_all(target.parent().unwrap()).unwrap();
            fs::write(&target, data).unwrap();
            target
        }
        fn loader(&self, abi: Abi) {
            self.elf(abi.loaders()[0], abi);
        }
        fn select(&self) -> Backend {
            choose(&self.0, None, None).unwrap()
        }
    }
    impl Drop for Root {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }
    const STOCK: &str = "system/vendor/quasar/libs/libyandex_evil.so";
    const STOCK64: &str = "system/vendor/quasar/libs64/libyandex_evil.so";
    #[test]
    fn issue79_no_armhf_interpreter() {
        let r = Root::new();
        r.loader(Abi::Aarch64);
        r.elf("data/openstation/midi_alice_wake", Abi::ArmHf);
        r.elf(STOCK, Abi::Aarch64);
        let b = r.select();
        assert_eq!(b.abi, Abi::Aarch64);
        assert!(b.loader.ends_with("lib/ld-linux-aarch64.so.1"));
        assert_eq!(b.abi.search_path(&b.library)[0], b.library);
    }
    #[test]
    fn compat_userland_preserves_armhf() {
        let r = Root::new();
        r.loader(Abi::ArmHf);
        r.elf(STOCK, Abi::ArmHf);
        assert_eq!(r.select().abi, Abi::ArmHf);
        r.loader(Abi::Aarch64);
        assert_eq!(r.select().abi, Abi::ArmHf);
        r.elf(STOCK64, Abi::Aarch64);
        let b = r.select();
        assert_eq!(b.abi, Abi::Aarch64);
        assert!(b.library.ends_with("libs64"));
        assert_eq!(
            choose(&r.0, None, Some(Abi::ArmHf)).unwrap().abi,
            Abi::ArmHf
        );
    }
    #[test]
    fn refuses_wrong_machine_and_wrong_loader() {
        let r = Root::new();
        r.elf(STOCK, Abi::ArmHf);
        assert!(choose(&r.0, None, None).unwrap_err().contains("glibc"));
        r.elf(Abi::ArmHf.loaders()[0], Abi::Aarch64);
        assert!(choose(&r.0, None, None).is_err());
        r.loader(Abi::Aarch64);
        assert!(
            choose(&r.0, None, None)
                .unwrap_err()
                .contains("libyandex_evil")
        );
        let path = r.elf(STOCK64, Abi::Aarch64);
        let mut h = fs::read(&path).unwrap();
        h[18] = 62;
        fs::write(&path, h).unwrap();
        assert!(choose(&r.0, None, None).is_err());
        fs::write(&path, b"\x7fELF").unwrap();
        assert!(choose(&r.0, None, None).is_err());
    }
    #[test]
    fn supports_versioned_library_and_loader_alias() {
        let r = Root::new();
        r.elf(Abi::Aarch64.loaders()[1], Abi::Aarch64);
        r.elf(&format!("{STOCK}.bak"), Abi::Aarch64);
        assert!(choose(&r.0, None, None).is_err());
        r.elf(&format!("{STOCK}.2.0"), Abi::Aarch64);
        let b = r.select();
        assert!(b.loader.ends_with("lib64/ld-linux-aarch64.so.1"));
        assert!(
            b.abi
                .library(&b.library)
                .unwrap()
                .ends_with("libyandex_evil.so.2.0")
        );
    }
    #[cfg(unix)]
    #[test]
    fn atomic_install_and_idempotent_restart() {
        use std::os::unix::fs::MetadataExt;
        let r = Root::new();
        let old = r.elf("midi_alice_wake", Abi::ArmHf);
        let a = provision(&r.0, b"alpha").unwrap();
        let first = fs::metadata(&a).unwrap().ino();
        let b = provision(&r.0, b"alpha").unwrap();
        assert_eq!(fs::metadata(b).unwrap().ino(), first);
        let c = provision(&r.0, b"bravo").unwrap();
        assert_eq!(fs::read(c).unwrap(), b"bravo");
        assert_eq!(Abi::from_elf(&old), Some(Abi::ArmHf));
        fs::remove_file(&a).unwrap();
        std::os::unix::fs::symlink(&old, &a).unwrap();
        assert!(provision(&r.0, b"bad").is_err());
        assert_eq!(Abi::from_elf(&old), Some(Abi::ArmHf));
    }
}
