//! Build the optional Sherpa streams when configuration changes.
//! The base and echo-reference streams must not inherit music triggers.
use super::{Bytes, EMPTY, Lexicon, Output, REJECT, stock_alice};
use crate::gate::os_gate_confidence;

struct Phrase(&'static str, f64, f64, &'static str);

const MUSIC: &[Phrase] = &[
    Phrase("дальше", 1.10, 0.19, "next"),
    Phrase("следующая", 1.05, 0.18, "next_s"),
    Phrase("следующее", 1.05, 0.18, "next_s"),
    Phrase("следующий", 1.05, 0.18, "next_s"),
    Phrase("предыдущая", 1.05, 0.18, "prev"),
    Phrase("предыдущее", 1.05, 0.18, "prev"),
    Phrase("предыдущий", 1.05, 0.18, "prev"),
    Phrase("пауза", 1.10, 0.19, "pause"),
    Phrase("поставь на паузу", 1.20, 0.17, "pause_long"),
    Phrase("громче", 1.15, 0.19, "louder"),
    Phrase("погромче", 1.15, 0.18, "louder_long"),
    Phrase("сделай громче", 1.20, 0.17, "louder_long"),
    Phrase("сделай погромче", 1.20, 0.17, "louder_long"),
    Phrase("прибавь звук", 1.20, 0.17, "louder_long"),
    Phrase("прибавь громкость", 1.20, 0.17, "louder_long"),
    Phrase("увеличь громкость", 1.20, 0.17, "louder_long"),
    Phrase("тише", 1.35, 0.16, "quieter"),
    Phrase("потише", 1.25, 0.16, "quieter_long"),
    Phrase("сделай тише", 1.20, 0.16, "quieter_long"),
    Phrase("сделай потише", 1.20, 0.16, "quieter_long"),
    Phrase("убавь звук", 1.20, 0.17, "quieter_long"),
    Phrase("убавь громкость", 1.20, 0.17, "quieter_long"),
    Phrase("уменьши громкость", 1.20, 0.17, "quieter_long"),
];

fn music(lex: &Lexicon, sensitivity: i32, include_stop: bool, out: &mut Output<'_>) {
    if lex.index.is_empty() {
        return;
    }
    let bump = if sensitivity < 75 {
        0.0
    } else {
        (f64::from(sensitivity - 70) * 0.0006).min(0.015)
    };
    // Voice modes already inherit stop from the base. Wyoming has a neutral
    // base so stop must be private to playback and never open an HA turn.
    let stop = include_stop.then_some(Phrase("стоп", 1.50, 0.16, "stop"));
    for &Phrase(text, boost, threshold, tag) in MUSIC.iter().chain(stop.iter()) {
        let line = format!("{text} :{boost:.2} #{:.2} @music_{tag}", threshold + bump);
        let before = out.required;
        lex.phrase(&line, true, out);
        if out.required > before {
            out.push(b"\n");
        }
    }
    // The acoustic model also emits "м ень" where greedy tokenization
    // produces "мен ь". Without the full phrase a suffix can match "громче".
    let softer = "▁у м ень ши ▁гр ом ко сть";
    if softer
        .split_ascii_whitespace()
        .all(|s| lex.contains(s.as_bytes()))
    {
        out.push(softer.as_bytes());
        out.push(format!(" :1.20 #{:.2} @music_quieter_long\n", 0.17 + bump).as_bytes());
    }
    // ru-vosk-small lacks the merged initial "▁ти". Only add alternative
    // pronunciations when *all* their tokens are present in this dictionary.
    for variant in ["ти ше", "ти ш е", "▁т и ш е", "▁ ти ше"] {
        if variant
            .split_ascii_whitespace()
            .all(|s| lex.contains(s.as_bytes()))
        {
            out.push(variant.as_bytes());
            out.push(format!(" :1.35 #{:.2} @music_quieter\n", 0.16 + bump).as_bytes());
        }
    }
}

