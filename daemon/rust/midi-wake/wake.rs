use std::path::{Path, PathBuf};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct VqeOutSpec {
    pub out_type: i32,
    pub out_index: i32,
    pub spotter_ch_id: i32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SpotterLayout {
    pub specs: Vec<VqeOutSpec>,
}

/// Selects ordered candidate VQE->spotter channel layouts matching stock Yandex audiod/aliced:
/// - Station 2 (`yandexmidi`): prefers 2-ch `{0, 4}` (`(1,0),(2,0)`) first (`bnr-channel true` model).
/// - Station Midi (`cucumber`): prefers 3-ch `{0, 3, 4}` (`(1,0),(1,3),(2,0)`) first.
///
/// Always appends the platform's stock default layouts as fallbacks even if warmup probing
/// returned `len == 0` (e.g. VQE buffering latency), so the returned list is NEVER empty.
pub fn select_spotter_layouts(
    vqe_preset: &str,
    has_10: bool,
    has_13: bool,
    has_20: bool,
) -> Vec<SpotterLayout> {
    let s10 = VqeOutSpec {
        out_type: 1,
        out_index: 0,
        spotter_ch_id: 0,
    };
    let s13 = VqeOutSpec {
        out_type: 1,
        out_index: 3,
        spotter_ch_id: 3,
    };
    let s20 = VqeOutSpec {
        out_type: 2,
        out_index: 0,
        spotter_ch_id: 4,
    };
    let s20_single = VqeOutSpec {
        out_type: 2,
        out_index: 0,
        spotter_ch_id: 0,
    };

    let is_s2 = vqe_preset.eq_ignore_ascii_case("yandexmidi");
    let mut out: Vec<SpotterLayout> = Vec::new();
    let mut push_unique = |specs: Vec<VqeOutSpec>| {
        let lay = SpotterLayout { specs };
        if !out.contains(&lay) {
            out.push(lay);
        }
    };

    // 1. Probed-live layouts first (in platform-preferred order).
    if is_s2 {
        if has_10 && has_20 {
            push_unique(vec![s10, s20]);
        }
        if has_10 && has_13 && has_20 {
            push_unique(vec![s10, s13, s20]);
        }
    } else {
        if has_10 && has_13 && has_20 {
            push_unique(vec![s10, s13, s20]);
        }
        if has_10 && has_20 {
            push_unique(vec![s10, s20]);
        }
    }
    if has_10 {
        push_unique(vec![s10]);
    }
    if has_20 {
        push_unique(vec![s20_single]);
    }

    // 2. Unconditional stock defaults as fallbacks (never return empty if warmup buffered 0 samples).
    if is_s2 {
        push_unique(vec![s10, s20]);
        push_unique(vec![s10, s13, s20]);
    } else {
        push_unique(vec![s10, s13, s20]);
        push_unique(vec![s10, s20]);
    }
    push_unique(vec![s10]);
    push_unique(vec![s20_single]);
    out
}

/// Checks whether a directory contains actual Kaldi/NPU/TFLite Yandex spotter model files
/// (prevents picking an empty stock stub directory, while accepting all firmware generations
/// from Midi factory-6 / 0.6.1.40 through 0.369.1.50).
pub fn is_valid_spotter_dir(dir: &Path) -> bool {
    if !dir.is_dir() {
        return false;
    }
    if dir.join("flags.txt").is_file()
        || dir.join("words.txt").is_file()
        || dir.join("acoustic_model.nnet").is_file()
        || dir.join("model.json").is_file()
        || dir.join("config.json").is_file()
        || dir.join("spotter.conf").is_file()
    {
        return true;
    }
    let Ok(rd) = std::fs::read_dir(dir) else {
        return false;
    };
    for entry in rd.flatten() {
        let p = entry.path();
        if p.is_file() {
            if let Some(ext) = p.extension().and_then(|e| e.to_str()) {
                let ext_l = ext.to_ascii_lowercase();
                if matches!(
                    ext_l.as_str(),
                    "nnet"
                        | "nb"
                        | "tflite"
                        | "pb"
                        | "onnx"
                        | "fst"
                        | "json"
                        | "txt"
                        | "conf"
                        | "cfg"
                        | "bin"
                        | "model"
                ) {
                    return true;
                }
            }
        } else if p.is_dir()
            && p.file_name().and_then(|n| n.to_str()) == Some("verifier-model")
            && std::fs::read_dir(&p)
                .ok()
                .is_some_and(|mut it| it.next().is_some())
        {
            return true;
        }
    }
    false
}

/// Extracts the model path for `phrase` ("alisa" or "yandex") from a Cheshire/Yandex `spotter.json`
/// without external JSON crates. Supports both nested:
/// `{"activation": {"alisa": {"model": "ru-RU-minispeakers-alisa-..."}}}`
/// and direct string values: `{"alisa": "activation/alisa"}` or `{"model": "..."}`.
pub fn parse_spotter_json_model(json_text: &str, phrase: &str) -> Option<String> {
    // Prefer searching inside `"activation"` block if present.
    let scope = if let Some(act_idx) = json_text.find("\"activation\"") {
        &json_text[act_idx..]
    } else {
        json_text
    };
    let key = format!("\"{phrase}\"");
    let after_phrase = scope.find(&key).map(|i| &scope[i + key.len()..])?;
    // Skip whitespace and ':'
    let rest = after_phrase.trim_start().strip_prefix(':')?.trim_start();
    if let Some(s) = parse_json_string_literal(rest)
        && !s.is_empty()
    {
        return Some(s);
    }
    if rest.starts_with('{') {
        // Find matching closing brace (shallow)
        let block = slice_json_object(rest);
        for field in ["\"model\"", "\"path\"", "\"dir\"", "\"model_path\""] {
            if let Some(fi) = block.find(field) {
                let after = block[fi + field.len()..].trim_start();
                if let Some(val) = after.strip_prefix(':').map(str::trim_start)
                    && let Some(s) = parse_json_string_literal(val)
                    && !s.is_empty()
                {
                    return Some(s);
                }
            }
        }
    }
    None
}

fn slice_json_object(s: &str) -> &str {
    let mut depth = 0i32;
    let mut in_str = false;
    let mut esc = false;
    for (idx, ch) in s.char_indices() {
        if in_str {
            if esc {
                esc = false;
            } else if ch == '\\' {
                esc = true;
            } else if ch == '"' {
                in_str = false;
            }
            continue;
        }
        match ch {
            '"' => in_str = true,
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return &s[..=idx];
                }
            }
            _ => {}
        }
    }
    s
}

