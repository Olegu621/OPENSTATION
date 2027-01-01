//! Read-only compatibility with the optional Yst1HdmiRefShm v1 route mix.
//! The daemon never provisions the file or installs a producer.

use super::{BYTES, Cursor, DEFAULT_DELAY, Head, MAX_DELAY, SECOND, Window};
use std::fs::{File, Metadata, OpenOptions};
use std::path::{Path, PathBuf};

const HEADER: usize = 64;
const FILE_LEN: u64 = (HEADER + BYTES) as u64;
const MAGIC: u32 = 0x4844_4d49;
const MEDIA: u32 = 1013; // Android AID_MEDIA

pub(super) struct Tap {
    paths: Option<(PathBuf, PathBuf)>,
    file: Option<File>,
    checked: u64,
    cursor: Cursor,
    synced: bool,
    pub(super) delay_ms: i32,
}

impl Tap {
    pub(super) fn new() -> Self {
        Self {
            paths: if cfg!(all(target_os = "android", not(test))) {
                Some((
                    "/data/local/openstation/yst1_hdmi_ref.shm".into(),
                    "/data/local/openstation/hdmi_ref_delay_ms".into(),
                ))
            } else {
                None
            },
            file: None,
            checked: 0,
            cursor: Cursor::default(),
            synced: false,
            delay_ms: DEFAULT_DELAY,
        }
    }

    pub(super) fn reset(&mut self) {
        self.synced = false;
        self.cursor = Cursor::default();
    }

    pub(super) fn read(&mut self, data: &mut [u8], clock: impl Fn() -> u64) -> Option<Window> {
        let (mix, delay) = self.paths.as_ref()?;
        let now = clock();
        if self.checked == 0 || now.saturating_sub(self.checked) >= SECOND {
            self.checked = now;
            self.delay_ms = read_delay(delay).unwrap_or(DEFAULT_DELAY);
            if self.file.is_none() {
                self.file = open(mix);
            }
        }
        let file = self.file.as_ref()?;
        // Recheck the opened inode, including unlink, mode changes and
        // truncation. Never mmap a file whose owner could shrink it.
        if !file
            .metadata()
            .is_ok_and(|m| m.len() == FILE_LEN && allowed(&m, true))
        {
            self.file = None;
            self.reset();
            return None;
        }
        let Some((head, active)) = snapshot(|dst, at| pread(file, dst, at), data) else {
            // A torn or changed header cannot prove continuity. Wait for a
            // stable watermark and consume only audio newer than that point.
            self.reset();
            return None;
        };
        if !self.synced || !active {
            self.cursor.skip(head.frames);
            self.synced = true;
            return None;
        }
        self.cursor.next(head, clock(), self.delay_ms)
    }

    #[cfg(test)]
    pub(super) fn with_files(mix: PathBuf, delay: PathBuf) -> Self {
        Self {
            paths: Some((mix, delay)),
            ..Self::new()
        }
    }
}

fn open(path: &Path) -> Option<File> {
    let mut options = OpenOptions::new();
    options.read(true);
    #[cfg(any(target_os = "android", target_os = "linux"))]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC);
    }
    options.open(path).ok()
}

fn permissions(uid: u32, gid: u32, mode: u32, links: u64, private: bool) -> bool {
    // The delay setting can be readable, but not writable, by others.
    let restricted = if private { 0o7 } else { 0o2 };
    links == 1
        && matches!(uid, 0 | MEDIA)
        && mode & restricted == 0
        && (mode & (restricted << 3) == 0 || matches!(gid, 0 | MEDIA))
}

fn allowed(meta: &Metadata, private: bool) -> bool {
    if !meta.is_file() {
        return false;
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        #[cfg(all(test, target_os = "linux"))]
        if meta.mode() & 0o077 == 0 && meta.uid() == unsafe { libc::geteuid() } {
            // Linux host fixtures are created under the invoking user's UID.
            return meta.nlink() == 1;
        }
        permissions(meta.uid(), meta.gid(), meta.mode(), meta.nlink(), private)
    }
    #[cfg(not(unix))]
    {
        // Only used by host fixtures. Station One always checks fstat above.
        let _ = private;
        true
    }
}

