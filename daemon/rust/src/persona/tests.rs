use super::{Profile, conversation, dials::*, ffi::*, profile_prompt, wake::*};
use std::ffi::CStr;

const ALICE: &str = "▁а ли са @алиса";

fn choose(name: &str) -> Option<Replacement> {
    select("Алиса", "alisa", ALICE, name, false, true)
}

#[test]
fn disabled_and_manual_modes_keep_the_stored_keyword() {
    for name in ["Макс", "Джарвис", "Кибер-Демон", "Алиса"] {
        for (keep, enabled) in [(true, true), (true, false), (false, false)] {
            assert!(
                select(
                    "Маруся",
                    "alisa",
                    "▁ма ру ся :2 #0.18 @маруся",
                    name,
                    keep,
                    enabled
                )
                .is_none()
            );
        }
    }
    assert!(
        select(
            "Джарвис",
            "alisa",
            "▁джа р вис :2 @джарвис",
            "Jarvis",
            false,
            true
        )
        .is_none()
    );
    assert!(select("Алиса", "yandex", ALICE, "Макс", true, true).is_none());
    assert!(select("Алиса", "alisa", ALICE, "Алиса", false, true).is_none());
}

#[test]
fn all_presets_can_drive_the_name_spotter() {
    for (profile, expected) in [
        (" Джарвис ", "джарвис"),
        ("JARVIS", "джарвис"),
        (" Макс", "макс"),
        ("Лиза", "лиза"),
        ("Комик", "комик"),
        ("Симбиот", "симбиот"),
        ("Кибер-Демон", "кибер демон"),
        ("Кибер‑Демон", "кибер демон"),
        ("Серёга", "серёга"),
        ("Дядя  —  Петя", "дядя петя"),
    ] {
        assert_eq!(choose(profile).unwrap().keyword, expected);
    }
    assert_eq!(
        select("Алиса", "yandex", ALICE, "Алиса", false, true)
            .unwrap()
            .keyword,
        ALICE
    );
    assert_eq!(
        select("Макс", "alisa", "макс", "alice", false, true)
            .unwrap()
            .name,
        "Алиса"
    );
    assert_eq!(
        select("Джарвис", "alisa", ALICE, "Джарвис", false, true)
            .unwrap()
            .keyword,
        "джарвис"
    );
}

#[test]
fn profile_name_never_injects_sherpa_syntax_or_a_partial_keyword() {
    for invalid in [
        "",
        "  ",
        "Ба",
        "😉",
        "Тест🚀",
        "Макс\nстоп",
        "Ма\0кс",
        "Макс\t",
        "Макс, стоп",
        "Лиза / тише",
        "Сэм;стоп",
        "djДжарвис",
        "Макс#0.001",
        "Макс:20",
        "▁а ли са @алиса",
        "Эхо @стоп",
        "Я_Джарвис",
        "Станция 1",
        "Джо!",
    ] {
        assert_eq!(choose(invalid), None, "{invalid}");
    }
    assert!(choose(&"А".repeat(49)).is_none());
    assert_eq!(choose(&"а".repeat(48)).unwrap().name.len(), 96);
}

#[test]
fn shows_the_real_wake_phrase_without_weights_or_model_tokens() {
    assert_eq!(label("Серёга", true, ALICE, true), "Яндекс");
    assert_eq!(label("Серёга", true, ALICE, false), "");
    assert_eq!(
        label("Алиса", false, "▁джа р вис :1.4 #0.1 @джарвис\nстоп", true),
        "Джарвис"
    );
    assert_eq!(
        label("Маша", false, "кибер демон #0.1", true),
        "Кибер демон"
    );
    assert_eq!(
        label("Алиса", false, "▁ка п @капитан_флинт", true),
        "Капитан флинт"
    );
    assert_eq!(label("Алиса", false, ALICE, true), "Алиса");
}

