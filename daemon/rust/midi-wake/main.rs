//! OpenStation Midi VQE + spotter. Only the stock vendor library runs in this child.
//! stdin receives 8-channel S16LE at 96 kHz. stdout is a line-oriented control channel.
#[cfg(unix)]
mod abi;
#[cfg(any(test, unix))]
mod wake;

#[cfg(not(unix))]
fn main() {
    eprintln!(
        "midi_alice_wake is a Linux Yandex VQE+spotter helper (build for armv7/aarch64 Linux)."
    );
}

#[cfg(unix)]
fn main() {
    std::process::exit(unix_impl::run());
}

#[cfg(unix)]
mod unix_impl {
    use crate::abi::{Abi, LIB_DIRS};
    use crate::wake::{
        DcBlockF64, VqeOutSpec, f32_to_i16, is_valid_spotter_dir, parse_spotter_json_model,
        resolve_spotter_json_path, rms16_f32, select_spotter_layouts,
    };
    use std::ffi::{CStr, CString, c_char, c_int, c_short, c_uint, c_void};
    use std::fs;
    use std::io::{self, Read, Write};
    use std::path::{Path, PathBuf};
    use std::ptr;
    use std::time::Instant;

    const RTLD_LAZY: c_int = 1;
    const RTLD_NOW: c_int = 2;
    const RTLD_LOCAL: c_int = 0;
    const RTLD_GLOBAL: c_int = 0x100;
    const SIGPIPE: c_int = 13;
    const PRIO_PROCESS: c_int = 0;

    const SKIP_CHUNKS: u64 = 16; // ~512 ms initial PDM capture transient
    const MAX_OUT_SAMPLES: usize = 2048;

    #[link(name = "dl")]
    unsafe extern "C" {
        fn dlopen(filename: *const c_char, flag: c_int) -> *mut c_void;
        fn dlsym(handle: *mut c_void, symbol: *const c_char) -> *mut c_void;
        fn dlerror() -> *const c_char;
        fn signal(signum: c_int, handler: usize) -> usize;
        fn setpriority(which: c_int, who: c_uint, prio: c_int) -> c_int;
    }

    type VqeError = c_void;
    type VqeConfig = c_void;
    type VqeHandle = c_void;
    type SpotterError = c_void;
    type SpotterConf = c_void;
    type SpotterMultiConf = c_void;
    type SpotterHandle = c_void;

    type FnVqeErrMsg = unsafe extern "C" fn(*const VqeError) -> *const c_char;
    type FnVqeErrFree = unsafe extern "C" fn(*mut VqeError);
    type FnCfgFromPreset =
        unsafe extern "C" fn(*const c_char, *mut *mut VqeConfig) -> *mut VqeError;
    type FnCfgInt = unsafe extern "C" fn(*const VqeConfig) -> c_int;
    type FnCfgFree = unsafe extern "C" fn(*mut VqeConfig);
    type FnVqeCreate = unsafe extern "C" fn(
        *const VqeConfig,
        *const c_char,
        usize,
        *const c_void,
        *mut *mut VqeHandle,
    ) -> *mut VqeError;
    type FnVqeFree = unsafe extern "C" fn(*mut VqeHandle);
    type FnVqeProcess =
        unsafe extern "C" fn(*mut VqeHandle, *const f32, usize, *const f32, usize) -> *mut VqeError;
    type FnVqeOutData = unsafe extern "C" fn(
        *mut VqeHandle,
        c_int,
        c_int,
        *mut *const f32,
        *mut usize,
    ) -> *mut VqeError;

    type FnSpMsg = unsafe extern "C" fn(*const SpotterError) -> *const c_char;
    type FnSpErrFree = unsafe extern "C" fn(*mut SpotterError);
    type FnSpConfRead =
        unsafe extern "C" fn(*const c_char, *mut *mut SpotterError) -> *mut SpotterConf;
    type FnMcCreate =
        unsafe extern "C" fn(*const c_char, c_int, *mut *mut SpotterError) -> *mut SpotterMultiConf;
    type FnMcAttach = unsafe extern "C" fn(
        *mut SpotterMultiConf,
        *mut SpotterConf,
        *mut *mut SpotterError,
    ) -> c_int;
    type FnSpCreate = unsafe extern "C" fn(
        *mut SpotterMultiConf,
        c_uint,
        c_int,
        *const c_int,
        c_int,
        c_int,
        *mut *mut SpotterError,
    ) -> *mut SpotterHandle;
    type FnSpSubmit = unsafe extern "C" fn(
        *mut SpotterHandle,
        *const c_short,
        c_int,
        *mut *mut SpotterError,
    ) -> c_int;
    type FnSpNextEvent = unsafe extern "C" fn(*mut SpotterHandle, *mut *mut SpotterError) -> c_int;
    type FnEvName = unsafe extern "C" fn(c_int) -> *const c_char;

