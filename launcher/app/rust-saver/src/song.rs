//! Final recording choice after catalog ranking. A full artist/title match
//! outranks popularity, even if the model sent the fields in reverse.
use crate::song_request::{contains, prepare, words};

fn split_artist<'a>(q: &'a [String], title: &[String]) -> Option<&'a [String]> {
    if title.is_empty() || q.len() <= title.len() {
        return None;
    }
    let rest = if let Some(rest) = q.strip_prefix(title) {
        let skip = match rest {
            [s, t, ..] if s == "в" && t == "исполнении" => 2,
            [s, ..] if matches!(s.as_str(), "от" | "группы" | "исполнителя" | "by") => {
                1
            }
            _ => 0,
        };
        &rest[skip..]
    } else {
        q.strip_suffix(title)?
    };
    (!rest.is_empty()).then_some(rest)
}

fn match_pair(
    q: &[String],
    title: &[String],
    artist: &[String],
    song: &[String],
    credits: &[String],
) -> u8 {
    let direct = song == title && credits == artist;
    let inverse = song == artist && credits == title;
    // An exact query can repair a model's incorrect split, including
    // "Big Baby" / "Tape Windows". Prefer explicit fields to break ties.
    if direct {
        3
    } else if inverse || split_artist(q, song) == Some(credits) {
        2
    } else {
        0
    }
}

fn base(title: &str) -> &str {
    for sep in [" (", " [", " - ", " — "] {
        if let Some((head, tail)) = title.rsplit_once(sep) {
            let suffix = words(tail);
            if suffix.iter().any(|w| {
                matches!(
                    w.as_str(),
                    "feat"
                        | "ft"
                        | "remix"
                        | "version"
                        | "edit"
                        | "live"
                        | "remastered"
                        | "remaster"
                        | "mix"
                        | "acoustic"
                        | "кавер"
                        | "cover"
                        | "karaoke"
                        | "караоке"
                        | "instrumental"
                        | "инструментал"
                        | "версия"
                )
            }) {
                return head;
            }
        }
    }
    title
}