fn parse_json_string_literal(s: &str) -> Option<String> {
    let mut chars = s.chars();
    if chars.next()? != '"' {
        return None;
    }
    let mut out = String::new();
    let mut esc = false;
    for ch in chars {
        if esc {
            match ch {
                '"' => out.push('"'),
                '\\' => out.push('\\'),
                '/' => out.push('/'),
                'n' => out.push('\n'),
                't' => out.push('\t'),
                other => out.push(other),
            }
            esc = false;
        } else if ch == '\\' {
            esc = true;
        } else if ch == '"' {
            return Some(out);
        } else {
            out.push(ch);
        }
    }
    None
}

/// Resolves a model path extracted from `spotter.json` relative to `base_dir` (trying `base_dir/rel`,
/// `base_dir/activation/rel`, and absolute paths).
pub fn resolve_spotter_json_path(base_dir: &Path, raw: &str) -> Option<PathBuf> {
    let p = Path::new(raw);
    if p.is_absolute() && is_valid_spotter_dir(p) {
        return Some(p.to_path_buf());
    }
    [
        base_dir.join(raw),
        base_dir.join("activation").join(raw),
        PathBuf::from("/system/vendor/quasar/spotter_models").join(raw),
        PathBuf::from("/system/vendor/quasar/spotter_models/activation").join(raw),
    ]
    .into_iter()
    .find(|cand| is_valid_spotter_dir(cand))
}

/// Cheshire-matching f64 one-pole EMA DC blocker (`alpha = 0.002`).
#[derive(Debug, Clone, Copy, Default)]
pub struct DcBlockF64 {
    y: f64,
}

