//! Text processing for the stock Android speech fallback. Android's service
//! counts UTF-16 code units. Keep complete Unicode scalars, including emoji.
const MAX_PARTS: usize = 12;

pub(super) fn clean(raw: &str) -> String {
    let mut output = String::with_capacity(raw.len());
    let mut rest = raw;
    while let Some((before, after)) = rest.split_once('[') {
        output.push_str(before);
        let Some((label, link)) = after.split_once("](") else {
            output.push('[');
            rest = after;
            break;
        };
        // Do not speak or forward a Markdown link target. In particular,
        // never include a signed URL, even if a transport cut it mid-link.
        output.push_str(label);
        let mut depth = 1;
        rest = "";
        for (i, c) in link.char_indices() {
            if c == '(' {
                depth += 1;
            }
            if c == ')' {
                depth -= 1;
                if depth == 0 {
                    rest = &link[i + 1..];
                    break;
                }
            }
        }
    }
    output.push_str(rest);
    output.retain(|c| !matches!(c, '*' | '_' | '~' | '#' | '\u{60}'));
    output
        .replace("\r\n", ". ")
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
}

fn next_cut(text: &str, limit: usize) -> usize {
    let (mut stop, mut pause, mut space) = (None, None, None);
    let mut units = 0;
    for (i, ch) in text.char_indices() {
        if ch == ' ' && i > 0 {
            space = Some(i);
        }
        units += ch.len_utf16();
        if units > limit {
            return stop.or(pause).or(space).unwrap_or(i);
        }
        let end = i + ch.len_utf8();
        if text[end..].starts_with(' ') {
            match ch {
                '.' | '!' | '?' | '…' if units >= limit / 3 => stop = Some(end),
                ',' | ';' | ':' | '—' if units >= limit / 2 => pause = Some(end),
                _ => {}
            }
        }
    }
    text.len()
}

pub(super) fn parts(clean: &str, limit: usize) -> (Vec<&str>, bool) {
    let limit = limit.clamp(40, 200);
    let mut output = Vec::new();
    let mut rest = clean.trim();
    while !rest.is_empty() && output.len() < MAX_PARTS {
        let (piece, tail) = rest.split_at(next_cut(rest, limit));
        output.push(piece.trim_end());
        rest = tail.trim_start();
    }
    (output, rest.is_empty())
}

pub(super) fn url(text: &str) -> String {
    const HEX: &[u8; 16] = b"0123456789ABCDEF";
    let lang = if text.chars().any(|c| ('\u{0400}'..='\u{04ff}').contains(&c)) {
        "ru"
    } else {
        "en"
    };
    let mut s =
        format!("https://translate.google.com/translate_tts?ie=UTF-8&client=tw-ob&tl={lang}&q=");
    for b in text.bytes() {
        match b {
            b' ' => s.push('+'),
            b'-' | b'.' | b'_' | b'*' => s.push(b as char),
            _ if b.is_ascii_alphanumeric() => s.push(b as char),
            _ => {
                s.push('%');
                s.push(HEX[(b >> 4) as usize] as char);
                s.push(HEX[(b & 15) as usize] as char);
            }
        }
    }
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spoken_label_replaces_markdown_and_hides_signed_targets() {
        let line = "**Привет**, посмотри [погоду](https://example.com) и ";
        assert_eq!(
            clean(&format!("{line}\u{60}#код\u{60}!\nСейчас +5.")),
            "Привет, посмотри погоду и код! Сейчас +5."
        );
        assert_eq!(
            clean("А [вот](https://ex.org/(a)?token=secret) ещё [ссылка](https://secret"),
            "А вот ещё ссылка"
        );
        assert_eq!(clean(" [тест] _один_\r\nдва "), "[тест] один. два");
    }

    #[test]
    fn prefer_sentences_or_pauses_to_word_boundaries() {
        let text = "Сегодня в Москве солнечно и около пяти градусов тепла. Ветер слабый, осадков до вечера не ожидается. Если пойдёте гулять, возьмите лёгкую куртку, вечером станет немного прохладнее.";
        let (pages, complete) = parts(text, 110);
        assert!(complete && pages.len() >= 2 && pages[0].ends_with('.'));
        assert!(
            pages
                .iter()
                .all(|p| !p.is_empty() && p.encode_utf16().count() <= 110)
        );
        assert_eq!(pages.join(" "), text);
        assert_eq!(
            parts("Перечислим все предметы, кроме недостающих элементов", 40).0[0],
            "Перечислим все предметы,"
        );
    }

    #[test]
    fn long_tokens_and_emoji_keep_scalar_boundaries() {
        assert_eq!(parts(&clean("   \n\t  "), 100), (vec![], true));
        let long = "а".repeat(250);
        let (pages, complete) = parts(&long, 100);
        assert!(complete);
        assert_eq!(
            pages.iter().map(|p| p.chars().count()).collect::<Vec<_>>(),
            [100, 100, 50]
        );
        let text = format!("{}💬{}", "я".repeat(39), "🤝".repeat(39));
        let (pages, complete) = parts(&text, 40);
        assert!(complete && pages.iter().all(|p| p.encode_utf16().count() <= 40));
        assert_eq!(pages.concat(), text);
        let many = "б".repeat(12 * 40 + 1);
        let (pages, complete) = parts(&many, 1);
        assert!(!complete);
        assert_eq!(pages.len(), 12);
    }

    #[test]
    fn language_and_query_are_derived_for_each_part() {
        assert!(url("Привет, Алиса").contains("&tl=ru&q="));
        assert!(url("Hello OpenStation 123").ends_with("&tl=en&q=Hello+OpenStation+123"));
        assert!(url("ё &+?=").ends_with("&tl=ru&q=%D1%91+%26%2B%3F%3D"));
    }
}
