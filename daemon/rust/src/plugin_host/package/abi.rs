use super::{
    schema::{self, Origin},
    *,
};
use std::ffi::c_void;

// Only borrowed for the synchronous call. The length bound is checked before
// constructing a slice. Embedded NUL is data, never a shorter C string.
unsafe fn text<'a>(input: *const u8, len: usize, limit: usize) -> Option<&'a str> {
    if input.is_null() || len > limit {
        return None;
    }
    std::str::from_utf8(unsafe { std::slice::from_raw_parts(input, len) }).ok()
}

#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn os_package_field(field: u32, input: *const u8, len: usize) -> bool {
    let Some(value) = (unsafe { text(input, len, PATH_LIMIT) }) else {
        return false;
    };
    match field {
        0 => id(value),
        1 => relative(value),
        2 => tool(value),
        3 => removed(value),
        4 => known_permission(value),
        5 => external_permission(value),
        6 => digest(value),
        7 => path(value),
        _ => false,
    }
}

// A null path denotes an error. File entries arrive as borrowed, sorted
// (path, lowercase digest) pairs, only after complete validation.
type Write = unsafe extern "C" fn(*mut c_void, *const u8, usize, *const u8, usize);

fn check(source: &str, origin: Origin<'_>, mut emit: impl FnMut(&str, &str)) -> Result<(), String> {
    let manifest: Value =
        serde_json::from_str(source).map_err(|_| "Invalid plugin manifest JSON")?;
    let files = schema::validate(&manifest, origin)?;
    if matches!(origin, Origin::Install) {
        for (path, hash) in files {
            emit(path, &hash.to_ascii_lowercase());
        }
    }
    Ok(())
}

#[unsafe(no_mangle)]
pub(super) unsafe extern "C" fn os_package_check(
    input: *const u8,
    len: usize,
    install: bool,
    stored_id: *const u8,
    id_len: usize,
    ctx: *mut c_void,
    writer: Option<Write>,
) -> bool {
    let Some(write) = writer else {
        return false;
    };
    let checked = (|| {
        let origin = if !stored_id.is_null() {
            if install {
                return Err("Invalid plugin operation".into());
            }
            let key =
                unsafe { text(stored_id, id_len, 48) }.ok_or("Invalid installed plugin id")?;
            Origin::Installed(key)
        } else if install {
            Origin::Install
        } else {
            Origin::Catalog
        };
        if install && len > MANIFEST_LIMIT {
            return Err("Plugin manifest exceeds 256 KiB".into());
        }
        // Keep the existing size bound for on-disk manifests read at boot.
        let source =
            unsafe { text(input, len, 1024 * 1024) }.ok_or("Invalid plugin manifest JSON")?;
        check(source, origin, |path, hash| unsafe {
            write(ctx, path.as_ptr(), path.len(), hash.as_ptr(), hash.len());
        })
    })();
    if let Err(message) = checked {
        unsafe {
            write(ctx, std::ptr::null(), 0, message.as_ptr(), message.len());
        }
        return false;
    }
    true
}