impl DcBlockF64 {
    #[inline]
    pub fn process(&mut self, x: f32, alpha: f64) -> f32 {
        let dx = x as f64;
        self.y += alpha * (dx - self.y);
        (dx - self.y) as f32
    }
}

#[inline]
pub fn f32_to_i16(v: f32) -> i16 {
    let r = (v * 32_768.0).round() as i32;
    r.clamp(-32_768, 32_767) as i16
}

pub fn rms16_f32(buf: &[f32]) -> f64 {
    if buf.is_empty() {
        return 0.0;
    }
    let sum: f64 = buf.iter().map(|&x| (x as f64) * (x as f64)).sum();
    32_767.0 * (sum / buf.len() as f64).sqrt()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spotter_json_parses_station2_and_midi_formats() {
        let s2_json = r#"{
            "activation": {
                "alisa": { "model": "ru-RU-minispeakers-alisa-23May23-attention-fp16-0.84-threshold-new-ca-no-ca" },
                "yandex": { "model": "ru-RU-minispeakers-yandex-model" }
            }
        }"#;
        assert_eq!(
            parse_spotter_json_model(s2_json, "alisa").as_deref(),
            Some("ru-RU-minispeakers-alisa-23May23-attention-fp16-0.84-threshold-new-ca-no-ca")
        );
        assert_eq!(
            parse_spotter_json_model(s2_json, "yandex").as_deref(),
            Some("ru-RU-minispeakers-yandex-model")
        );
        let flat = r#"{"alisa": "activation/alisa"}"#;
        assert_eq!(
            parse_spotter_json_model(flat, "alisa").as_deref(),
            Some("activation/alisa")
        );
    }

    #[test]
    fn spotter_layout_prefers_2ch_on_station2_and_3ch_on_midi() {
        let s2 = select_spotter_layouts("yandexmidi", true, true, true);
        assert_eq!(s2[0].specs.len(), 2);
        assert_eq!(s2[0].specs[0].spotter_ch_id, 0);
        assert_eq!(s2[0].specs[1].spotter_ch_id, 4);

        let midi = select_spotter_layouts("cucumber", true, true, true);
        assert_eq!(midi[0].specs.len(), 3);
        assert_eq!(midi[0].specs[0].spotter_ch_id, 0);
        assert_eq!(midi[0].specs[1].spotter_ch_id, 3);
        assert_eq!(midi[0].specs[2].spotter_ch_id, 4);

        // Even if warmup probing returned false on all channels, stock defaults MUST be present!
        let midi_empty_probe = select_spotter_layouts("cucumber", false, false, false);
        assert!(!midi_empty_probe.is_empty());
        assert_eq!(midi_empty_probe[0].specs.len(), 3);
        let s2_empty_probe = select_spotter_layouts("yandexmidi", false, false, false);
        assert!(!s2_empty_probe.is_empty());
        assert_eq!(s2_empty_probe[0].specs.len(), 2);
    }

    #[test]
    fn valid_spotter_dir_accepts_npu_and_rejects_empty() {
        let base = std::env::temp_dir().join(format!("os_spotter_dir_test_{}", std::process::id()));
        let empty = base.join("empty");
        let npu = base.join("npu_only");
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&empty).unwrap();
        std::fs::create_dir_all(&npu).unwrap();
        std::fs::write(npu.join("model.nb"), b"VPMN").unwrap();
        assert!(!is_valid_spotter_dir(&empty));
        assert!(is_valid_spotter_dir(&npu));
        assert_eq!(resolve_spotter_json_path(&base, "npu_only"), Some(npu));
        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn pcm_scales_and_saturates() {
        assert_eq!(f32_to_i16(-1.0), i16::MIN);
        assert_eq!(f32_to_i16(1.0), i16::MAX);
        assert_eq!(f32_to_i16(0.125), 4096);
        assert_eq!(rms16_f32(&[]), 0.0);
    }
    #[test]
    fn dc_blocker_f64_removes_large_offset() {
        let mut dc = DcBlockF64::default();
        let mut last = 0.0f32;
        for _ in 0..8000 {
            last = dc.process(0.5, 0.002);
        }
        assert!(last.abs() < 1e-4, "dc residual={last}");
    }
}
