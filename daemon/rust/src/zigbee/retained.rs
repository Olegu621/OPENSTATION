//! MQTT discovery is a snapshot. An empty payload is a real instruction to
//! remove a retained entity, so only a successful publish can acknowledge it.
use std::collections::BTreeMap;
use std::ffi::c_void;

#[derive(Default)]
struct Delivery {
    ack: Option<Box<[u8]>>,
    present: bool,
}

#[derive(Default)]
pub struct Retained {
    host: Vec<u8>,
    port: i32,
    sent: BTreeMap<Box<[u8]>, Delivery>,
}

impl Retained {
    fn sync<'a>(
        &mut self,
        host: &[u8],
        port: i32,
        reconnect: bool,
        rows: impl Iterator<Item = (&'a [u8], &'a [u8])> + Clone,
        mut publish: impl FnMut(&[u8], &[u8]) -> bool,
    ) {
        // Never send deletions from the previous broker to its replacement.
        if self.host != host || self.port != port {
            self.sent.clear();
            self.host.clear();
            self.host.extend_from_slice(host);
            self.port = port;
        }

        // Remove retired discovery topics before registering replacements.
        // On a failed delete the entry remains dirty even if it is re-added.
        for (key, _) in rows.clone() {
            if let Some(item) = self.sent.get_mut(key) {
                item.present = true;
            }
        }
        self.sent.retain(|key, item| {
            if reconnect {
                item.ack = None;
            }
            if std::mem::take(&mut item.present) {
                return true;
            }
            if item.ack.as_deref() == Some(&[]) {
                return false;
            }
            item.ack = None;
            !publish(key, &[])
        });

        for (key, value) in rows {
            if let Some(item) = self.sent.get_mut(key) {
                if item.ack.as_deref() != Some(value) {
                    item.ack = publish(key, value).then(|| value.into());
                }
            } else if publish(key, value) {
                self.sent.insert(
                    key.into(),
                    Delivery {
                        ack: Some(value.into()),
                        present: false,
                    },
                );
            }
        }
    }
}

#[repr(C)]
pub struct Row {
    key: *const u8,
    key_len: usize,
    value: *const u8,
    value_len: usize,
}

type Publish = unsafe extern "C" fn(*mut c_void, *const u8, usize, *const u8, usize) -> bool;

#[unsafe(no_mangle)]
pub extern "C" fn os_zb_retained_new() -> *mut Retained {
    Box::into_raw(Box::new(Retained::default()))
}

/// # Safety
/// The caller owns a live cache created by os_zb_retained_new and releases it once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_zb_retained_free(cache: *mut Retained) {
    if !cache.is_null() {
        // SAFETY: sole owner, no outstanding calls.
        drop(unsafe { Box::from_raw(cache) });
    }
}

/// # Safety
/// The caller exclusively owns the cache. Strings and the row array are
/// readable, immutable and alive through this synchronous call. The callback
/// must neither retain its inputs nor reenter this cache.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_zb_retained_sync(
    cache: *mut Retained,
    host: *const u8,
    len: usize,
    port: i32,
    reconnect: bool,
    rows: *const Row,
    count: usize,
    ctx: *mut c_void,
    publish: Publish,
) {
    if cache.is_null()
        || host.is_null()
        || len > isize::MAX as usize
        || count > isize::MAX as usize / size_of::<Row>()
        || (count != 0 && rows.is_null())
    {
        return;
    }
    let entries = if count == 0 {
        &[][..]
    } else {
        // SAFETY: the C++ adapter owns the array until we return.
        unsafe { std::slice::from_raw_parts(rows, count) }
    };
    // A broken snapshot must not be interpreted as removal of every device.
    if entries.iter().any(|r| {
        r.key.is_null()
            || r.key_len == 0
            || r.key_len > 65535
            || r.value_len > isize::MAX as usize
            || (r.value_len != 0 && r.value.is_null())
    }) {
        return;
    }
    // SAFETY: all spans are bounded above. Rust keeps owned copies of
    // successful publications only, with no reference to native buffers.
    let cache = unsafe { &mut *cache };
    let host = unsafe { std::slice::from_raw_parts(host, len) };
    let desired = entries.iter().map(|r| unsafe {
        let key = std::slice::from_raw_parts(r.key, r.key_len);
        let value = if r.value_len == 0 {
            &[][..]
        } else {
            std::slice::from_raw_parts(r.value, r.value_len)
        };
        (key, value)
    });
    cache.sync(host, port, reconnect, desired, |key, value| {
        // SAFETY: the callback borrows these slices synchronously.
        unsafe { publish(ctx, key.as_ptr(), key.len(), value.as_ptr(), value.len()) }
    });
}

#[cfg(test)]
mod tests;
