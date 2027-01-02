//! Shared by the voice router and Android search. Keep the two catalog
//! fields independent. Never assume a fixed artist length or word order.
pub fn words(text: &str) -> Vec<String> {
    text.to_lowercase()
        .replace('ё', "е")
        .split(|c: char| !c.is_alphanumeric())
        .filter(|s| !s.is_empty())
        .map(|w| english(w).unwrap_or(w).to_owned())
        .collect()
}

// Frequent English words as returned by Russian ASR. Compare whole tokens,
// never substrings (e.g. "big" in "bigger"). No artist or track IDs.
fn english(w: &str) -> Option<&'static str> {
    Some(match w {
        "биг" => "big",
        "бэби" | "бейби" | "бэйби" | "беби" => "baby",
        "тейп" | "тэйп" | "тейпп" => "tape",
        "виндоус" | "виндоуз" | "виндовс" | "виндовз" | "уиндоуз" | "уиндоус" => {
            "windows"
        }
        "блэк" | "блек" => "black",
        "уайт" => "white",
        "лав" => "love",
        "лайф" => "life",
        "лайв" => "live",
        "найт" => "night",
        "герл" => "girl",
        "хаус" => "house",
        "харт" => "heart",
        "ремикс" => "remix",
        _ => return None,
    })
}

pub fn contains(haystack: &[String], needle: &[String]) -> bool {
    !needle.is_empty() && haystack.windows(needle.len()).any(|x| x == needle)
}

fn spoken_terms(request: &str) -> Vec<String> {
    let mut w = words(request);
    let Some(i) = w.iter().take(3).position(|s| {
        matches!(
            s.as_str(),
            "включи" | "поставь" | "сыграй" | "запусти" | "проиграй"
        )
    }) else {
        return vec![];
    };
    w.drain(..=i);
    while w.first().is_some_and(|s| {
        matches!(
            s.as_str(),
            "пожалуйста"
                | "мне"
                | "песню"
                | "трек"
                | "композицию"
                | "группу"
                | "исполнителя"
        )
    }) {
        w.remove(0);
    }
    if w.last().is_some_and(|s| s == "пожалуйста") {
        w.pop();
    }
    if w.len() > 16
        || w.iter().any(|s| {
            matches!(
                s.as_str(),
                "потом"
                    | "затем"
                    | "через"
                    | "громкость"
                    | "настрой"
                    | "поставь"
                    | "включи"
                    | "выключи"
                    | "плейлист"
                    | "альбом"
                    | "радио"
                    | "подкаст"
                    | "ютуб"
                    | "youtube"
                    | "spotify"
                    | "спотифай"
                    | "спотифае"
                    | "яндекс"
                    | "яндексе"
                    | "музыку"
                    | "волна"
                    | "волну"
                    | "любую"
            )
        })
    {
        return vec![];
    }
    w
}

pub fn prepare(request: &str, query: &str, title: &str, artist: &str) -> String {
    let q = query.trim();
    let (t, a) = (title.trim(), artist.trim());
    if [q, t, a].iter().any(|s| s.len() > 512) || q.contains("://") || q.starts_with("spotify:") {
        return q.into();
    }
    let mut terms = words(q);
    if terms.len() > 32 {
        return q.into();
    }
    let mut search = q.to_owned();
    for field in [a, t] {
        let part = words(field);
        if part.is_empty() || contains(&terms, &part) {
            continue;
        }
        if terms.is_empty() || contains(&part, &terms) {
            search = field.into();
            terms = part;
        } else {
            search.push(' ');
            search.push_str(field);
            terms.extend(part);
        }
    }
    // A provider can return just the artist even though the same utterance
    // also includes a title. Require a multiword anchor or an explicit role.
    if !request.is_empty()
        && request.len() <= 1024
        && !terms.is_empty()
        && (t.is_empty() || a.is_empty())
    {
        let spoken = spoken_terms(request);
        if (terms.len() >= 2
            || !t.is_empty()
            || !a.is_empty()
            || spoken.iter().all(|w| w.is_ascii()))
            && spoken.len() > terms.len()
            && (spoken.starts_with(&terms) || spoken.ends_with(&terms))
            && !spoken.iter().any(|s| {
                matches!(
                    s.as_str(),
                    "и" | "с" | "на" | "в" | "для" | "из" | "любимый" | "хиты" | "лучшие"
                )
            })
        {
            terms = spoken;
            search = terms.join(" ");
        }
    }
    // Keep literal Russian titles and mixed-script names. Only rewrite an
    // entirely recognizable multi-word English phrase, never a lone word.
    if terms.len() >= 2
        && terms.iter().all(|w| w.is_ascii())
        && search
            .chars()
            .any(|c| matches!(c,'а'..='я'|'А'..='Я'|'ё'|'Ё'))
    {
        return terms.join(" ");
    }
    search
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn spoken_fields_are_not_lost_or_duplicated() {
        let phrase = "Алиса, включи биг бейби тейп виндовс";
        for q in [
            "Big Baby Tape",
            "биг бэйби тэйп виндоус",
            "Big Baby Tape Windows",
            "",
        ] {
            assert_eq!(
                words(&prepare(phrase, q, "", "Big Baby Tape")),
                words("Big Baby Tape Windows")
            );
        }
        assert_eq!(
            words(&prepare(phrase, "Windows", "", "")),
            words("Big Baby Tape Windows")
        );
        assert_eq!(
            prepare("", "Windows", "Windows", "Big Baby Tape"),
            "Windows Big Baby Tape"
        );
        assert_eq!(
            prepare("", "Big Baby Tape Windows", "Windows", "Big Baby Tape"),
            "Big Baby Tape Windows"
        );
        assert_eq!(
            prepare(
                "Алиса, включи Виндоус Биг Бэйби Тэйп",
                "Windows",
                "Windows",
                ""
            ),
            "windows big baby tape"
        );
        assert_eq!(
            prepare("", "«Группа крови»", "Группа крови", "Кино"),
            "«Группа крови» Кино"
        );
    }

    #[test]
    fn never_convert_other_tasks_collections_or_uris() {
        for s in [
            "включи группу Кино",
            "включи Кино на кухне",
            "включи Кино и потом выключи",
            "включи Кино в Спотифае",
        ] {
            assert_eq!(prepare(s, "Кино", "", "Кино"), "Кино");
        }
        for q in [
            "spotify:track:abc",
            "https://example.org/1",
            "Моя волна",
            "Май",
            "Плейлист дня",
        ] {
            assert_eq!(prepare("", q, "", ""), q);
        }
    }
}
