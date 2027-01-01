//! The stock Station One library stays on the station. This five-argument
//! Create ABI is specific to the yandexstation preset, not the Max preset.
use super::{N, Processor};
use std::ffi::{CStr, c_char, c_void};
use std::ptr;

type Handle = *mut c_void;
type Error = *mut c_void;
type Free = unsafe extern "C" fn(Handle);
type Message = unsafe extern "C" fn(Error) -> *const c_char;
type Preset = unsafe extern "C" fn(*const c_char, *mut Handle) -> Error;
type Create =
    unsafe extern "C" fn(Handle, *const c_char, usize, *const *const c_char, *mut Handle) -> Error;
type Process = unsafe extern "C" fn(Handle, *const f32, usize, *const f32, usize) -> Error;
type Output = unsafe extern "C" fn(Handle, i32, usize, *mut *const f32, *mut usize) -> Error;
type SetVolume = unsafe extern "C" fn(Handle, i32) -> Error;
type GetDoa = unsafe extern "C" fn(Handle, *mut i32) -> Error;

#[derive(Default)]
struct Extensions {
    volume: Option<SetVolume>,
    doa: Option<GetDoa>,
}

impl Extensions {
    // The lookup must return a function with the indicated ABI or null.
    unsafe fn load(verified: bool, lookup: impl Fn(&CStr) -> Handle) -> Self {
        if !verified {
            return Self::default();
        }
        unsafe {
            Self {
                volume: std::mem::transmute::<Handle, Option<SetVolume>>(lookup(
                    c"YandexVqeC_SetSpeakerVolume",
                )),
                doa: std::mem::transmute::<Handle, Option<GetDoa>>(lookup(c"YandexVqeC_GetDoa")),
            }
        }
    }
}

struct Api {
    message: Message,
    free_error: Free,
    free_config: Free,
    free_engine: Free,
    preset: Preset,
    create: Create,
    process: Process,
    output: Output,
    extra: Extensions,
}

pub(super) struct Engine<L> {
    api: Api,
    config: Handle,
    engine: Handle,
    pub(super) requested: i32,
    pub(super) speaker: i32,
    pub(super) doa: i32,
    retry: u8,
    // Both libraries outlive all handles, including on partial startup.
    _libraries: L,
}

impl<L> Engine<L> {
    // All function pointers in api belong to libraries and implement the
    // Station One ABI. All successful out-pointers live until explicitly freed.
    unsafe fn create(api: Api, libraries: L) -> Result<Self, String> {
        let mut vqe = Self {
            api,
            config: ptr::null_mut(),
            engine: ptr::null_mut(),
            requested: -1,
            speaker: -1,
            doa: -1,
            retry: 0,
            _libraries: libraries,
        };
        let err = unsafe { (vqe.api.preset)(c"yandexstation".as_ptr(), &mut vqe.config) };
        vqe.check(err, !vqe.config.is_null(), "One VQE preset unavailable")?;
        let err = unsafe {
            (vqe.api.create)(
                vqe.config,
                c"/system/vendor/quasar/vqe_models".as_ptr(),
                0,
                ptr::null(),
                &mut vqe.engine,
            )
        };
        vqe.check(err, !vqe.engine.is_null(), "One VQE creation failed")?;
        Ok(vqe)
    }

    fn check(&self, err: Error, valid: bool, stage: &str) -> Result<(), String> {
        if err.is_null() {
            return if valid { Ok(()) } else { Err(stage.to_owned()) };
        }
        // Copy the vendor's borrowed message before releasing its owner.
        let message = unsafe { (self.api.message)(err) };
        let text = if !message.is_null() {
            let msg = unsafe { CStr::from_ptr(message) }.to_string_lossy();
            format!("{stage}: {msg}")
        } else {
            stage.to_owned()
        };
        unsafe { (self.api.free_error)(err) };
        Err(text)
    }

    // These optional calls cannot take down capture. Avoid formatting or
    // logging a vendor message on the real-time path, even on repeated errors.
    fn optional_ok(&self, err: Error) -> bool {
        if err.is_null() {
            return true;
        }
        unsafe { (self.api.free_error)(err) };
        false
    }

    fn update_volume(&mut self) {
        let Some(set) = self.api.extra.volume else {
            return;
        };
        if self.retry > 0 {
            self.retry -= 1;
            return;
        }
        if self.requested != self.speaker && (0..=10).contains(&self.requested) {
            let err = unsafe { set(self.engine, self.requested) };
            if self.optional_ok(err) {
                self.speaker = self.requested;
            } else {
                self.speaker = -1;
                self.retry = 15; // retry the latest value after 16 x 64 ms
            }
        }
    }
}