    struct EvilApi {
        vqe_err_msg: Option<FnVqeErrMsg>,
        vqe_err_free: Option<FnVqeErrFree>,
        cfg_from_preset: FnCfgFromPreset,
        cfg_chunk: FnCfgInt,
        cfg_in_rate: FnCfgInt,
        cfg_out_rate: FnCfgInt,
        cfg_mics: FnCfgInt,
        cfg_spk: FnCfgInt,
        _cfg_free: Option<FnCfgFree>,
        vqe_create: FnVqeCreate,
        _vqe_free: Option<FnVqeFree>,
        vqe_process: FnVqeProcess,
        vqe_out_data: FnVqeOutData,
        sp_msg: Option<FnSpMsg>,
        sp_err_free: Option<FnSpErrFree>,
        sp_conf_read: FnSpConfRead,
        mc_create: FnMcCreate,
        mc_attach: FnMcAttach,
        sp_create: FnSpCreate,
        sp_submit: FnSpSubmit,
        sp_next_event: FnSpNextEvent,
        ev_name: Option<FnEvName>,
    }

    fn cstr_lossy(p: *const c_char) -> String {
        if p.is_null() {
            return String::new();
        }
        unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()
    }

    fn say_out_err(msg: &str) {
        let clean: String = msg
            .chars()
            .map(|c| if c == '\r' || c == '\n' { ' ' } else { c })
            .collect();
        eprintln!("[midi_alice_wake] ERROR: {clean}");
        let _ = writeln!(io::stdout(), "ERR {clean}");
        let _ = io::stdout().flush();
    }

    impl EvilApi {
        fn find_evil_so_in_dir(dir: &Path) -> Option<PathBuf> {
            native_abi().library(dir)
        }

        fn preload_companions(libs_dir: &Path, global: bool) {
            // Match Cheshire (lib_cgo.go) & stock midi_alice_wake.c: only preload companion
            // libs from the SAME directory as libyandex_evil.so so we never pull a wrong-ABI
            // or NPU-driver library from /usr/lib into the global symbol table.
            const PRELOADS: &[&str] = &[
                "libtflite.so",
                "libtensorflowlite_c.so",
                "libnnsdk.so",
                "libopenblas.so",
                "libblas.so",
            ];
            let mode = if global {
                RTLD_NOW | RTLD_GLOBAL
            } else {
                RTLD_NOW | RTLD_LOCAL
            };
            for &lib in PRELOADS {
                let cand = libs_dir.join(lib);
                if Abi::from_elf(&cand) == Some(native_abi())
                    && let Ok(cs) = CString::new(cand.to_string_lossy().as_bytes())
                {
                    let h = unsafe { dlopen(cs.as_ptr(), mode) };
                    if h.is_null() {
                        eprintln!(
                            "[midi_alice_wake] preload {} (global={}) note: {}",
                            cand.display(),
                            global as u8,
                            cstr_lossy(unsafe { dlerror() })
                        );
                    }
                }
            }
        }

