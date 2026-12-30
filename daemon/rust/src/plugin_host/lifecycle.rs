//! Serialize package operations within one PluginManager. State exists only
//! while an operation is in flight. Unknown ids, imports and uninstall/reinstall
//! cycles never accumulate registry entries. The global mutex protects the
//! short handoff, never a plug-in call, a network operation or a hook.
use std::collections::{BTreeMap, VecDeque, btree_map::Entry};
use std::ffi::c_void;
use std::sync::{Arc, Condvar, Mutex};
use std::thread::{self, ThreadId};

// Same bound as PluginManager::is_valid_plugin_id. All out-of-range keys
// share an invalid slot; a caller cannot allocate based on a posted length.
const LIMIT: usize = 48;

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
struct Key {
    manager: usize,
    len: u8,
    bytes: [u8; LIMIT],
}
impl Key {
    fn new(manager: usize, name: &[u8]) -> Self {
        let mut key = Self {
            manager,
            len: 0,
            bytes: [0; LIMIT],
        };
        if name.len() <= LIMIT {
            key.len = name.len() as u8;
            key.bytes[..name.len()].copy_from_slice(name);
        }
        key
    }
}
struct Waiting {
    id: ThreadId,
    ready: Arc<Condvar>,
}
struct Held {
    owner: ThreadId,
    depth: usize,
    queue: VecDeque<Waiting>,
}
struct Registry(Mutex<BTreeMap<Key, Held>>);
impl Registry {
    const fn new() -> Self {
        Self(Mutex::new(BTreeMap::new()))
    }
    fn enter(&self, key: Key) {
        let me = thread::current().id();
        let mut slots = self.0.lock().unwrap_or_else(|e| e.into_inner());
        let slot = slots.entry(key).or_insert_with(|| Held {
            owner: me,
            depth: 0,
            queue: VecDeque::new(),
        });
        if slot.owner == me {
            // A callback can synchronously re-enter the same package.
            slot.depth += 1;
            return;
        }
        let ready = Arc::new(Condvar::new());
        slot.queue.push_back(Waiting {
            id: me,
            ready: Arc::clone(&ready),
        });
        // Ownership is transferred before signaling. A new caller cannot
        // overtake a pending action or enter a second lock for the same id.
        let _owned = ready
            .wait_while(slots, |table| {
                table.get(&key).is_some_and(|s| s.owner != me)
            })
            .unwrap_or_else(|e| e.into_inner());
    }
    fn leave(&self, key: Key) -> bool {
        let mut slots = self.0.lock().unwrap_or_else(|e| e.into_inner());
        let Entry::Occupied(mut entry) = slots.entry(key) else {
            return false;
        };
        let slot = entry.get_mut();
        if slot.owner != thread::current().id() {
            return false;
        }
        if slot.depth > 1 {
            slot.depth -= 1;
        } else if let Some(next) = slot.queue.pop_front() {
            slot.owner = next.id;
            next.ready.notify_one();
        } else {
            entry.remove();
        }
        true
    }
}

static ACTIVE: Registry = Registry::new();

/// # Safety
/// The manager serves only as an opaque identity and outlives all calls.
/// For lengths 1..=48 the caller lends name bytes until this call returns.
/// Pair each acquisition with a release on the same thread.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_host_lifecycle(
    manager: *const c_void,
    name: *const u8,
    len: usize,
    acquire: bool,
) -> bool {
    let name = if name.is_null() || !(1..=LIMIT).contains(&len) {
        &[]
    } else {
        // SAFETY: immutable bytes from std::string, bounded before slicing.
        unsafe { std::slice::from_raw_parts(name, len) }
    };
    let key = Key::new(manager as usize, name);
    if acquire {
        ACTIVE.enter(key);
        true
    } else {
        ACTIVE.leave(key)
    }
}

#[cfg(test)]
mod tests;
