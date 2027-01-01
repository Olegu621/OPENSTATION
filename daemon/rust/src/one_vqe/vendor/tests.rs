//! Exercise the vendor call boundary without the library or any audio devices.
use super::*;
use std::cell::RefCell;

static CONFIG: u8 = 1;
static ENGINE: u8 = 2;
static ERROR: u8 = 3;
static VOICE: [f32; N] = [0.0125; N];

thread_local! {
    static LOG: RefCell<Vec<&'static str>> = RefCell::default();
}
fn record(tag: &'static str) {
    LOG.with_borrow_mut(|v| v.push(tag));
}
fn addr(x: &'static u8) -> Handle {
    ptr::from_ref(x).cast_mut().cast()
}
struct Module;
impl Drop for Module {
    fn drop(&mut self) {
        record("unload");
    }
}
unsafe extern "C" fn message(err: Error) -> *const c_char {
    if err == addr(&ERROR) {
        record("message");
    }
    c"test error".as_ptr()
}
unsafe extern "C" fn free(p: Handle) {
    record(if p == addr(&ENGINE) {
        "free engine"
    } else if p == addr(&CONFIG) {
        "free config"
    } else if p == addr(&ERROR) {
        "free error"
    } else {
        "bad pointer"
    });
}
unsafe extern "C" fn preset(name: *const c_char, out: *mut Handle) -> Error {
    if unsafe { CStr::from_ptr(name) } == c"yandexstation" {
        record("preset");
    }
    unsafe { *out = addr(&CONFIG) };
    ptr::null_mut()
}
unsafe extern "C" fn create(
    config: Handle,
    model: *const c_char,
    count: usize,
    list: *const *const c_char,
    out: *mut Handle,
) -> Error {
    if config == addr(&CONFIG)
        && count == 0
        && list.is_null()
        && unsafe { CStr::from_ptr(model) } == c"/system/vendor/quasar/vqe_models"
    {
        record("create");
    }
    unsafe { *out = addr(&ENGINE) };
    ptr::null_mut()
}
unsafe extern "C" fn process(
    engine: Handle,
    a: *const f32,
    n: usize,
    b: *const f32,
    k: usize,
) -> Error {
    if engine == addr(&ENGINE) && !a.is_null() && n == 7168 && !b.is_null() && k == 5120 {
        record("process");
    }
    ptr::null_mut()
}
unsafe extern "C" fn output(
    engine: Handle,
    kind: i32,
    index: usize,
    data: *mut *const f32,
    n: *mut usize,
) -> Error {
    if engine == addr(&ENGINE) && kind == 6 && index == 0 {
        record("output");
    }
    unsafe {
        *data = VOICE.as_ptr();
        *n = VOICE.len()
    };
    ptr::null_mut()
}
fn api() -> Api {
    LOG.with_borrow_mut(Vec::clear);
    Api {
        message,
        free_error: free,
        free_config: free,
        free_engine: free,
        preset,
        create,
        process,
        output,
        extra: Extensions::default(),
    }
}

unsafe extern "C" fn set_volume(engine: Handle, value: i32) -> Error {
    if engine == addr(&ENGINE) {
        record(match value {
            0 => "mute",
            6 => "volume 6",
            10 => "volume 10",
            _ => "unexpected volume",
        });
    }
    ptr::null_mut()
}

unsafe extern "C" fn doa(engine: Handle, out: *mut i32) -> Error {
    if engine == addr(&ENGINE) {
        record("doa");
    }
    unsafe { *out = 359 };
    ptr::null_mut()
}

fn extensions() -> Extensions {
    unsafe {
        Extensions::load(true, |name| {
            if name == c"YandexVqeC_SetSpeakerVolume" {
                set_volume as *const () as Handle
            } else if name == c"YandexVqeC_GetDoa" {
                doa as *const () as Handle
            } else {
                ptr::null_mut()
            }
        })
    }
}

fn engine(extra: Extensions) -> Engine<Module> {
    unsafe { Engine::create(Api { extra, ..api() }, Module) }.unwrap()
}

fn period(vqe: &mut Engine<Module>) {
    assert_eq!(vqe.process(&[0.; 7168], &[0.; 5120]).unwrap(), VOICE);
}