        fn load(libs_dir: &Path) -> Result<Self, String> {
            let evil_path = Self::find_evil_so_in_dir(libs_dir)
                .unwrap_or_else(|| libs_dir.join("libyandex_evil.so"));

            // Step 1: Cheshire-style local preload of libtflite.so etc. from libs_dir.
            Self::preload_companions(libs_dir, false);

            let try_open = |p: &str, flags: c_int| -> Result<*mut c_void, String> {
                let cs =
                    CString::new(p).map_err(|_| "invalid libyandex_evil.so path".to_string())?;
                let h = unsafe { dlopen(cs.as_ptr(), flags) };
                if h.is_null() {
                    Err(cstr_lossy(unsafe { dlerror() }))
                } else {
                    Ok(h)
                }
            };

            let evil_str = evil_path.to_string_lossy().into_owned();
            let h = match try_open(&evil_str, RTLD_NOW | RTLD_LOCAL) {
                Ok(h) => h,
                Err(err_local) => {
                    eprintln!(
                        "[midi_alice_wake] dlopen(RTLD_NOW|LOCAL, {evil_str}) failed: {err_local}; retrying with RTLD_GLOBAL companion preloads"
                    );
                    Self::preload_companions(libs_dir, true);
                    match try_open(&evil_str, RTLD_NOW | RTLD_LOCAL)
                        .or_else(|_| try_open(&evil_str, RTLD_LAZY | RTLD_LOCAL))
                        .or_else(|_| try_open("libyandex_evil.so", RTLD_LAZY | RTLD_LOCAL))
                    {
                        Ok(h) => h,
                        Err(err_final) => {
                            if !evil_path.is_file() {
                                return Err(format!(
                                    "libyandex_evil.so не найдена ({evil_str}; {err_final})"
                                ));
                            }
                            return Err(format!("dlopen {evil_str} failed ({err_final})"));
                        }
                    }
                }
            };

            macro_rules! req {
                ($name:expr, $ty:ty) => {{
                    let cn = CString::new($name).unwrap();
                    let p = unsafe { dlsym(h, cn.as_ptr()) };
                    if p.is_null() {
                        return Err(format!("missing symbol {}", $name));
                    }
                    unsafe { std::mem::transmute::<*mut c_void, $ty>(p) }
                }};
            }
            macro_rules! opt {
                ($name:expr, $ty:ty) => {{
                    let cn = CString::new($name).unwrap();
                    let p = unsafe { dlsym(h, cn.as_ptr()) };
                    if p.is_null() {
                        None
                    } else {
                        Some(unsafe { std::mem::transmute::<*mut c_void, $ty>(p) })
                    }
                }};
            }

            Ok(Self {
                vqe_err_msg: opt!("YandexVqeC_Error_GetMessage", FnVqeErrMsg),
                vqe_err_free: opt!("YandexVqeC_Error_Free", FnVqeErrFree),
                cfg_from_preset: req!("YandexVqeC_Config_CreateFromPreset", FnCfgFromPreset),
                cfg_chunk: req!("YandexVqeC_Config_GetInputChunkSize", FnCfgInt),
                cfg_in_rate: req!("YandexVqeC_Config_GetInputSamplingRate", FnCfgInt),
                cfg_out_rate: req!("YandexVqeC_Config_GetOutputSamplingRate", FnCfgInt),
                cfg_mics: req!("YandexVqeC_Config_GetMicsCount", FnCfgInt),
                cfg_spk: req!("YandexVqeC_Config_GetSpeakersCount", FnCfgInt),
                _cfg_free: opt!("YandexVqeC_Config_Free", FnCfgFree),
                vqe_create: req!("YandexVqeC_Create", FnVqeCreate),
                _vqe_free: opt!("YandexVqeC_Free", FnVqeFree),
                vqe_process: req!("YandexVqeC_Process", FnVqeProcess),
                vqe_out_data: req!("YandexVqeC_GetOutputChannelData", FnVqeOutData),
                // Optional on some builds so we never abort over an error-formatter symbol.
                sp_msg: opt!("spotter_error_get_message", FnSpMsg),
                sp_err_free: opt!("spotter_error_free", FnSpErrFree),
                sp_conf_read: req!("spotter_conf_read", FnSpConfRead),
                mc_create: req!("spotter_multi_conf_create", FnMcCreate),
                mc_attach: req!("spotter_multi_conf_attach_spotter_conf", FnMcAttach),
                sp_create: req!("spotter_create_from_multi_conf", FnSpCreate),
                sp_submit: req!("spotter_submit_raw_data", FnSpSubmit),
                sp_next_event: req!("spotter_get_next_event", FnSpNextEvent),
                ev_name: opt!("event_id_to_str", FnEvName),
            })
        }

        fn vqe_err_text(&self, err: *mut VqeError) -> String {
            if err.is_null() {
                return String::new();
            }
            if let Some(f) = self.vqe_err_msg {
                let s = cstr_lossy(unsafe { f(err) });
                if !s.is_empty() {
                    return s;
                }
            }
            "unknown VQE error".to_string()
        }

        fn sp_err_text(&self, err: *mut SpotterError) -> String {
            if err.is_null() {
                return String::new();
            }
            if let Some(f) = self.sp_msg {
                let s = cstr_lossy(unsafe { f(err) });
                if !s.is_empty() {
                    return s;
                }
            }
            "unknown spotter error".to_string()
        }
    }

    fn native_abi() -> Abi {
        if cfg!(target_pointer_width = "64") {
            Abi::Aarch64
        } else {
            Abi::ArmHf
        }
    }

    fn pick_libs_dir() -> PathBuf {
        std::env::var_os("OPENSTATION_YEVIL_DIR")
            .map(PathBuf::from)
            .into_iter()
            .chain(LIB_DIRS.iter().map(PathBuf::from))
            .find(|dir| dir.is_absolute() && native_abi().library(dir).is_some())
            .unwrap_or_else(|| PathBuf::from(LIB_DIRS[0]))
    }

    fn pick_vqe_models_dir() -> PathBuf {
        if let Ok(env) = std::env::var("OPENSTATION_VQE_MODELS") {
            let p = PathBuf::from(&env);
            if p.is_dir() {
                return p;
            }
        }
        for cand in [
            "/system/vendor/quasar/vqe_models",
            "/data/quasar/vqe_models",
            "/system/vendor/quasar/models/vqe",
        ] {
            let p = PathBuf::from(cand);
            if p.is_dir() {
                return p;
            }
        }
        PathBuf::from("/system/vendor/quasar/vqe_models")
    }

