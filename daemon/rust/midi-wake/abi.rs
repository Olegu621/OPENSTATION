//! Stock libraries must match both the process ABI and its dynamic loader.
use std::fs::{self, File};
use std::io::Read;
use std::path::{Path, PathBuf};

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
pub enum Abi {
    ArmHf,
    Aarch64,
}

impl Abi {
    pub fn from_elf(p: &Path) -> Option<Self> {
        let mut h = [0; 20];
        if !p.is_file() {
            return None;
        }
        File::open(p).ok()?.read_exact(&mut h).ok()?;
        if &h[..4] != b"\x7fELF" || h[5..7] != [1, 1] || !matches!(&h[16..18], [2, 0] | [3, 0]) {
            return None;
        }
        match (h[4], u16::from_le_bytes([h[18], h[19]])) {
            (1, 40) => Some(Self::ArmHf),
            (2, 183) => Some(Self::Aarch64),
            _ => None,
        }
    }

    pub fn library(self, dir: &Path) -> Option<PathBuf> {
        let exact = dir.join("libyandex_evil.so");
        if Self::from_elf(&exact) == Some(self) {
            return Some(exact);
        }
        fs::read_dir(dir)
            .ok()?
            .flatten()
            .map(|e| e.path())
            .filter(|p| {
                p.file_name()
                    .and_then(|n| n.to_str())
                    .and_then(|n| n.strip_prefix("libyandex_evil.so."))
                    .is_some_and(|s| {
                        !s.is_empty()
                            && s.split('.')
                                .all(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit()))
                    })
            })
            .filter(|p| Self::from_elf(p) == Some(self))
            .min()
    }
}

pub const LIB_DIRS: &[&str] = &[
    "/system/vendor/quasar/libs",
    "/system/vendor/quasar/libs64",
    "/system/vendor/quasar/lib64",
    "/system/vendor/quasar/lib",
    "/system/vendor/quasar/lib32",
    "/system/vendor/quasar",
    "/vendor/quasar/libs",
    "/vendor/quasar/libs64",
    "/vendor/quasar/lib64",
    "/vendor/quasar/lib",
    "/system/vendor/lib64",
    "/system/vendor/lib",
    "/usr/lib64",
    "/usr/lib",
    "/lib64",
    "/lib",
];