#[test]
fn unknown_build_avoids_lookup_and_missing_extensions_do_not_break_capture() {
    use super::super::verified_version;
    for version in [
        b"2.369.5.46.4778391386.20261013.52".as_slice(),
        b"2.369.5.46.4778391386.20261013.52\n",
        b"2.369.5.46.4778391386.20261013.52\r\n",
    ] {
        assert!(verified_version(version));
    }
    for version in [
        b"".as_slice(),
        b"3.21",
        b"2.369.5.46.4778391386.20261013.53",
        b"2.369.5.46.4778391386.20261013.52.1",
        b"2.369.5.46.4778391386.20261013.52\r",
        b"2.369.5.46.4778391386.20261013.52\nother",
    ] {
        let known = verified_version(version);
        assert!(!known);
        let extra = unsafe { Extensions::load(known, |_| panic!("unexpected lookup")) };
        assert!(extra.doa.is_none() && extra.volume.is_none());
    }
    for (has_volume, has_doa) in [(false, false), (true, false), (false, true)] {
        let extra = unsafe {
            Extensions::load(true, |name| {
                if has_volume && name == c"YandexVqeC_SetSpeakerVolume" {
                    set_volume as *const () as Handle
                } else if has_doa && name == c"YandexVqeC_GetDoa" {
                    doa as *const () as Handle
                } else {
                    ptr::null_mut()
                }
            })
        };
        let mut vqe = engine(extra);
        vqe.requested = 10;
        period(&mut vqe);
        assert_eq!(vqe.speaker, if has_volume { 10 } else { -1 });
        assert_eq!(vqe.doa, if has_doa { 359 } else { -1 });
    }
}

#[test]
fn volume_only_on_change_and_doa_before_borrowing_samples() {
    let mut vqe = engine(extensions());
    for level in [6, 6, 0, 10] {
        vqe.requested = level;
        period(&mut vqe);
        assert_eq!((vqe.speaker, vqe.doa), (level, 359));
    }
    LOG.with_borrow(|log| {
        assert_eq!(
            &log[..],
            &[
                "preset",
                "create",
                "volume 6",
                "process",
                "doa",
                "output",
                "process",
                "doa",
                "output",
                "mute",
                "process",
                "doa",
                "output",
                "volume 10",
                "process",
                "doa",
                "output",
            ]
        );
    });
}

#[test]
fn optional_errors_are_freed_once_clear_stale_values_and_back_off_without_losing_pcm() {
    unsafe extern "C" fn bad_volume(_: Handle, _: i32) -> Error {
        record("failed set");
        addr(&ERROR)
    }
    unsafe extern "C" fn bad_doa(_: Handle, out: *mut i32) -> Error {
        record("failed doa");
        unsafe { *out = 100 };
        addr(&ERROR)
    }
    let mut vqe = engine(extensions());
    vqe.requested = 6;
    period(&mut vqe);
    assert_eq!((vqe.speaker, vqe.doa), (6, 359));
    vqe.api.extra.volume = Some(bad_volume);
    vqe.api.extra.doa = Some(bad_doa);
    vqe.requested = 10;
    LOG.with_borrow_mut(Vec::clear);
    period(&mut vqe);
    assert_eq!((vqe.speaker, vqe.doa), (-1, -1));
    LOG.with_borrow(|log| {
        assert_eq!(
            &log[..],
            &[
                "failed set",
                "free error",
                "process",
                "failed doa",
                "free error",
                "output"
            ]
        );
    });
    vqe.api.extra = extensions();
    vqe.requested = 0;
    for _ in 0..15 {
        period(&mut vqe);
        assert_eq!((vqe.speaker, vqe.doa), (-1, 359));
    }
    period(&mut vqe);
    assert_eq!((vqe.speaker, vqe.doa), (0, 359));
    LOG.with_borrow(|log| assert_eq!(log.iter().filter(|&&e| e == "mute").count(), 1));
}