    /// Resolves the valid spotter model directory for `phrase` ("alisa" or "yandex"),
    /// inspecting Cheshire-style `spotter.json` manifests + stock activation directories and
    /// verifying each candidate contains real model files (`is_valid_spotter_dir`).
    fn resolve_model_dir(phrase: &str) -> Option<(PathBuf, String)> {
        if let Ok(env) = std::env::var("OPENSTATION_ALISA_MODEL") {
            let p = PathBuf::from(&env);
            if is_valid_spotter_dir(&p) {
                return Some((p, phrase.to_string()));
            }
        }

        let phrases_order: [&str; 2] = if phrase == "yandex" {
            ["yandex", "alisa"]
        } else {
            ["alisa", "yandex"]
        };

        // Use the firmware model name when spotter.json supplies it.
        const JSON_PATHS: &[&str] = &[
            "/system/vendor/quasar/spotter_models/spotter.json",
            "/system/vendor/quasar/spotter_models/activation/spotter.json",
            "/data/quasar/data/spotter.json",
            "/data/quasar/data/spotter_model/spotter.json",
            "/data/quasar/data/spotter_model/activation/spotter.json",
            "/system/vendor/quasar/spotter.json",
        ];
        for &target_phrase in &phrases_order {
            for &jp in JSON_PATHS {
                let path = Path::new(jp);
                if let Ok(txt) = fs::read_to_string(path)
                    && let Some(raw_model) = parse_spotter_json_model(&txt, target_phrase)
                {
                    let base = path.parent().unwrap_or_else(|| Path::new("/"));
                    if let Some(resolved) = resolve_spotter_json_path(base, &raw_model) {
                        return Some((resolved, target_phrase.to_string()));
                    }
                }
            }
        }

        // 2. Check standard stock activation directories + scan subdirectories for named models
        //    (e.g. Station 2's `ru-RU-minispeakers-alisa-...`).
        for &target_phrase in &phrases_order {
            let direct = [
                format!("/system/vendor/quasar/spotter_models/activation/{target_phrase}"),
                format!("/data/quasar/data/spotter_model/activation/{target_phrase}"),
                format!("/data/quasar/data/spotter_model/{target_phrase}"),
                format!("/system/vendor/quasar/spotter_models/{target_phrase}"),
            ];
            for cand in direct {
                let p = PathBuf::from(cand);
                if is_valid_spotter_dir(&p) {
                    return Some((p, target_phrase.to_string()));
                }
            }
            for root in [
                "/system/vendor/quasar/spotter_models/activation",
                "/system/vendor/quasar/spotter_models",
                "/data/quasar/data/spotter_model/activation",
                "/data/quasar/data/spotter_model",
            ] {
                if let Ok(rd) = fs::read_dir(root) {
                    let mut matches: Vec<PathBuf> = rd
                        .flatten()
                        .map(|e| e.path())
                        .filter(|p| {
                            p.is_dir()
                                && p.file_name()
                                    .and_then(|n| n.to_str())
                                    .is_some_and(|n| n.to_ascii_lowercase().contains(target_phrase))
                                && is_valid_spotter_dir(p)
                        })
                        .collect();
                    matches.sort();
                    if let Some(found) = matches.into_iter().next() {
                        return Some((found, target_phrase.to_string()));
                    }
                }
            }
        }

        // 3. Final fallback: any valid spotter dir under stock roots, or existing activation/alisa dir.
        for fallback in [
            "/system/vendor/quasar/spotter_models/activation/alisa",
            "/system/vendor/quasar/models/spotter_models/activation/alisa",
            "/vendor/quasar/spotter_models/activation/alisa",
            "/data/quasar/data/spotter_model",
        ] {
            let p = PathBuf::from(fallback);
            if is_valid_spotter_dir(&p) {
                return Some((p, "alisa".to_string()));
            }
        }
        None
    }

    fn probe_vqe_out(api: &EvilApi, vqe: *mut VqeHandle, out_type: i32, out_idx: i32) -> bool {
        let mut data: *const f32 = ptr::null();
        let mut len: usize = 0;
        let err = unsafe { (api.vqe_out_data)(vqe, out_type, out_idx, &mut data, &mut len) };
        if !err.is_null() {
            if let Some(f) = api.vqe_err_free {
                unsafe { f(err) };
            }
            return false;
        }
        !data.is_null() && len > 0
    }