// A single, bounded JNI call for all candidates. NUL-delimited UTF-8 fields
// are written by the launcher. 0 keeps the ordinary catalog order, -1 means
// there is no suitable recording, otherwise return its one-based index.
pub fn select(bytes: &[u8]) -> i32 {
    let Ok(data) = std::str::from_utf8(bytes) else {
        return 0;
    };
    let mut parts = data.split('\0');
    let (Some(raw), Some(t), Some(a)) = (parts.next(), parts.next(), parts.next()) else {
        return 0;
    };
    let q = words(&prepare("", raw, t, a));
    let title = words(t);
    let artist = words(a);
    let strict = !title.is_empty() && !artist.is_empty() && title != artist;
    if q.is_empty() || q.len() > 48 || q.len() < 2 && !strict {
        return 0;
    }
    let mut choice = 0;
    let mut best = 0;
    let mut partial = false;
    let mut whole = false;
    // A one-word name alone is too weak to reject a free-form query.
    // Require evidence of the complementary title in the same results.
    let (mut artist_first, mut artist_last) = (false, false);
    let (mut title_after, mut title_before) = (false, false);
    let mut i = 0;
    while let Some(song) = parts.next() {
        let Some(artists) = parts.next() else {
            return 0;
        };
        i += 1;
        if i > 256 {
            return 0;
        }
        let full = words(song);
        if full.is_empty() {
            continue;
        }
        let root = base(song);
        let unversioned = (root != song).then(|| words(root));
        whole |= full == q;
        title_after |= full == q[1..];
        title_before |= full == q[..q.len() - 1];
        // A cover can mention the requested artist only in the title.
        // That credit does not make the cover an original recording.
        if let Some(plain) = &unversioned {
            if let Some(wanted) = split_artist(&q, plain) {
                let suffix = &full[plain.len()..];
                partial |= contains(suffix, wanted)
                    && suffix.iter().any(|w| {
                        matches!(
                            w.as_str(),
                            "кавер" | "cover" | "караоке" | "karaoke" | "originally"
                        )
                    });
            }
        }
        // Yandex joins multiple credits with ", ". Match a complete artist
        // (or the entire billing), never a substring such as "Кино" in
        // "Кино Трибьют". A co-artist must not demote an original below a remix.
        let shared = artists.contains(", ");
        for name in std::iter::once(artists).chain(artists.split(", ").filter(|_| shared)) {
            let credits = words(name);
            if credits.is_empty() {
                continue;
            }
            whole |= credits == q;
            if credits.len() == 1 {
                artist_first |= q.starts_with(&credits);
                artist_last |= q.ends_with(&credits);
            }
            partial |= q.len() > credits.len()
                && credits.len() >= 2
                && (q.starts_with(&credits) || q.ends_with(&credits));
            let literal = match_pair(&q, &title, &artist, &full, &credits);
            let strength = if literal > 0 {
                literal + 4
            } else if let Some(plain) = &unversioned {
                match_pair(&q, &title, &artist, plain, &credits)
            } else {
                0
            };
            if strength > best {
                choice = i;
                best = strength;
            }
        }
    }
    partial |= (artist_first && title_after) || (artist_last && title_before);
    if best == 0 && (strict || (partial && !whole)) {
        -1
    } else {
        choice
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn choose(query: &str, title: &str, artist: &str, tracks: &[(&str, &str)]) -> i32 {
        let mut fields = vec![query, title, artist];
        for &(name, band) in tracks {
            fields.extend([name, band]);
        }
        select(fields.join("\0").as_bytes())
    }
    #[test]
    fn russian_utterance_and_swapped_fields_beat_wrong_hits() {
        let tracks = [
            ("Windows", "Другой артист"),
            ("Другой трек", "Big Baby Tape"),
            ("Windows (Remix)", "Big Baby Tape"),
            ("Windows", "Big Baby Tape, kizaru"),
        ];
        for (q, t, a) in [
            ("биг бейби тейп виндовс", "", ""),
            ("Виндоус Биг Бэйби Тэйп", "", ""),
            ("Big Baby Tape Windows", "Big Baby Tape", "Windows"),
            ("Windows", "Windows", "Big Baby Tape"),
            ("Big Baby Tape Windows", "Tape Windows", "Big Baby"),
            ("Windows от Big Baby Tape", "", ""),
        ] {
            assert_eq!(choose(q, t, a, &tracks), 4, "{q}");
        }
        assert_eq!(
            choose(
                "Big Baby Tape Windows Remix",
                "Windows Remix",
                "Big Baby Tape",
                &tracks
            ),
            3
        );
    }
    #[test]
    fn artist_boundaries_and_whole_requests() {
        let tracks = [("Windows", "Big Baby Tape, kizaru")];
        assert_eq!(choose("kizaru Windows", "", "", &tracks), 1);
        assert_eq!(choose("Big Baby Tape Windows", "", "", &tracks), 1);
        assert_eq!(choose("Big Baby Tape", "", "", &tracks), 0);
        assert_eq!(choose("Big Baby Tape Water", "", "", &tracks), -1);
        assert_eq!(
            choose("Кино Лето", "Лето", "Кино", &[("Лето", "Кино Трибьют")]),
            -1
        );
        assert_eq!(choose("Новый день", "", "", &[("Новый день", "Тест")]), 0);
        let other = [("Песня", "Два слова"), ("Два слова здесь", "Тест")];
        assert_eq!(choose("Два слова здесь", "", "", &other), 0);
    }
    #[test]
    fn never_guess_based_on_artist_or_a_single_wrong_track() {
        for tracks in [
            vec![("Windows", "Other")],
            vec![("Other", "Big Baby Tape")],
            vec![],
        ] {
            assert_eq!(choose("Windows", "Windows", "Big Baby Tape", &tracks), -1);
        }
        assert_eq!(
            choose(
                "биг бейби тейп виндовс",
                "",
                "",
                &[("Other", "Big Baby Tape")]
            ),
            -1
        );
        assert_eq!(
            choose(
                "Big Baby Tape",
                "",
                "Big Baby Tape",
                &[("Other", "Big Baby Tape")]
            ),
            0
        );
        assert_eq!(choose("Windows", "Windows", "", &[("Windows", "Other")]), 0);
    }
    #[test]
    fn full_names_both_orders_and_shared_credits() {
        let tracks = [
            ("Группа крови", "Трибьют"),
            ("Группа крови", "КИНО"),
            ("Крови", "Кино"),
        ];
        for q in [
            "Кино Группа крови",
            "Группа крови Кино",
            "Группа крови в исполнении Кино",
        ] {
            assert_eq!(choose(q, "", "", &tracks), 2);
        }
        assert_eq!(
            choose(
                "Алиса Трасса Е-95",
                "Трасса Е-95",
                "Алиса",
                &[("Трасса Е-95", "Алиса, Гость")]
            ),
            1
        );
        assert_eq!(
            choose(
                "Лёд",
                "Лёд",
                "Тест",
                &[("Лед", "Тестовый"), ("Лед", "Тест")]
            ),
            2
        );
    }
    #[test]
    fn unrelated_hits_cannot_be_combined_into_one_recording() {
        let tracks = [("Кончится лето", "Кино"), ("Лето", "Другой")];
        for q in ["Кино Лето", "Лето Кино"] {
            assert_eq!(choose(q, "", "", &tracks), -1);
        }
        assert_eq!(choose("Кино Лето", "", "", &tracks[..1]), 0);
        assert_eq!(
            choose(
                "Кино Лето",
                "",
                "",
                &[tracks[0], tracks[1], ("Кино Лето", "Тест")]
            ),
            0
        );
        let cover = ("Get Lucky (Daft Punk cover)", "Other");
        assert_eq!(choose("Get Lucky Daft Punk", "", "", &[cover]), -1);
        assert_eq!(
            choose(
                "Daft Punk Get Lucky",
                "",
                "",
                &[cover, ("Get Lucky", "Daft Punk")]
            ),
            2
        );
    }

    #[test]
    fn malformed_packets_cannot_select_an_index() {
        for b in [
            &[0xff][..],
            b"query",
            b"q w\0q\0w\0q",
            b"q w\0q\0w\0q\0w\0q",
        ] {
            assert_eq!(select(b), 0);
        }
    }
}