fn pread(file: &File, data: &mut [u8], offset: u64) -> bool {
    #[cfg(unix)]
    let read = std::os::unix::fs::FileExt::read_at(file, data, offset);
    #[cfg(windows)]
    let read = std::os::windows::fs::FileExt::seek_read(file, data, offset);
    read.is_ok_and(|n| n == data.len())
}

fn read_delay(path: &Path) -> Option<i32> {
    let file = open(path)?;
    let meta = file.metadata().ok()?;
    if !allowed(&meta, false) || !(1..=32).contains(&meta.len()) {
        return None;
    }
    let mut bytes = [0; 32];
    let input = &mut bytes[..meta.len() as usize];
    if !pread(&file, input, 0) {
        return None;
    }
    let ms = std::str::from_utf8(input)
        .ok()?
        .trim()
        .parse::<i32>()
        .ok()?;
    Some(ms.clamp(0, MAX_DELAY))
}

fn snapshot(mut read: impl FnMut(&mut [u8], u64) -> bool, data: &mut [u8]) -> Option<(Head, bool)> {
    let mut before = [0; HEADER];
    let mut after = [0; HEADER];
    if !read(&mut before, 0) {
        return None;
    }
    let word = |at: usize| u32::from_le_bytes(before[at..at + 4].try_into().unwrap());
    if word(0) != MAGIC || word(4) != 1 || word(8) != 16_000 || word(12) != 2 {
        return None;
    }
    let head = Head {
        frames: u64::from_le_bytes(before[16..24].try_into().unwrap()),
        ns: u64::from_le_bytes(before[24..32].try_into().unwrap()),
    };
    let active = word(40) == 1;
    // v1 publishes write_frames after samples, last_write_ns and write_calls.
    // Verify the whole header across the read, including the 64-bit counters
    // that may tear on ARM32. Short reads are rejected without retry loops.
    if (active && !read(data, HEADER as u64)) || !read(&mut after, 0) || before != after {
        return None;
    }
    Some((head, active))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_a_single_private_root_or_media_file_can_supply_pcm() {
        assert!(permissions(0, 1013, 0o660, 1, true));
        assert!(permissions(1013, 1000, 0o600, 1, true));
        for (uid, gid, mode, links) in [
            (1000, 1013, 0o600, 1),
            (0, 1000, 0o640, 1),
            (0, 0, 0o644, 1),
            (1013, 1013, 0o666, 1),
            (0, 0, 0o600, 2),
            (0, 0, 0o600, 0),
        ] {
            assert!(!permissions(uid, gid, mode, links, true));
        }
        assert!(permissions(0, 0, 0o644, 1, false));
        assert!(!permissions(0, 0, 0o646, 1, false));
    }

    #[test]
    fn malformed_or_torn_v1_snapshot_is_never_delivered() {
        let mut bytes = vec![0u8; 32832];
        for (offset, value) in [(0, 0x48444d49u32), (4, 1), (8, 16000), (12, 2), (40, 1)] {
            bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
        }
        let mut out = vec![0; BYTES];
        for changed in [0, 4, 8, 12, 16, 20, 24, 28, 40, 44] {
            let mut reads = 0;
            let bad = snapshot(
                |dst, offset| {
                    let i = offset as usize;
                    dst.copy_from_slice(&bytes[i..i + dst.len()]);
                    reads += 1;
                    if changed <= 12 || reads == 3 {
                        dst[changed] ^= 1;
                    }
                    true
                },
                &mut out,
            );
            assert!(bad.is_none(), "accepted invalid header byte {changed}");
        }
    }
}