/// Use complete spellings exclusively. The base already contains the
/// canonical stop keyword. Don't make "таймер" alone cancel a timer.
fn alert(lex: &Lexicon, names: &[u8], timer: bool, out: &mut Output<'_>) {
    out.push(names);
    if !names.is_empty() && !names.ends_with(b"\n") {
        out.push(b"\n");
    }
    let subject = if timer {
        "таймер"
    } else {
        "будильник"
    };
    for action in ["останови", "выключи", "отключи", "отмени", "убери"]
    {
        if let Some(tokens) = super::custom::tokens(lex, &format!("{action} {subject}")) {
            // The streaming model emits "▁оста но ви" in connected speech,
            // while greedy tokenisation yields "▁оста нов и". Both keep the
            // whole verb and object. Neither accepts a suffix on its own.
            for path in std::iter::once(tokens.as_str())
                .chain(super::custom::alternate(lex, &tokens).as_deref())
            {
                out.push(path.as_bytes());
                out.push(" :1.65 #0.12 @стоп\n".as_bytes());
            }
        }
    }
    let canonical = super::custom::tokens(lex, "стоп");
    for variant in [
        "▁сто п",
        "▁ст оп",
        "▁ст о п",
        "▁с то п",
        "▁с т о п",
        "▁ сто п",
    ] {
        if canonical.as_deref() != Some(variant)
            && variant
                .split_ascii_whitespace()
                .all(|s| lex.contains(s.as_bytes()))
        {
            out.push(variant.as_bytes());
            out.push(" :1.50 #0.13 @стоп\n".as_bytes());
        }
    }
}

fn idle(lex: &Lexicon, names: &[u8], sensitivity: i32, name_score: f32, out: &mut Output<'_>) {
    // Let the same decoder prefer a near-homophone ("лиса", "Лиза",
    // "а леса") over forcing it into the name. Raise the name bias only
    // when the entire competing set is present in the stock graph.
    const NEAR: [&str; 4] = ["▁а ли за", "▁ли са", "▁ли за", "▁а ле са"];
    let guarded = stock_alice(names)
        && NEAR
            .iter()
            .flat_map(|s| s.split_ascii_whitespace())
            .all(|s| lex.contains(s.as_bytes()));
    let floor = if guarded && sensitivity >= 80 {
        0.40
    } else {
        0.35
    };
    for line in names.split(|&v| v == b'\n').filter(|l| !l.is_empty()) {
        // Keep explicit calibration and custom label bytes exactly as supplied.
        if line.contains(&b':') || line.contains(&b'#') {
            out.push(line);
        } else {
            let at = line
                .windows(2)
                .position(|w| w == b" @")
                .unwrap_or(line.len());
            let alisa = "@алиса".as_bytes();
            let stock = line.starts_with("▁а ли са".as_bytes())
                || line.windows(alisa.len()).any(|s| s == alisa);
            let (score, base) = if stock {
                (name_score.max(floor), 0.24)
            } else {
                (1.25, 0.20)
            };
            let threshold = os_gate_confidence(base, sensitivity);
            out.push(&line[..at]);
            out.push(format!(" :{score:.2} #{threshold:.4}").as_bytes());
            out.push(&line[at..]);
        }
        out.push(b"\n");
    }
    if guarded {
        for (i, tokens) in NEAR.iter().enumerate() {
            out.push(tokens.as_bytes());
            out.push(b" :0.40 #0.11 @");
            out.push(REJECT);
            out.push(&[b'0' + i as u8, b'\n']);
        }
    }
}