#[test]
fn out_of_range_or_unwritten_angles_clear_last_heading() {
    unsafe extern "C" fn angle<const VALUE: i32>(_: Handle, out: *mut i32) -> Error {
        unsafe { *out = VALUE };
        ptr::null_mut()
    }
    unsafe extern "C" fn missing(_: Handle, _: *mut i32) -> Error {
        ptr::null_mut()
    }
    let mut vqe = engine(extensions());
    for invalid in [
        angle::<360> as GetDoa,
        angle::<-2>,
        angle::<{ i32::MAX }>,
        missing,
    ] {
        vqe.api.extra.doa = Some(angle::<0>);
        period(&mut vqe);
        assert_eq!(vqe.doa, 0);
        vqe.api.extra.doa = Some(invalid);
        period(&mut vqe);
        assert_eq!(vqe.doa, -1);
    }
}

#[test]
fn required_failure_does_not_publish_a_heading_or_access_an_invalid_output() {
    unsafe extern "C" fn fail_process(
        _: Handle,
        _: *const f32,
        _: usize,
        _: *const f32,
        _: usize,
    ) -> Error {
        record("failed process");
        addr(&ERROR)
    }
    unsafe extern "C" fn fail_output(
        _: Handle,
        _: i32,
        _: usize,
        _: *mut *const f32,
        _: *mut usize,
    ) -> Error {
        record("failed output");
        addr(&ERROR)
    }
    let mut vqe = engine(extensions());
    period(&mut vqe);
    assert_eq!(vqe.doa, 359);
    LOG.with_borrow_mut(Vec::clear);
    vqe.api.process = fail_process;
    assert!(vqe.process(&[0.; 7168], &[0.; 5120]).is_err());
    assert_eq!(vqe.doa, -1);
    vqe.api.process = process;
    vqe.api.output = fail_output;
    assert!(vqe.process(&[0.; 7168], &[0.; 5120]).is_err());
    assert_eq!(vqe.doa, -1);
    drop(vqe);
    LOG.with_borrow(|log| {
        assert_eq!(
            &log[..],
            &[
                "failed process",
                "message",
                "free error",
                "process",
                "doa",
                "failed output",
                "message",
                "free error",
                "free engine",
                "free config",
                "unload",
            ]
        )
    });
}

#[test]
fn uses_station_one_abi_and_closes_handles_before_the_libraries() {
    let mut engine = unsafe { Engine::create(api(), Module) }.unwrap();
    assert!(engine.process(&[], &[]).is_err());
    let samples = engine.process(&[0.; 7168], &[0.; 5120]).unwrap();
    assert_eq!(samples, VOICE);
    drop(engine);
    LOG.with_borrow(|log| {
        assert_eq!(
            &log[..],
            &[
                "preset",
                "create",
                "process",
                "output",
                "free engine",
                "free config",
                "unload"
            ]
        )
    });
}

#[test]
fn startup_error_is_copied_and_freed_before_cleanup() {
    unsafe extern "C" fn fail(
        _: Handle,
        _: *const c_char,
        _: usize,
        _: *const *const c_char,
        _: *mut Handle,
    ) -> Error {
        addr(&ERROR)
    }
    let api = Api {
        create: fail,
        ..api()
    };
    let failure = unsafe { Engine::create(api, Module) }
        .err()
        .expect("failed initialization");
    assert!(failure.contains("test error"));
    LOG.with_borrow(|log| {
        assert_eq!(
            &log[..],
            &["preset", "message", "free error", "free config", "unload"]
        )
    });
}

#[test]
fn bad_output_pointer_never_reaches_pcm_conversion() {
    unsafe extern "C" fn invalid(
        _: Handle,
        _: i32,
        _: usize,
        _: *mut *const f32,
        n: *mut usize,
    ) -> Error {
        unsafe { *n = N };
        ptr::null_mut()
    }
    let mut engine = unsafe {
        Engine::create(
            Api {
                output: invalid,
                ..api()
            },
            Module,
        )
    }
    .unwrap();
    assert!(engine.process(&[0.; 7168], &[0.; 5120]).is_err());
    drop(engine);
    LOG.with_borrow(|log| {
        assert_eq!(
            &log[..],
            &[
                "preset",
                "create",
                "process",
                "free engine",
                "free config",
                "unload"
            ]
        )
    });
}