    /// Creates a spotter instance for a given channel layout.
    /// IMPORTANT (Cheshire `spErrKeep` fix): NEVER calls `spotter_error_free` on failed init
    /// calls because Station 2's `libyandex_evil.so` segfaults when freeing init errors!
    fn try_create_spotter(
        api: &EvilApi,
        model_dir: &Path,
        multi_preset: &str,
        use_preset: bool,
        out_rate: u32,
        ch_ids: &[i32],
    ) -> Result<*mut SpotterHandle, String> {
        let cmodel = CString::new(model_dir.to_string_lossy().as_bytes())
            .map_err(|_| "invalid model_dir".to_string())?;
        let mut serr: *mut SpotterError = ptr::null_mut();
        let conf = unsafe { (api.sp_conf_read)(cmodel.as_ptr(), &mut serr) };
        if !serr.is_null() || conf.is_null() {
            let msg = format!(
                "spotter_conf_read({}) failed: {}",
                model_dir.display(),
                api.sp_err_text(serr)
            );
            // spErrKeep: intentionally DO NOT call spotter_error_free(serr)!
            return Err(msg);
        }

        let preset_str = if use_preset { multi_preset } else { "" };
        let cpreset = CString::new(preset_str).unwrap();
        serr = ptr::null_mut();
        let mc = unsafe { (api.mc_create)(cpreset.as_ptr(), 1, &mut serr) };
        if !serr.is_null() || mc.is_null() {
            let msg = format!(
                "multi_conf_create('{}') failed: {}",
                preset_str,
                api.sp_err_text(serr)
            );
            return Err(msg);
        }

        serr = ptr::null_mut();
        let arc = unsafe { (api.mc_attach)(mc, conf, &mut serr) };
        if !serr.is_null() {
            let msg = format!(
                "multi_conf attach failed (rc={arc}): {}",
                api.sp_err_text(serr)
            );
            return Err(msg);
        }

        serr = ptr::null_mut();
        let sp = unsafe {
            (api.sp_create)(
                mc,
                out_rate,
                ch_ids.len() as c_int,
                ch_ids.as_ptr(),
                1,
                0,
                &mut serr,
            )
        };
        if !serr.is_null() || sp.is_null() {
            let msg = format!(
                "spotter_create_from_multi_conf failed: {}",
                api.sp_err_text(serr)
            );
            return Err(msg);
        }
        Ok(sp)
    }

    fn read_full_stdin(stdin: &mut io::StdinLock<'_>, buf: &mut [u8]) -> Result<usize, io::Error> {
        let mut got = 0usize;
        while got < buf.len() {
            match stdin.read(&mut buf[got..]) {
                Ok(0) => return Ok(got),
                Ok(n) => got += n,
                Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                Err(e) => return Err(e),
            }
        }
        Ok(got)
    }