#[test]
fn only_the_introduction_changes_on_rename() {
    let run = |prompt: &str, name: &str| {
        profile_prompt(Profile {
            prompt,
            base_name: "Макс",
            assigned: name,
            style: "коротко",
            memory: "user: Привет, Макс!",
            traits: [-3, 105, 38],
        })
    };
    let text = run("Ты — Макс. Макс тут.", " Серёга ");
    assert!(text.starts_with("Ты — Серёга. Макс тут."));
    assert!(text.contains("именем «Серёга»"));
    assert!(text.contains("0/100. Юмор: 100/100. Разговорчивость: 38/100."));
    assert!(text.contains("Стиль речи: коротко."));
    assert!(text.ends_with("user: Привет, Макс!"));
    assert!(run("Ты — Максим.", "Серёга").starts_with("Ты — Максим."));
    assert_eq!(run("Ты — Макс.", "  "), run("Ты — Макс.", "Макс"));
}

#[test]
fn sliders_are_independent_bounded_and_only_for_max() {
    assert!(conversation("alice_live", [100.; 5]).is_empty());
    assert!(conversation("custom_bro_max", [100.; 5]).is_empty());
    assert!(conversation("bro_max", [0.; 5]).is_empty());
    assert!(conversation("bro_max", [f64::NAN, f64::INFINITY, -1., -0., 0.]).is_empty());
    for (i, (_, label)) in DIALS.into_iter().enumerate() {
        let run = |value| {
            let mut a = [0.; 5];
            a[i] = value;
            conversation("bro_max", a)
        };
        let one = run(64.);
        assert!(one.contains(label));
        assert_eq!(one.matches('%').count(), 1);
        assert!(run(65.) != one.replace("64%", "65%"));
        assert_eq!(run(140.), run(100.));
    }
    assert_eq!(os_persona_percent(51.7), 52);
    assert_eq!(
        conversation("bro_max", [150.; 5]).matches("(100%)").count(),
        5
    );
}

fn t(s: &str) -> Text {
    Text {
        data: s.as_ptr(),
        len: s.len(),
    }
}

#[test]
fn bridge_returns_complete_sentences_or_leaves_the_buffer_untouched() {
    let p = || Prompt {
        body: t("Ты — Макс."),
        base: t("Макс"),
        assigned: t("Серёга"),
        style: t(""),
        memory: t(""),
        traits: [10, 5, 20],
    };
    let mut buffer = [0xf1u8; 1024];
    unsafe {
        let n = os_persona_prompt(p(), std::ptr::null_mut(), 0);
        assert!(n > 0 && n < buffer.len());
        assert_eq!(os_persona_prompt(p(), buffer.as_mut_ptr().cast(), n - 1), n);
        assert_eq!(buffer, [0xf1; 1024]);
        assert_eq!(os_persona_prompt(p(), buffer.as_mut_ptr().cast(), n), n);
        assert_eq!(buffer[n], 0xf1);
        assert!(
            std::str::from_utf8(&buffer[..n])
                .unwrap()
                .starts_with("Ты — Серёга.")
        );
        let n = os_persona_conversation(
            t("bro_max"),
            Levels {
                values: [90, 8, 7, 0, 0],
            },
            buffer.as_mut_ptr().cast(),
            buffer.len(),
        );
        assert!(std::str::from_utf8(&buffer[..n]).unwrap().contains("90%"));
        let n = os_persona_label(
            t("Алиса"),
            false,
            t("макс"),
            true,
            buffer.as_mut_ptr().cast(),
            buffer.len(),
        );
        assert_eq!(&buffer[..n], "Макс".as_bytes());
    }
    for (idx, (key, label)) in DIALS.iter().enumerate() {
        let d = os_persona_dial(idx);
        unsafe {
            assert_eq!(
                std::slice::from_raw_parts(d.key.data, d.key.len),
                key.as_bytes()
            );
            assert_eq!(
                std::slice::from_raw_parts(d.label.data, d.label.len),
                label.as_bytes()
            );
        }
    }
    assert_eq!(os_persona_dial(5).key.len, 0);
}

#[test]
fn bridge_never_truncates_a_name_at_an_embedded_nul() {
    for (name, expected) in [
        ("Джарвис", "джарвис"),
        ("Макс\0стоп", ""),
        ("Серёга", "серёга"),
        ("", ""),
    ] {
        let patch =
            unsafe { os_persona_wake(t("Алиса"), t("alisa"), t(ALICE), t(name), false, true) };
        assert_eq!(
            CStr::from_bytes_until_nul(&patch.keyword)
                .unwrap()
                .to_str()
                .unwrap(),
            expected
        );
        assert_eq!(patch.name[99], 0);
    }
}