impl<L> Processor for Engine<L> {
    fn process(&mut self, mic: &[f32], reference: &[f32]) -> Result<&[f32], String> {
        self.doa = -1;
        if mic.len() != N * super::MICS || reference.len() != N * super::REFS {
            return Err("Invalid One VQE period".into());
        }
        self.update_volume();
        let err = unsafe {
            (self.api.process)(
                self.engine,
                mic.as_ptr(),
                mic.len(),
                reference.as_ptr(),
                reference.len(),
            )
        };
        self.check(err, true, "YandexVqeC_Process failed")?;
        // GetDoa mutates the engine. Finish all such calls before borrowing
        // GetOutputChannelData's pointer, and commit only on valid output.
        let mut angle = -1;
        if let Some(get) = self.api.extra.doa {
            let err = unsafe { get(self.engine, &mut angle) };
            if !self.optional_ok(err) || !(0..360).contains(&angle) {
                angle = -1;
            }
        }
        let mut samples = ptr::null();
        let mut count = 0;
        let err = unsafe { (self.api.output)(self.engine, 6, 0, &mut samples, &mut count) };
        self.check(
            err,
            !samples.is_null() && samples.is_aligned() && count == N,
            "YandexVqeC_GetOutputChannelData(6,0) failed",
        )?;
        self.doa = angle;
        // The lifetime of the borrow prevents the next call or unloading the
        // engine until conversion to owned PCM finishes.
        Ok(unsafe { std::slice::from_raw_parts(samples, N) })
    }
}

impl<L> Drop for Engine<L> {
    fn drop(&mut self) {
        unsafe {
            if !self.engine.is_null() {
                (self.api.free_engine)(self.engine);
            }
            if !self.config.is_null() {
                (self.api.free_config)(self.config);
            }
        }
    }
}

#[cfg(target_os = "android")]
mod android {
    use super::*;

    struct Library(Handle);
    impl Library {
        fn open(path: &CStr, flags: i32) -> Result<Self, String> {
            let handle = unsafe { libc::dlopen(path.as_ptr(), libc::RTLD_NOW | flags) };
            if handle.is_null() {
                let reason = unsafe { libc::dlerror() };
                let detail = if reason.is_null() {
                    "unknown".into()
                } else {
                    unsafe { CStr::from_ptr(reason) }.to_string_lossy()
                };
                return Err(format!("One VQE load failed: {detail}"));
            }
            Ok(Self(handle))
        }

        fn symbol(&self, name: &CStr) -> Result<Handle, String> {
            let sym = unsafe { libc::dlsym(self.0, name.as_ptr()) };
            if sym.is_null() {
                return Err(format!("One VQE missing {}", name.to_string_lossy()));
            }
            Ok(sym)
        }
    }

    impl Drop for Library {
        fn drop(&mut self) {
            unsafe { libc::dlclose(self.0) };
        }
    }

    pub(in super::super) struct Libraries {
        // Field order matters. Close the module before its dependency.
        _module: Library,
        _preload: Option<Library>,
    }

    pub(in super::super) fn open() -> Result<Engine<Libraries>, String> {
        // Some builds resolve the dependency directly. The preload is optional.
        let preload = Library::open(
            c"/system/vendor/quasar/libs/libtflite.so",
            libc::RTLD_GLOBAL,
        )
        .ok();
        let module = Library::open(
            c"/system/vendor/quasar/libs/libyandex_evil.so",
            libc::RTLD_LOCAL,
        )?;
        macro_rules! function {
            ($name:literal,$ty:ty) => {{
                let addr = module.symbol($name)?;
                // dlsym supplies a non-null function address, paired with the
                // exact Station One calling convention in this table.
                unsafe { std::mem::transmute::<Handle, $ty>(addr) }
            }};
        }
        let api = Api {
            message: function!(c"YandexVqeC_Error_GetMessage", Message),
            free_error: function!(c"YandexVqeC_Error_Free", Free),
            free_config: function!(c"YandexVqeC_Config_Free", Free),
            free_engine: function!(c"YandexVqeC_Free", Free),
            preset: function!(c"YandexVqeC_Config_CreateFromPreset", Preset),
            create: function!(c"YandexVqeC_Create", Create),
            process: function!(c"YandexVqeC_Process", Process),
            output: function!(c"YandexVqeC_GetOutputChannelData", Output),
            extra: unsafe {
                Extensions::load(super::super::supported_build(), |name| {
                    libc::dlsym(module.0, name.as_ptr())
                })
            },
        };
        unsafe {
            Engine::create(
                api,
                Libraries {
                    _module: module,
                    _preload: preload,
                },
            )
        }
    }
}
#[cfg(target_os = "android")]
pub(super) use android::{Libraries, open};
#[cfg(test)]
mod tests;