    pub fn run() -> i32 {
        let mut check_only = false;
        for arg in std::env::args().skip(1) {
            if arg == "--version" || arg == "-v" {
                #[cfg(target_arch = "aarch64")]
                println!("midi_alice_wake aarch64 rust (OpenStation Midi VQE+spotter)");
                #[cfg(not(target_arch = "aarch64"))]
                println!("midi_alice_wake armhf rust (OpenStation Midi VQE+spotter)");
                return 0;
            }
            if arg == "--check" {
                check_only = true;
            }
        }

        unsafe {
            signal(SIGPIPE, 1); // SIG_IGN
            // Give the radio decoder priority over the keyword spotter.
            let _ = setpriority(PRIO_PROCESS, 0, 5);
        }

        let req_phrase = std::env::var("OPENSTATION_WAKE_PHRASE")
            .ok()
            .map(|s| s.to_ascii_lowercase())
            .filter(|s| s == "yandex" || s == "alisa")
            .unwrap_or_else(|| "alisa".to_string());
        let vqe_preset = std::env::var("OPENSTATION_VQE_PRESET")
            .ok()
            .filter(|s| !s.is_empty())
            .unwrap_or_else(|| "cucumber".to_string());
        let multi_preset = std::env::var("OPENSTATION_SPOTTER_PRESET")
            .ok()
            .filter(|s| !s.is_empty())
            .unwrap_or_else(|| format!("Yandex {vqe_preset}"));

        let libs_dir = pick_libs_dir();
        let vqe_models = pick_vqe_models_dir();
        let Some((model_dir, active_phrase)) = resolve_model_dir(&req_phrase) else {
            say_out_err("spotter model directory not found or empty");
            return 6;
        };

        eprintln!(
            "[midi_alice_wake] libs={} vqe_models={} model={} phrase={} vqe={} preset='{}'",
            libs_dir.display(),
            vqe_models.display(),
            model_dir.display(),
            active_phrase,
            vqe_preset,
            multi_preset
        );

        let api = match EvilApi::load(&libs_dir) {
            Ok(a) => a,
            Err(e) => {
                say_out_err(&e);
                return 3;
            }
        };

        let mut active_vqe_preset = vqe_preset.clone();
        let mut cfg: *mut VqeConfig = ptr::null_mut();
        let mut preset_cands: Vec<String> = vec![vqe_preset.clone()];
        if vqe_preset.eq_ignore_ascii_case("cucumber") {
            for alt in [
                "cucumber_dvt2",
                "yandex_cucumber",
                "cucumber-dvt2",
                "yandexcucumber",
            ] {
                preset_cands.push(alt.to_string());
            }
        }
        let mut last_vqe_err = String::new();
        for cand_preset in &preset_cands {
            let cp = CString::new(cand_preset.as_str()).unwrap();
            let mut try_cfg: *mut VqeConfig = ptr::null_mut();
            let ve = unsafe { (api.cfg_from_preset)(cp.as_ptr(), &mut try_cfg) };
            if ve.is_null() && !try_cfg.is_null() {
                cfg = try_cfg;
                active_vqe_preset = cand_preset.clone();
                break;
            }
            last_vqe_err = api.vqe_err_text(ve);
            if !ve.is_null()
                && let Some(f) = api.vqe_err_free
            {
                unsafe { f(ve) };
            }
        }
        if cfg.is_null() {
            say_out_err(&format!("VQE preset '{vqe_preset}' failed: {last_vqe_err}"));
            return 4;
        }
        let vqe_preset = active_vqe_preset;

        let chunk = unsafe { (api.cfg_chunk)(cfg) } as usize;
        let in_rate = unsafe { (api.cfg_in_rate)(cfg) };
        let out_rate = unsafe { (api.cfg_out_rate)(cfg) };
        let mics_n = unsafe { (api.cfg_mics)(cfg) } as usize;
        let spk_n = unsafe { (api.cfg_spk)(cfg) } as usize;
        eprintln!(
            "[midi_alice_wake] VQE {vqe_preset}: chunk={chunk} in={in_rate} out={out_rate} mics={mics_n} spk={spk_n}"
        );
        // The parent supplies exactly four microphone and four reference channels.
        if (chunk, in_rate, out_rate, mics_n, spk_n) != (3072, 96000, 16000, 4, 4) {
            say_out_err(&format!(
                "unexpected VQE '{vqe_preset}' geometry chunk={chunk} in={in_rate} out={out_rate} mics={mics_n} spk={spk_n}"
            ));
            return 4;
        }

        // Try vqe_models dir first, then fall back to empty dir "" (built-in preset weights).
        let mut vqe: *mut VqeHandle = ptr::null_mut();
        let cvqe_dir = CString::new(vqe_models.to_string_lossy().as_bytes()).unwrap();
        let ve1 = unsafe { (api.vqe_create)(cfg, cvqe_dir.as_ptr(), 0, ptr::null(), &mut vqe) };
        if !ve1.is_null() || vqe.is_null() {
            let err1 = api.vqe_err_text(ve1);
            if let Some(f) = api.vqe_err_free
                && !ve1.is_null()
            {
                unsafe { f(ve1) };
            }
            eprintln!(
                "[midi_alice_wake] vqe_create({}) failed ({err1}); retrying empty path",
                vqe_models.display()
            );
            vqe = ptr::null_mut();
            let cempty = CString::new("").unwrap();
            let ve2 = unsafe { (api.vqe_create)(cfg, cempty.as_ptr(), 0, ptr::null(), &mut vqe) };
            if !ve2.is_null() || vqe.is_null() {
                say_out_err(&format!("VQE create failed: {}", api.vqe_err_text(ve2)));
                return 5;
            }
        }

        // Probe available VQE output channels across up to 3 silent warmup chunks
        // (matching Cheshire yevil-check, because cucumber VQE can buffer the first chunk).
        let mut mics = vec![0.0f32; mics_n * chunk];
        let mut spk = vec![0.0f32; spk_n.max(1) * chunk];
        let mut has_10 = false;
        let mut has_13 = false;
        let mut has_20 = false;
        for _ in 0..3 {
            let warm_err = unsafe {
                (api.vqe_process)(
                    vqe,
                    mics.as_ptr(),
                    mics_n * chunk,
                    spk.as_ptr(),
                    spk_n * chunk,
                )
            };
            if !warm_err.is_null()
                && let Some(f) = api.vqe_err_free
            {
                unsafe { f(warm_err) };
            }
            has_10 |= probe_vqe_out(&api, vqe, 1, 0);
            has_13 |= probe_vqe_out(&api, vqe, 1, 3);
            has_20 |= probe_vqe_out(&api, vqe, 2, 0);
            if has_10 && has_13 && has_20 {
                break;
            }
        }
        eprintln!(
            "[midi_alice_wake] VQE outputs probed: (1,0)={has_10} (1,3)={has_13} (2,0)={has_20}"
        );

        let layouts = select_spotter_layouts(&vqe_preset, has_10, has_13, has_20);
        let mut sp: *mut SpotterHandle = ptr::null_mut();
        let mut chosen_specs: Vec<VqeOutSpec> = Vec::new();
        let mut last_sp_err = String::from("no compatible VQE output channels");

        'outer: for use_preset in [true, false] {
            for (li, layout) in layouts.iter().enumerate() {
                let ch_ids: Vec<i32> = layout.specs.iter().map(|s| s.spotter_ch_id).collect();
                match try_create_spotter(
                    &api,
                    &model_dir,
                    &multi_preset,
                    use_preset,
                    out_rate as u32,
                    &ch_ids,
                ) {
                    Ok(handle) => {
                        sp = handle;
                        chosen_specs = layout.specs.clone();
                        eprintln!(
                            "[midi_alice_wake] spotter created: preset='{}'({}) ch={} first=({},{})",
                            if use_preset { &multi_preset } else { "" },
                            use_preset as u8,
                            chosen_specs.len(),
                            chosen_specs[0].out_type,
                            chosen_specs[0].out_index
                        );
                        break 'outer;
                    }
                    Err(e) => {
                        eprintln!(
                            "[midi_alice_wake] layout #{li} (preset={}, ch={}) skipped: {e}",
                            use_preset as u8,
                            ch_ids.len()
                        );
                        last_sp_err = e;
                    }
                }
            }
        }

