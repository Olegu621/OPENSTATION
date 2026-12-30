use super::*;

const TAG: &[u8] = b"homeassistant/climate/openstation_zb_a/config";
const NEW: &[u8] = b"homeassistant/binary_sensor/openstation_zb_a/config";
const DELETE: &[(&[u8], &[u8])] = &[(TAG, b"")];

#[test]
fn reconnect_republishes_even_empty_payload_then_retries_failed_deletion() {
    let mut cache = Retained::default();
    for (reconnect, success, expected) in [
        (false, true, 1),
        (false, true, 0),
        (true, true, 1),
        (true, false, 1),
        (false, false, 1),
        (false, true, 1),
        (false, true, 0),
    ] {
        let mut writes = 0;
        cache.sync(
            b"host",
            1883,
            reconnect,
            DELETE.iter().copied(),
            |key, data| {
                assert_eq!(key, TAG);
                assert!(data.is_empty());
                writes += 1;
                success
            },
        );
        assert_eq!(writes, expected);
    }
}

#[test]
fn retire_before_rename_and_retry_only_the_failed_delete() {
    let mut cache = Retained::default();
    let v = b"payload".as_slice();
    cache.sync(b"host", 1883, false, [(TAG, v)].into_iter(), |_, _| true);
    for expected in [vec![TAG, NEW], vec![TAG], vec![]] {
        let mut calls = Vec::new();
        cache.sync(
            b"host",
            1883,
            false,
            [(NEW, v)].into_iter(),
            |key, value| {
                calls.push(key.to_vec());
                assert_eq!(value.is_empty(), key == TAG);
                key == NEW || expected.len() == 1
            },
        );
        assert_eq!(calls, expected);
    }
}

#[test]
fn failed_clears_and_failed_replacements_invalidate_the_previous_ack() {
    let mut cache = Retained::default();
    let v = b"v1".as_slice();
    let mut writes = Vec::new();
    for (payload, success) in [
        (Some(v), true),
        (Some(b"v2"), false),
        (Some(v), true),
        (None, false),
        (Some(v), true),
        (Some(v), true),
    ] {
        cache.sync(
            b"host",
            1883,
            false,
            payload.map(|value| (TAG, value)).into_iter(),
            |_, data| {
                writes.push(data.to_vec());
                success
            },
        );
    }
    assert_eq!(writes, [v, b"v2", v, b"", v]);
}

#[test]
fn new_broker_never_receives_stale_deletions() {
    let mut cache = Retained::default();
    let value = b"hello".as_slice();
    for (host, port, tag) in [
        (b"host", 1883, TAG),
        (b"host", 1884, NEW),
        (b"home", 1884, TAG),
        (b"home", 1883, TAG),
    ] {
        let mut sent = 0;
        cache.sync(host, port, false, [(tag, value)].into_iter(), |k, v| {
            assert_eq!((k, v), (tag, value));
            sent += 1;
            true
        });
        assert_eq!(sent, 1);
    }
}

#[test]
fn invalid_native_snapshot_does_not_clear_discovery() {
    unsafe extern "C" fn count(
        ctx: *mut c_void,
        _: *const u8,
        _: usize,
        _: *const u8,
        _: usize,
    ) -> bool {
        unsafe { *ctx.cast::<usize>() += 1 };
        true
    }
    let mut writes = 0_usize;
    let ctx = std::ptr::from_mut(&mut writes).cast();
    let mut row = Row {
        key: TAG.as_ptr(),
        key_len: TAG.len(),
        value: b"state".as_ptr(),
        value_len: 5,
    };
    let cache = os_zb_retained_new();
    let sync = |rows, len| unsafe {
        os_zb_retained_sync(
            cache,
            b"one".as_ptr(),
            3,
            1883,
            false,
            rows,
            len,
            ctx,
            count,
        )
    };
    sync(&row, 1);
    row.key_len = 0;
    sync(&row, 1);
    sync(std::ptr::null(), 1);
    sync(&row, usize::MAX);
    assert_eq!(writes, 1);
    sync(std::ptr::null(), 0);
    assert_eq!(writes, 2);
    unsafe { os_zb_retained_free(cache) };
}