/// A null output is a sizing pass. Mode 0 calibrates names and mode 1
/// builds only the music suffix of the idle music stream. Mode 2 returns
/// the neutral base, mode 3 adds a private stop to the music suffix.
/// Modes 4 and 5 add local commands only during a timer or alarm.
///
/// # Safety
/// Caller keeps the optional lexicon and names readable for this call and
/// lends capacity writable, non-overlapping bytes if out is non-null.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn os_wake_graph(
    value: *const Lexicon,
    names: Bytes,
    mode: u8,
    sensitivity: i32,
    name_score: f32,
    out: *mut u8,
    capacity: usize,
) -> usize {
    // SAFETY: size and exclusivity are part of the call contract.
    let mut dst = unsafe { Output::new(out, capacity) };
    match mode {
        // SAFETY: the owner keeps all inputs live for this call.
        0 => unsafe {
            idle(
                value.as_ref().unwrap_or(&EMPTY),
                names.read(),
                sensitivity,
                name_score,
                &mut dst,
            )
        },
        // SAFETY: null represents the empty lexicon, otherwise a live handle.
        1 | 3 => music(
            unsafe { value.as_ref() }.unwrap_or(&EMPTY),
            sensitivity,
            mode == 3,
            &mut dst,
        ),
        // CreateStreamWithKeywords *adds* to the base graph. In name-only
        // mode the base must contain no previous name and no stop command.
        // The transducer never traverses an arc for blank (index 0).
        // SAFETY: null is an absent dictionary, otherwise a live handle.
        2 if unsafe { value.as_ref() }.is_some_and(|lex| lex.blank_zero) => dst.push(b"<blk>\n"),
        // SAFETY: both borrows are limited to construction of the stream.
        4 | 5 => unsafe {
            alert(
                value.as_ref().unwrap_or(&EMPTY),
                names.read(),
                mode == 4,
                &mut dst,
            )
        },
        _ => return 0,
    }
    dst.required
}

#[cfg(test)]
mod tests {
    use super::*;
    fn run(lex: &Lexicon, name: &str, mode: u8, sensitivity: i32) -> String {
        let render = |p, n| {
            // SAFETY: test borrows name and lex and owns all output buffers.
            unsafe {
                os_wake_graph(
                    lex,
                    Bytes {
                        data: name.as_ptr(),
                        size: name.len(),
                    },
                    mode,
                    sensitivity,
                    0.05,
                    p,
                    n,
                )
            }
        };
        let n = render(core::ptr::null_mut(), 0);
        let mut bytes = vec![0xa7; n + 1];
        assert_eq!(render(bytes.as_mut_ptr(), n), n);
        assert_eq!(bytes.pop(), Some(0xa7));
        let short = n.saturating_sub(3);
        let mut prefix = vec![0xcc; n + 1];
        assert_eq!(render(prefix.as_mut_ptr(), short), n);
        assert_eq!(bytes[..short], prefix[..short]);
        assert!(prefix[short..].iter().all(|&b| b == 0xcc));
        String::from_utf8(bytes).unwrap()
    }
    #[test]
    fn idle_keeps_overrides_and_labels_separate_from_music() {
        let text = "▁а ли са @алиса\n\n▁ки бер @кибер\n▁им я :3 #0.2 @имя\n▁дом\n";
        let result = run(&EMPTY, text, 0, 85);
        assert_eq!(
            result,
            "▁а ли са :0.35 #0.1566 @алиса\n▁ки бер :1.25 #0.1305 @кибер\n▁им я :3 #0.2 @имя\n▁дом :1.25 #0.1305\n"
        );
        assert_eq!(run(&EMPTY, text, 1, 100), "");
        assert_eq!(run(&EMPTY, text, 9, 10), "");
    }
    #[test]
    fn alternatives_only_compete_with_the_stock_name() {
        let lex = Lexicon::parse(include_bytes!(
            "../../../../../assets/alice/models/ru-vosk-small/tokens.txt"
        ));
        let name = "▁а ли са @алиса\n";
        let full = run(&lex, name, 0, 85);
        assert_eq!(full.lines().next(), Some("▁а ли са :0.40 #0.1566 @алиса"));
        assert!(run(&EMPTY, name, 0, 85).starts_with("▁а ли са :0.35 #"));
        assert!(run(&lex, name, 0, 79).starts_with("▁а ли са :0.35 #"));
        assert_eq!(full.matches("@os_reject_").count(), 4);
        for line in full.lines().skip(1) {
            assert!(line.split_once(" @").unwrap().1.starts_with("os_reject_"));
        }
        let sparse = Lexicon::parse("▁а 1\nли 2\nса 3\n".as_bytes());
        assert_eq!(run(&sparse, name, 0, 85), run(&EMPTY, name, 0, 85));
        for mode in 1..=5 {
            assert!(!run(&lex, name, mode, 85).contains("os_reject_"));
        }
        for custom in [
            "▁а ли са #0.45 @алиса",
            "▁а ли са @друг",
            "▁а ли са @алиса\n▁ли са @лиса",
        ] {
            assert_eq!(run(&lex, custom, 0, 85), run(&EMPTY, custom, 0, 85));
        }
    }