        if sp.is_null() || chosen_specs.is_empty() {
            say_out_err(&format!("spotter init failed: {last_sp_err}"));
            return 9;
        }

        println!(
            "READY chunk={chunk} in={in_rate} out={out_rate} mics={mics_n} spk={spk_n} vqe={vqe_preset} sp_ch={} phrase={active_phrase} model={} lib={} impl=rust",
            chosen_specs.len(),
            model_dir.display(),
            libs_dir.display()
        );
        let _ = io::stdout().flush();
        if check_only {
            return 0;
        }

        let cap_ch = mics_n + spk_n;
        let raw_bytes = chunk * cap_ch * 2;
        let mut raw_u8 = vec![0u8; raw_bytes];
        let mut raw_i16 = vec![0i16; chunk * cap_ch];
        let n_out_ch = chosen_specs.len();
        let mut feed = vec![0i16; MAX_OUT_SAMPLES * n_out_ch];
        let mut dc_mics = vec![DcBlockF64::default(); mics_n];
        let mut dc_spk = vec![DcBlockF64::default(); spk_n];
        // Exact 10 Hz high-pass DC blocker matching midi_alice_wake.c at both 96 kHz and 48 kHz.
        let dc_alpha = 2.0 * std::f64::consts::PI * 10.0 / (in_rate.max(8000) as f64);

        let epoch = Instant::now();
        let mut chunk_no = 0u64;
        let mut wakes = 0u64;
        let mut vqe_errs = 0u64;
        let mut submit_full = 0u64;
        let mut submit_errs = 0u64;
        let mut vqe_ms_sum = 0.0f64;
        let mut vqe_ms_max = 0.0f64;
        let mut stat_t0 = epoch.elapsed().as_secs_f64() * 1000.0;
        let mut last_wake_ms = -1e9f64;
        let mut last_mic_rms = 0.0f64;
        let mut last_ref_rms = 0.0f64;
        let mut last_vqe_rms = 0.0f64;
        let ref_probe_idx = if spk_n >= 2 { 1 } else { 0 };

        let stdin_raw = io::stdin();
        let mut stdin = stdin_raw.lock();