    #[test]
    fn neutral_base_has_no_spoken_label_and_requires_a_known_blank() {
        for raw in ["<blk> 0\n▁а 1\n", "<blk>\t0\r\n▁а 1\n"] {
            let lex = Lexicon::parse(raw.as_bytes());
            assert_eq!(run(&lex, "Макс", 2, 85), "<blk>\n");
            assert!(!lex.contains(b"<blk>"));
        }
        for raw in [
            "",
            "<blk> 1\n",
            "<blk> 0\n<blk> 2",
            "<blk> 0\nx 0",
            "<unk> 0",
            "<blk> 00\n",
        ] {
            assert_eq!(run(&Lexicon::parse(raw.as_bytes()), "Макс", 2, 85), "");
        }
    }
    #[test]
    fn alert_requires_a_verb_and_the_correct_complete_subject() {
        let lex = Lexicon::parse(
            "▁останови 0\n▁таймер 1\n▁будильник 2\n▁сто 3\nп 4\n▁ст 5\nоп 6\n▁выкл 7\n".as_bytes(),
        );
        let name = "▁а ли са @алиса";
        for (mode, subject) in [(4, "таймер"), (5, "будильник")] {
            let graph = run(&lex, name, mode, 80);
            assert_eq!(
                graph,
                format!(
                    "{name}\n▁останови ▁{subject} :1.65 #0.12 @стоп\n▁ст оп :1.50 #0.13 @стоп\n"
                )
            );
        }
        assert_eq!(run(&EMPTY, name, 5, 85), format!("{name}\n"));
    }

    #[test]
    fn bundled_russian_timer_supports_both_segmentations() {
        let lex = Lexicon::parse(include_bytes!(
            "../../../../../assets/alice/models/ru-vosk-small/tokens.txt"
        ));
        let text = run(&lex, "", 4, 85);
        for action in ["▁оста нов и", "▁оста но ви"] {
            assert!(text.contains(&format!("{action} ▁та й мер :")), "{text}");
        }
        assert!(!text.lines().any(|line| line.starts_with("▁та й мер")));
        assert!(!run(&lex, "", 5, 85).contains("▁та й мер"));
    }
    #[test]
    fn satellite_stop_is_private_to_the_playing_stream() {
        let lex = Lexicon::parse("<blk> 0\n▁сто 1\nп 2\n".as_bytes());
        let normal = run(&lex, "", 1, 85);
        assert!(!normal.contains("@music_stop"));
        let satellite = run(&lex, "", 3, 85);
        assert_eq!(satellite, normal + "▁сто п :1.50 #0.17 @music_stop\n");
        assert_eq!(run(&lex, "", 2, 85), "<blk>\n");
        assert!(run(&EMPTY, "", 3, 85).is_empty());
    }
    #[test]
    fn music_requires_dictionary_and_preserves_every_available_pronunciation() {
        let lex = Lexicon::parse("▁ 1\nти 2\nше 3\nш 4\nе 5\n▁т 6\nи 7\n".as_bytes());
        let data = run(&lex, "", 1, 85);
        assert_eq!(data.lines().count(), 27);
        assert!(data.contains("@music_pause_long\n"));
        assert_eq!(data.matches("@music_louder_long\n").count(), 6);
        assert_eq!(data.matches("@music_quieter_long\n").count(), 6);
        assert!(data.contains("▁ ти ше :1.35 #0.17 @music_quieter\n"));
        assert!(data.contains("ти ше :1.35 #0.17 @music_quieter\n"));
        assert!(data.contains("ти ш е :1.35 #0.17 @music_quieter\n"));
        assert!(data.contains("▁т и ш е :1.35 #0.17 @music_quieter\n"));
        assert!(run(&lex, "", 1, 10).contains("#0.16 @music_quieter"));
        let small = Lexicon::parse("ти 0\nе 1\n".as_bytes());
        assert!(!run(&small, "", 1, 100).contains("ти ш е "));
    }
}