        loop {
            let got = match read_full_stdin(&mut stdin, &mut raw_u8) {
                Ok(n) => n,
                Err(err) => {
                    say_out_err(&format!("PCM read failed: {err}"));
                    return 11;
                }
            };
            if got == 0 {
                break;
            }
            if got != raw_bytes {
                eprintln!("[midi_alice_wake] short read {got}/{raw_bytes}, exiting");
                break;
            }
            chunk_no += 1;

            for i in 0..raw_i16.len() {
                raw_i16[i] = i16::from_le_bytes([raw_u8[i * 2], raw_u8[i * 2 + 1]]);
            }

            const INV_32768: f32 = 1.0 / 32_768.0;
            for k in 0..chunk {
                let row = &raw_i16[k * cap_ch..(k + 1) * cap_ch];
                let m = &mut mics[k * mics_n..(k + 1) * mics_n];
                for c in 0..mics_n {
                    m[c] = dc_mics[c].process((row[c] as f32) * INV_32768, dc_alpha);
                }
                if spk_n > 0 {
                    let s = &mut spk[k * spk_n..(k + 1) * spk_n];
                    for c in 0..spk_n {
                        s[c] = dc_spk[c].process((row[mics_n + c] as f32) * INV_32768, dc_alpha);
                    }
                }
            }

            let t0 = Instant::now();
            let ve = unsafe {
                (api.vqe_process)(
                    vqe,
                    mics.as_ptr(),
                    mics_n * chunk,
                    spk.as_ptr(),
                    spk_n * chunk,
                )
            };
            let vqe_ms = t0.elapsed().as_secs_f64() * 1000.0;
            if !ve.is_null() {
                vqe_errs += 1;
                if vqe_errs <= 5 {
                    eprintln!(
                        "[midi_alice_wake] VQE Process error #{vqe_errs}: {}",
                        api.vqe_err_text(ve)
                    );
                }
                if let Some(f) = api.vqe_err_free {
                    unsafe { f(ve) };
                }
                if vqe_errs > 50 {
                    say_out_err("too many VQE Process errors");
                    return 10;
                }
                continue;
            }
            vqe_ms_sum += vqe_ms;
            if vqe_ms > vqe_ms_max {
                vqe_ms_max = vqe_ms;
            }

            if chunk_no <= SKIP_CHUNKS {
                continue;
            }

            let mut out_ptrs: [*const f32; 4] = [ptr::null(); 4];
            let mut n = MAX_OUT_SAMPLES;
            let mut ok_out = true;
            for (c, spec) in chosen_specs.iter().enumerate() {
                let mut d: *const f32 = ptr::null();
                let mut nc: usize = 0;
                let eo = unsafe {
                    (api.vqe_out_data)(vqe, spec.out_type, spec.out_index, &mut d, &mut nc)
                };
                if !eo.is_null() || d.is_null() || nc == 0 {
                    if let Some(f) = api.vqe_err_free
                        && !eo.is_null()
                    {
                        unsafe { f(eo) };
                    }
                    ok_out = false;
                    break;
                }
                out_ptrs[c] = d;
                if nc < n {
                    n = nc;
                }
            }
            if !ok_out || n == 0 {
                continue;
            }

            for i in 0..n {
                for c in 0..n_out_ch {
                    let v = unsafe { *out_ptrs[c].add(i) };
                    feed[i * n_out_ch + c] = f32_to_i16(v);
                }
            }

            if chunk_no == SKIP_CHUNKS + 1
                || chunk_no == SKIP_CHUNKS + 4
                || chunk_no.is_multiple_of(600)
            {
                let mut mic_sq = 0.0f64;
                let mut ref_sq = 0.0f64;
                for k in 0..chunk {
                    let mv = mics[k * mics_n] as f64;
                    mic_sq += mv * mv;
                    if spk_n > 0 {
                        let sv = spk[k * spk_n + ref_probe_idx] as f64;
                        ref_sq += sv * sv;
                    }
                }
                last_mic_rms = 32_767.0 * (mic_sq / chunk as f64).sqrt();
                last_ref_rms = 32_767.0 * (ref_sq / chunk as f64).sqrt();
                let vqe0_slice = unsafe { std::slice::from_raw_parts(out_ptrs[0], n) };
                last_vqe_rms = rms16_f32(vqe0_slice);
                if chunk_no <= SKIP_CHUNKS + 4 {
                    eprintln!(
                        "[midi_alice_wake] probe chunk={chunk_no} mic0_rms={last_mic_rms:.1} ref_rms={last_ref_rms:.1} vqe0_rms={last_vqe_rms:.1} sp_ch={n_out_ch}"
                    );
                }
            }

            let mut serr: *mut SpotterError = ptr::null_mut();
            let rc = unsafe {
                (api.sp_submit)(
                    sp,
                    feed.as_ptr() as *const c_short,
                    (n * n_out_ch * 2) as c_int,
                    &mut serr,
                )
            };
            if !serr.is_null() {
                submit_errs += 1;
                if submit_errs <= 5 {
                    eprintln!(
                        "[midi_alice_wake] submit error #{submit_errs}: {}",
                        api.sp_err_text(serr)
                    );
                }
                if let Some(f) = api.sp_err_free {
                    unsafe { f(serr) };
                }
            } else if rc == 0 {
                submit_full += 1;
            }

            // A faulty vendor event queue must not stall capture.
            for _ in 0..64 {
                serr = ptr::null_mut();
                let ev = unsafe { (api.sp_next_event)(sp, &mut serr) };
                if !serr.is_null() {
                    if let Some(f) = api.sp_err_free {
                        unsafe { f(serr) };
                    }
                    break;
                }
                if ev <= 0 {
                    break;
                }
                let ename = api
                    .ev_name
                    .map(|f| cstr_lossy(unsafe { f(ev) }))
                    .filter(|s| !s.is_empty())
                    .unwrap_or_else(|| "?".to_string());
                eprintln!("[midi_alice_wake] spotter event={ev} ({ename}) chunk={chunk_no}");
                if matches!(ev, 2 | 5) {
                    let tnow = epoch.elapsed().as_secs_f64() * 1000.0;
                    if tnow - last_wake_ms >= 1200.0 {
                        last_wake_ms = tnow;
                        wakes += 1;
                        if writeln!(io::stdout(), "WAKE {active_phrase} event={ev} name={ename}")
                            .is_err()
                        {
                            return 0;
                        }
                        let _ = io::stdout().flush();
                    }
                }
            }

            let tnow = epoch.elapsed().as_secs_f64() * 1000.0;
            if tnow - stat_t0 >= 30_000.0 {
                let avg = if chunk_no > 0 {
                    vqe_ms_sum / chunk_no as f64
                } else {
                    0.0
                };
                eprintln!(
                    "[midi_alice_wake] stats chunks={chunk_no} wakes={wakes} vqe_avg={avg:.2}ms vqe_max={vqe_ms_max:.2}ms mic0={last_mic_rms:.1} ref={last_ref_rms:.1} vqe0={last_vqe_rms:.1} errs={} full={submit_full}",
                    vqe_errs + submit_errs
                );
                stat_t0 = tnow;
                vqe_ms_max = 0.0;
            }
        }

        eprintln!("[midi_alice_wake] stdin closed after {chunk_no} chunks, {wakes} wakes");
        0
    }
}
